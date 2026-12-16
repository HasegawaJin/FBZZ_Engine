/// @file    ShadowTileRenderer.cpp
/// @brief   影アトラスのタイル描画 (カスケード・Spot / Point)、静的深度の復元、タイル範囲の Hi-Z 作成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ShadowTileRenderer.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer::shadow_detail {

namespace {

struct BakedDepthRestoreConstants {
    math::Matrix4 cascadeToBakeClip;  ///< カスケード空間からベイク先のクリップ空間への変換。
    math::Vector4 sampling;  ///< サンプリングのパラメーター。
};
static_assert(sizeof(BakedDepthRestoreConstants) == 80 && sizeof(BakedDepthRestoreConstants) <= sizeof(PerObjectCB));

void RestoreCachedShadowDepth(const ViewCore& core, RenderPassOutputs& out, ResourceHandle<TextureTag> depth)
{
    // 静的キャッシュの深度を、今描いているシャドウマップのタイルへ全画面三角形で書き戻す関数。
    // 動かない物体は事前に別テクスチャへ描いてあり、ここで写してから動く物体だけを描き足すと、毎フレーム全物体を描かずに済む。
    DrawCall restore;
    // 頂点バッファーを使わない全画面三角形 (頂点 3 つ) で、タイル全体を覆う。
    restore.vertexCount = 3;
    restore.shader = core.Owner<CommonRenderResources>().depthCopyShader;
    restore.pipelineState = core.Owner<CommonRenderResources>().defaultPSO;
    restore.textures[srv::DEPTH] = depth;
    // 描画命令を提出する。影の描画命令数の統計 (stats.shadowDrawCalls) も増やす版の関数。
    SubmitCountedShadow(core, out, restore);
}

}

void ShadowTileRenderer::PrepareAtlasHiZ(const ViewVisibility& visibility, ResourceHandle<RenderTargetTag> atlas,
    std::span<InstanceShadowView> views, uint32_t viewMask)
{
    // 影アトラスのうち、描いたタイルを含む長方形範囲について、Hi-Z (深度の階層 mip) を作る関数。
    // Hi-Z は、物体が既に描いた深度の裏に隠れているかを素早く判定するのに使う。
    // 対象ビューのタイルをすべて含む外接長方形 (left, top, right, bottom) を求める。最初は逆の極値から始めて、min と max で広げる。
    uint32_t left = UINT32_MAX, top = UINT32_MAX, right = 0, bottom = 0;
    for (size_t index = 0; index < views.size(); ++index) {
        if ((viewMask & (1u << index)) == 0) {
            continue;
        }
        const auto& view = views[index];
        left = (std::min)(left, view.viewportX);
        top = (std::min)(top, view.viewportY);
        right = (std::max)(right, view.viewportX + view.viewportSize);
        bottom = (std::max)(bottom, view.viewportY + view.viewportSize);
    }
    // 対象のビューが 1 つも無ければ、作るものが無いので戻る。
    if (left >= right || top >= bottom) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ShadowVisibility::BuildHiZ");
    // GPU で、外接長方形の範囲の Hi-Z を作る。
    const auto hierarchy = BuildGpuHiZ(visibility.core.Commands(), visibility.core.Info(), visibility.core.Resources(), atlas, {left, top, right - left, bottom - top});
    if (!hierarchy.depths.IsValid()) {
        return;
    }
    for (size_t index = 0; index < views.size(); ++index) {
        if ((viewMask & (1u << index)) == 0) {
            continue;
        }
        auto& view = views[index];
        // 各ビューへ作った Hi-Z を渡す。Hi-Z は長方形の左上を原点にしているので、ビューポートの位置も同じだけずらす。
        view.hierarchy = hierarchy;
        view.viewportX -= left;
        view.viewportY -= top;
    }
}

ShadowTileRenderer::ShadowTileRenderer(const ShadowViewParts& view, RenderPassOutputs& out, const std::vector<ShadowCaster>& casters,
    const ShadowSelections& selections)
    : m_view(view)
    , m_out(out)
    , m_casters(casters)
    , m_selections(selections)
{
    // タイル描画係のコンストラクター。収集済みの caster と、GPU 可視判定の結果 (selections) への参照を保存する。
}

