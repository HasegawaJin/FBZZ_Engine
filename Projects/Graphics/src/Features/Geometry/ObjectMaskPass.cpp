/// @file    ObjectMaskPass.cpp
/// @brief   申告された GameObject のシルエットを、値つきでマスクへ描くパス
/// @author  Hasegawa Jin
/// @date    2026-08-28

/// @note マスクの RGBA はエンジンが意味を決めない。申告した側 (スクリプト) と読む側
/// @note (カスタムパスのシェーダー) の取り決めで、輪郭の色にも強さにもボカし量にもなる。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include <Graphics/Features/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <algorithm>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

namespace {

/// @brief DrawObjectMask が読む、このビューの部品の束。
struct ObjectMaskScope {
    const ViewCore& core; ///< 描画の記録・資源の更新・描画を許すレイヤー・シーン入力。
    const CommonRenderResources& common; ///< フレームの定数バッファ。
    const OutlineMaskResources& outline; ///< マスクのシェーダー・PSO・定数バッファ。
};

/// @note 遮蔽判定はこのパスで完結させる。別 RT へ描くのでシーン深度 (HDR の深度) を自由に
/// @note 読める。visibleOnly が偽の申告はこの深度テストを素通しにし、壁越しシルエットを許す。
/// @param[in,out] draws このフレームでマスクへ描くと決まったメッシュの数。申告・描画・後段のどこで切れても
/// @param[in,out] draws 症状が同じ「何も見えない」になるため、RenderDoc を開かずに切り分けられるよう数える。
/// @note 実際に GPU へ出た回数とは一致しない (束ねると 1 回に畳まれる)。発行回数が要るときは
/// @note Analysis パネルの Draw calls / Draws saved を見ること。
void DrawObjectMask(const renderer::RenderObject& object, const ObjectMaskScope& scope, InstanceBatcher& batcher, int& draws)
{
    const ViewCore& core = scope.core;
    // 物体 1 つぶんを、オブジェクトマスク (物体ごとに決めた色や強さ (payload) で、物体の形を塗った画像) へ描く。
    // 輪郭や特殊効果などが、後のパスでこのマスクを読む。スキンド物体は、変形済みの頂点か、頂点シェーダーでのスキニングで描く。
    // 現在の描画ビューに属さない物体は描かない。
    if (!MatchesView(core.CullingMask(), object)) {
        return;
    }
    const auto& common = scope.common;
    const auto& outline = scope.outline;
    const auto& input = SceneInput(core.PassInputs());
    // スキンドか通常かでシェーダーを選ぶ。シェーダーが無ければ描けない。
    const auto shader = object.skinned ? outline.objectMaskSkinnedShader : outline.objectMaskShader;
    if (!shader.IsValid()) {
        return;
    }
    // オブジェクトの定数 (ワールド行列など) を作る。objectParams.x は 0 にして、マスク用の描き方であることを示す。
    auto constants = ObjectConstants(object);
    constants.objectParams.x = 0.0f;
    // 物体が持つメッシュ項目ごとに、描画コールを組み立てる。頂点やインデックスが無い項目と、見えないスキンドの項目は飛ばす。
    for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
        const auto& item = input.items[i];
        if (!item.Geometry().vertexBuffer.IsValid() || !item.Geometry().indexBuffer.IsValid() || (object.skinned && !item.slotVisible)) {
            continue;
        }
        renderer::DrawCall dc;
        // スキンドは、スキニング済みの頂点バッファがあればそれを使い、無ければ元の頂点を使う。
        dc.vertexBuffer = object.skinned ? (item.Geometry().deformedVertexBuffer.IsValid()
            ? item.Geometry().deformedVertexBuffer : item.Geometry().skinningVertexBuffer) : item.Geometry().vertexBuffer;
        if (object.skinned && !BindPreparedSkinningOutput(item, dc)) {
            continue;
        }
        if (object.skinned && item.Geometry().deformedVertexBuffer.IsValid()) {
            dc.deformationSource = item.Geometry().skinningVertexBuffer;
        }
        dc.indexBuffer = item.Geometry().indexBuffer;
        dc.indexCount = item.Geometry().indexCount;
        dc.vertexCount = item.Geometry().vertexCount;
        dc.shader = object.skinned && (item.Geometry().preparedSkinning || item.Geometry().deformedVertexBuffer.IsValid()) ? outline.objectMaskShader : shader;
        // マスク用の PSO と、カメラ・マスクの定数を設定する。シーンの深度 (HDR の深度) も渡す。visibleOnly の物は、手前の物に隠れた部分を描かないための深度テストに使う。
        dc.pipelineState = outline.selectionMaskPso;
        dc.constantBuffers[cb::CAMERA] = common.frameCB;
        dc.constantBuffers[cb::MATERIAL] = outline.objectMaskCB;
        dc.textures[srv::DEPTH] = core.Resources().RenderTargets().GetDepthTexture(core.Res().Target(resname::HDR));
        // 頂点シェーダーでスキニングするときは、骨のパレットが物体ごとに違うので、バッチにまとめず、溜まった分を出してから 1 つずつ描く。それ以外はバッチ処理器へ追加する。
        if (object.skinned && !item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid()) {
            batcher.Flush();
            core.Resources().Update(common.objectCB, &constants, sizeof(constants));
            batcher.InvalidateObjectConstants();
            dc.constantBuffers[cb::OBJECT] = common.objectCB;
            dc.constantBuffers[cb::SKINNING] = object.skinningPalette;
            BindGpuBonePalette(dc, object);
            core.Commands().Submit(dc, core.Resources());
        } else {
            batcher.Add(dc, constants);
        }
        // 描くと決めた数を数える。ログで、「申告が届いていない」のか「描く物が無い」のかを切り分けるために使う。
        ++draws;
    }
}

} // namespace

void ObjectMaskPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // オブジェクトマスクのパス。マスクのテクスチャを 0 で消去し、申告 (グループ) ごとに、その物体を決められた色で描く。
    const ViewCore& core = in.core;
    if (!in.selection.objectMaskEnabled || !core.Res().Target(resname::OBJECT_MASK).IsValid()) {
        return;
    }

    auto& r = core.Commands();
    auto& resources = core.Resources();
    const auto& outline = in.outline;
    const ViewVisibility visibility = core.Visibility();
    const ObjectMaskScope scope{core, in.common, outline};

    // 描き込み先をマスクのテクスチャにして、全体を 0 で消去する。
    r.SetRenderTarget(core.Res().Target(resname::OBJECT_MASK), resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    int draws = 0;
    const auto& input = SceneInput(core.PassInputs());
    const int live = static_cast<int>(input.View().liveMaskRequests);
    const int resolved = static_cast<int>(input.View().maskGroups.size());
    // 申告のグループごとに、色 (payload) と visibleOnly のフラグを定数バッファへ書く。
    for (const auto& group : input.View().maskGroups) {
        ObjectMaskCB maskData{};
        maskData.payload = group.payload;
        maskData.flags = { group.visibleOnly ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
        resources.Update(outline.objectMaskCB, &maskData, sizeof(maskData));

        // 束ねる範囲は申告 1 件ぶん。b2 (objectMaskCB) は申告ごとに書き換わるハンドル
        // 共有の CB なので、跨いで束ねると先に積んだシルエットまで後の色で描かれる。
        // スコープを抜けるときにデストラクタが吐き出す。
        /// @see Docs/design/gpu-instancing.md
        InstanceBatcher batcher(visibility, out, outline.objectMaskShader,
                                visibility.geometry.gpuInstancing
                                    ? outline.objectMaskInstancedShader
                                    : renderer::ResourceHandle<renderer::ShaderTag>{},
                                false);
        for (uint32_t index : group.objectIndices) {
            DrawObjectMask(input.Objects()[index], scope, batcher, draws);
        }
    }

    // 内訳が変わったときだけ 1 行。毎フレーム出すとログが埋まって本当のエラーが見えなくなる
    // (RenderSystem の «無視される設定» の報告と同じ扱い)。
    // 内訳 (申告数・解決数・描いた数) が前回から変わったときだけログを出す。
    if (live != m_loggedLive || resolved != m_loggedResolved || draws != m_loggedDraws) {
        m_loggedLive = live;
        m_loggedResolved = resolved;
        m_loggedDraws = draws;
        FBZZ_LOG_INFO("ObjectMask: live=%d resolved=%d draws=%d "
                      "(live=0 means no mask request arrived / draws=0 means nothing to draw)",
                      live, resolved, draws);
    }

    // 描き込み先を HDR へ戻し、後続のパスへ影響が出ないようにする。
    r.SetRenderTarget(core.Res().Target(resname::HDR), resources);
}

void ObjectMaskPass::Setup(PassBuilder& builder, const Plan&) const
{
    // HDR の深度を読み (隠れた部分をマスクから外す)、マスクのテクスチャへ書くことを宣言する。
    builder.Read(resname::HDR, PassBuilder::Purpose::DEPTH_READ).Write(resname::OBJECT_MASK);
}

bool ObjectMaskPass::IsEnabled(const Plan& plan) const
{
    // マスクが有効なときだけ、このパスを実行する。
    return plan.selection.objectMaskEnabled;
}

FBZZ_DEFINE_PASS_WITH(ObjectMaskPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