/// @note casters は全カスケード共通のソート済み配列。ここでは cascadeMask で絞って投げるだけ。
void ShadowTileRenderer::DrawCascade(const ShadowCascade& cascade, int cascadeIndex, size_t selectionIndex,
    bool usesBakedStaticDepth, ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase) const
{
    // 方向光のカスケード 1 枚ぶんのタイルを描く関数。ビューポートの設定、ベイク済み・静的キャッシュの深度の復元、物体・地形・インスタンス・繊維の影の提出を行う。
    // phase が OCCLUDERS ならまず遮蔽物だけ、INSTANCES ならインスタンス描画の残り、ALL なら全部を描く。
    const ShadowViewParts& parts = m_view;
    const ViewVisibility& visibility = parts.draw.visibility;
    const ViewCore& core = visibility.core;
    RenderPassOutputs& out = m_out;
    const auto& casters = m_casters;
    const auto& selections = m_selections;
    // このカスケードのタイルへビューポートを絞る。SetRenderTarget はビューポートを
    // RT 全体へ戻すため、必ずその後に呼ぶ。
    core.Commands().SetViewport(cascade.viewportX, cascade.viewportY,
                             cascade.viewportSize, cascade.viewportSize);

    // ベイク済みの静的な深度がこのカスケードに使えるなら、まずそれをタイルへ書き戻す。
    // カスケード空間からベイク先のクリップ空間への変換などを定数で渡し、専用の復元シェーダーが全画面三角形で書く。
    if (usesBakedStaticDepth && phase != ShadowTilePhase::INSTANCES) {
        FBZZ_PROFILE_SCOPE("DirectionalShadowBake::Restore");
        const auto& baked = parts.state.directionalShadowBake;
        const BakedDepthRestoreConstants constants{baked.cascadeToBakeClip,
            {baked.cascadeToBakeClip.m[2][2], baked.maxSmoothDepthStep, baked.sourceDepthBias, 0.0f}};
        core.Resources().Update(core.Owner<CommonRenderResources>().objectCB, &constants, sizeof(constants));
        DrawCall restore;
        restore.vertexCount = 3;
        restore.shader = baked.restoreShader;
        restore.pipelineState = baked.restorePipeline;
        restore.textures[srv::BAKED_DEPTH_PACKED] = baked.depth;
        restore.constantBuffers[cb::OBJECT] = core.Owner<CommonRenderResources>().objectCB;
        SubmitCountedShadow(visibility.core, out, restore);
    }
    // 静的キャッシュの深度があるなら、それも書き戻す。
    if (staticDepth.IsValid() && phase != ShadowTilePhase::INSTANCES) {
        // 同じアトラス座標の深度を復元し、後続の動的キャスターと同じ深度テストに通す。
        RestoreCachedShadowDepth(core, out, staticDepth);
    }

    // Auto Bake の代替描画と中・遠景のタイルでは葉を静止形状で描く。
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine#disabling-mesh-deformation-at-a-distance Disabling Mesh Deformation at a Distance.
    // このカスケードを「カメラ」として扱うための定数を作る。方向光は平行投影 (isOrthographic) で、視点の位置は光側に置く。
    PerFrameCB lightFrameData{};
    lightFrameData.viewProjection = cascade.viewProjection;
    lightFrameData.view = cascade.view;
    lightFrameData.cameraPos = cascade.eyePos;
    lightFrameData.isOrthographic = 1.0f;
    // 遠いカスケード (近景の枝・葉の LOD を保つ範囲の外) かを判定する。タイルの大きさ (1 テクセルのワールドでの大きさ) が不正な値のときは遠いと見なさない。
    const bool farCascade = cascadeIndex >= NEAR_VEGETATION_SHADOW_CASCADES
        && cascade.texelWorldSize > 0.0f && std::isfinite(cascade.texelWorldSize);
    // ベイクを使う場合、または遠いカスケードのときは、葉などの変形を止めた静止形状で描かせるフラグを立てる (上の @see 参照)。
    lightFrameData.cameraPassFlag = (parts.state.directionalShadowBakeEnabled || farCascade) ? 1.0f : 0.0f;
    core.Resources().Update(core.Owner<CommonRenderResources>().frameCB, &lightFrameData, sizeof(PerFrameCB));

    // 物体と地形の影を提出する。静的キャッシュを使うときは、動く物体 (DYNAMIC_ONLY) だけを描く。
    if (phase != ShadowTilePhase::INSTANCES) {
        EmitShadowCasters(visibility, out, casters, {cascadeIndex, false, cascade.viewProjection, cascade.viewportSize,
            staticDepth.IsValid() ? ShadowCasterFilter::DYNAMIC_ONLY : ShadowCasterFilter::ALL,
            selections.directionalBatchOrder});
        const TerrainShadowHandles terrainHandles{core.Owner<ShadowResources>().shadowShader, core.Owner<CommonRenderResources>().defaultPSO, core.Owner<CommonRenderResources>().frameCB, core.Owner<CommonRenderResources>().objectCB};
        const TerrainShadowSelection terrainSelection{&selections.terrain, selectionIndex, selections.receipts, &cascade.viewProjection,
            usesBakedStaticDepth, staticDepth.IsValid() ? TerrainShadowCasterFilter::DYNAMIC_ONLY : TerrainShadowCasterFilter::ALL};
        SubmitTerrainShadowBatchView(visibility, out, cascade.frustum, terrainHandles, terrainSelection);
    }
    // インスタンス描画のバッチと、繊維 (草などの細い物) の影を提出する。
    if (phase != ShadowTilePhase::OCCLUDERS) {
        SubmitInstanceShadowBatchView(parts.draw, out, selections.instances, selectionIndex, selections.receipts, core.Owner<CommonRenderResources>().frameCB);
        SubmitFiberShadowCasters(parts.draw, out, lightFrameData, cascade.frustum);
    }
}

/// @note カスケードとの違いはビューポートと行列の出どころだけで、提出の流れは同一。
void ShadowTileRenderer::DrawPunctualView(const PunctualShadowView& view, int viewIndex, size_t selectionIndex,
    ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase) const
{
    // 点光源・スポットライトの 1 ビューぶんのタイルを描く関数。カスケードと違うのは、ビューポートと行列の出どころ、ベイク深度の復元が無いことだけ。
    const ShadowViewParts& parts = m_view;
    const ViewVisibility& visibility = parts.draw.visibility;
    const ViewCore& core = visibility.core;
    RenderPassOutputs& out = m_out;
    const auto& casters = m_casters;
    const auto& selections = m_selections;
    core.Commands().SetViewport(view.viewportX, view.viewportY,
                             view.viewportSize, view.viewportSize);

    PerFrameCB lightFrameData{};
    lightFrameData.viewProjection = view.viewProjection;
    lightFrameData.view = view.view;
    lightFrameData.cameraPos = view.eyePos;
    core.Resources().Update(core.Owner<CommonRenderResources>().frameCB, &lightFrameData, sizeof(PerFrameCB));

    if (phase != ShadowTilePhase::INSTANCES) {
        if (staticDepth.IsValid()) {
            RestoreCachedShadowDepth(core, out, staticDepth);
        }
        EmitShadowCasters(visibility, out, casters, {viewIndex, true, view.viewProjection, view.viewportSize,
            staticDepth.IsValid() ? ShadowCasterFilter::DYNAMIC_ONLY : ShadowCasterFilter::ALL});
        const TerrainShadowHandles terrainHandles{core.Owner<ShadowResources>().shadowShader, core.Owner<CommonRenderResources>().defaultPSO, core.Owner<CommonRenderResources>().frameCB, core.Owner<CommonRenderResources>().objectCB};
        const TerrainShadowSelection terrainSelection{&selections.terrain, selectionIndex, selections.receipts, &view.viewProjection, false};
        SubmitTerrainShadowBatchView(visibility, out, view.frustum, terrainHandles, terrainSelection);
    }
    if (phase != ShadowTilePhase::OCCLUDERS) {
        SubmitInstanceShadowBatchView(parts.draw, out, selections.instances, selectionIndex, selections.receipts, core.Owner<CommonRenderResources>().frameCB);
        SubmitFiberShadowCasters(parts.draw, out, lightFrameData, view.frustum);
    }
}

} // namespace fbzz::renderer::shadow_detail
