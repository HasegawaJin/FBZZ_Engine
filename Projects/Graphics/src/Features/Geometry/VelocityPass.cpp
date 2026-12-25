/// @file    VelocityPass.cpp
/// @brief   不透明ジオメトリのモーションベクターを専用 RT へ描く
/// @author  Hasegawa Jin
/// @date    2026-08-25
/// @note Forward / Deferred で共通の専用 RT を使い、物体とカメラの移動を同じ UV 差分で渡す。

#include <Graphics/Features/Geometry/VelocityResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>

#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#include <cstddef>
#include <cstdint>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

namespace {

/// @brief スキンド描画の速度用に、オブジェクト定数 (b1) の中身を「今のワールド行列」と「前フレームのワールド行列」にした構造体。通常の PerObjectCB と同じ大きさにして、b1 の末尾に前のパスの値が残らないようにする。
/// @note Velocity.hlsl / VelocitySkinned.hlsl の b1。ObjectConstants と同じ大きさで、
/// @note 2 枠目の意味だけが worldInvTranspose から prevWorld へ変わる。
/// @note b1 の末尾に前パスの値を残さないよう、PerObjectCB と同じサイズで更新する。
struct VelocityObjectCB {
    math::Matrix4 world;  ///< 今フレームのワールド行列。
    math::Matrix4 prevWorld;  ///< 前フレームのワールド行列。
    math::Vector4 objectParams;  ///< オブジェクトごとの追加パラメーター。
    math::Vector4 objectTint;  ///< PerObjectCB と大きさを揃える枠。速度のシェーダーは色を使わない。
};
static_assert(sizeof(VelocityObjectCB) == sizeof(PerObjectCB),
              "VelocityObjectCB must fit the ObjectConstants (b1) slot");

bool SameMatrix(const math::Matrix4& a, const math::Matrix4& b)
{
    // 2 つの行列が全要素で完全に等しいかを返す。動いていない物体 (前フレームと同じ行列) を、速度の描画から外す判定に使う。
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            if (a.m[row][col] != b.m[row][col]) {
                return false;
            }
        }
    }
    return true;
}

/// @brief 速度パスの共通入力。
struct VelocityScope {
    const GeometryDrawParts& parts; ///< 描画先・設定・環境・資源を読む部品の束。
    RenderPassOutputs& out; ///< 統計と提出数の書き込み先。
    const RenderInputs& input; ///< 描画データ。
    ResourceHandle<PipelineStateTag> opaquePSO; ///< 不透明の描画設定。
    ResourceHandle<TextureTag> sceneDepth; ///< シーンの深度テクスチャ。
};

/// @brief 速度を描ける項目か (見えていて、頂点・インデックスがあり、不透明な材質)。
bool IsVelocityItem(const RenderMeshItem& item)
{
    // 見えない項目、頂点やインデックスの無い項目、不透明でない材質は飛ばす。
    return item.visible && item.slotVisible && item.Geometry().vertexBuffer.IsValid() && item.Geometry().indexBuffer.IsValid()
        && IsOpaqueBlend(item.material.capabilities.blend);
}

/// @brief アルファカットアウト項目を、専用シェーダーで 1 つずつ描く。描けないなら何もしない。
/// @param[in] scope 共通入力。
/// @param[in,out] batcher 溜まった描画を先に出すためのバッチ処理器。
/// @param[in,out] dc 共通部分を詰めた描画コール。シェーダーと材質を差し替えて提出する。
/// @param[in] item 描く項目。
/// @param[in] constants オブジェクト定数 (今と前フレームのワールド行列)。
void DrawVelocityAlphaItem(const VelocityScope& scope, InstanceBatcher& batcher, renderer::DrawCall& dc,
                           const RenderMeshItem& item, const PerObjectCB& constants)
{
    auto& resources = scope.parts.visibility.core.Resources();
    const auto& common = scope.parts.visibility.core.Owner<CommonRenderResources>();
    // 切り抜きの穴は背景の速度を保つ。材質更新と直接描画を遅延バッチの外で順序付ける。
    /// @see Assets/Shaders/Motion/VelocityAlpha.hlsl 本描画と同じ albedo・UV・alphaCutoff。
    batcher.Flush();
    auto& velocity = resources.Lifetime().AcquireOwnedSystem<VelocityResources>();
    if (!resources.Get(velocity.velocityAlphaShader)) {
        velocity.velocityAlphaShader = resources.Shaders().Load("Assets/Shaders/Motion/VelocityAlpha.hlsl");
    }
    if (!resources.Get(velocity.velocityMaterialCB)) {
        velocity.velocityMaterialCB = resources.Buffers().CreateConstant(item.material.gbufferParams.size());
    }
    if (!resources.Get(velocity.velocityAlphaShader) || !resources.Get(velocity.velocityMaterialCB)) {
        return;
    }
    dc.shader = velocity.velocityAlphaShader;
    dc.pipelineState = GetOrCreateMaterialPSO(resources, renderer::BlendMode::OPAQUE_BLEND,
        item.material.doubleSided, item.material.depthBias, item.material.depthBiasSlope);
    resources.Update(velocity.velocityMaterialCB, item.material.gbufferParams.data(), item.material.gbufferParams.size());
    resources.Update(common.objectCB, &constants, sizeof(constants));
    dc.constantBuffers[cb::OBJECT] = common.objectCB;
    dc.constantBuffers[cb::MATERIAL] = velocity.velocityMaterialCB;
    dc.textures[srv::ALBEDO] = item.material.textures[srv::ALBEDO];
    SubmitCounted(scope.parts.visibility.core, scope.out, dc);
    batcher.InvalidateObjectConstants();
}

/// @brief 動いた静的物体の項目の速度を描く。切り抜き材質は個別に、それ以外はバッチ処理器へ追加する。
void DrawStaticVelocityItems(const VelocityScope& scope, InstanceBatcher& batcher, const RenderObject& object)
{
    const auto& common = scope.parts.visibility.core.Owner<CommonRenderResources>();
    // オブジェクト定数に、今と前フレームのワールド行列を入れる (2 つ目の枠の意味を、速度用に変えて使う)。
    PerObjectCB constants{};
    constants.world = object.world;
    constants.worldInvTranspose = object.previousWorld;
    for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
        const auto& item = scope.input.items[i];
        if (!IsVelocityItem(item)) {
            continue;
        }
        renderer::DrawCall dc;
        dc.vertexBuffer = item.Geometry().vertexBuffer;
        dc.indexBuffer = item.Geometry().indexBuffer;
        dc.indexCount = item.Geometry().indexCount;
        dc.vertexCount = item.Geometry().vertexCount;
        dc.shader = scope.parts.visibility.core.Owner<VelocityResources>().velocityShader;
        dc.pipelineState = scope.opaquePSO;
        // 描画コールを組み立てる。深度テクスチャを渡すのは、シェーダーが画面の深度を読むため。
        dc.layer = renderer::RenderLayer::OPAQUE_LAYER;
        dc.constantBuffers[cb::CAMERA] = common.frameCB;
        dc.constantBuffers[cb::ADVANCED_GRAPHICS] = scope.parts.view.advancedGraphicsCB;
        dc.textures[srv::DEPTH] = scope.sceneDepth;
        // アルファカットアウト (閾値より薄い画素を切り抜いて穴にする材質、例えば葉) の項目は、穴の部分の速度を描かないよう、専用のシェーダーで 1 つずつ描く。バッチの中では材質を差し替えられないので、先に溜まった分を出してから描く。
        if (item.material.alphaCutoff > 0.0f) {
            DrawVelocityAlphaItem(scope, batcher, dc, item, constants);
            continue;
        }
        // 切り抜きの無い項目は、バッチ処理器へ追加する。
        batcher.Add(dc, constants);
    }
}

/// @brief スキンド物体の項目の速度を描く。
void DrawSkinnedVelocityItems(const VelocityScope& scope, const RenderObject& object)
{
    auto& resources = scope.parts.visibility.core.Resources();
    const auto& common = scope.parts.visibility.core.Owner<CommonRenderResources>();
    // GPU 側に今と前の骨パレットがあるか。あれば GPU のバッファを、無ければ定数バッファのパレットを使う。
    const bool gpuHistory = object.gpuBones.current.IsValid() && object.gpuBones.previous.IsValid();
    const VelocityObjectCB constants{ object.world, object.previousWorld,
        {static_cast<float>(object.gpuBones.previousOffset), 0.0f, gpuHistory ? 1.0f : 0.0f,
         static_cast<float>(object.gpuBones.currentOffset)} };
    resources.Update(common.objectCB, &constants, sizeof(constants));
    for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
        const auto& item = scope.input.items[i];
        if (!IsVelocityItem(item)) {
            continue;
        }
        renderer::DrawCall dc;
        // 前フレームの頂点位置は計算済み VB に無いため、現在・過去のパレットを VS で評価する。
        // スキニング前の頂点を使い、頂点シェーダーで今と前の骨パレットから位置を計算する (前フレームの変形後の頂点は残っていないため)。
        dc.vertexBuffer = item.Geometry().skinningVertexBuffer;
        dc.indexBuffer = item.Geometry().indexBuffer;
        dc.indexCount = item.Geometry().indexCount;
        dc.vertexCount = item.Geometry().vertexCount;
        dc.shader = scope.parts.visibility.core.Owner<VelocityResources>().velocitySkinnedShader;
        dc.pipelineState = scope.opaquePSO;
        dc.layer = renderer::RenderLayer::OPAQUE_LAYER;
        dc.constantBuffers[cb::CAMERA] = common.frameCB;
        dc.constantBuffers[cb::OBJECT] = common.objectCB;
        if (gpuHistory) {
            dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = object.gpuBones.current;
            dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = object.gpuBones.previous;
        }
        dc.constantBuffers[cb::PREV_SKINNING] = gpuHistory ? ResourceHandle<ConstantBufferTag>{} : object.previousSkinningPalette;
        dc.constantBuffers[cb::SKINNING] = gpuHistory ? ResourceHandle<ConstantBufferTag>{} : object.skinningPalette;
        dc.constantBuffers[cb::ADVANCED_GRAPHICS] = scope.parts.view.advancedGraphicsCB;
        dc.textures[srv::DEPTH] = scope.sceneDepth;
        SubmitCounted(scope.parts.visibility.core, scope.out, dc);
    }
}

} // namespace

void ExecuteVelocityPass(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    const ViewVisibility& visibility = parts.visibility;
    const ViewCore& core = visibility.core;
    // 速度パス。各画素が前フレームからどれだけ画面上を動いたか (速度ベクトル) を、専用のテクスチャへ書く。
    // TAA (時間方向のアンチエイリアス) やモーションブラーが、この速度を読んで前フレームの画素を探す。本描画の後に実行される。
    auto& renderer  = core.Commands();
    auto& resources = core.Resources();
    const auto& common = core.Owner<CommonRenderResources>();
    const auto& velocity = core.Owner<VelocityResources>();

    // 速度テクスチャとシェーダーが無ければ何もしない。使えるなら、描き込み先を速度テクスチャにして 0 で消去する。
    core.Res().Blackboard(bbkey::VELOCITY_WRITTEN) = false;
    if (!resources.Get(core.Res().Target(resname::VELOCITY)) || !resources.Get(velocity.velocityShader)) {
        return;
    }

    renderer.SetRenderTarget(core.Res().Target(resname::VELOCITY), resources);
    // B チャンネルが 0 の画素は「Velocity パスが触っていない」= 空・未描画。
    // TAA / MotionBlur はそこだけ従来の深度再投影へ落ちる。
    renderer.Clear(math::Vector4{ 0.0f, 0.0f, 0.0f, 0.0f });
    core.Res().Blackboard(bbkey::VELOCITY_WRITTEN) = true;

    // 被覆は本描画と同じジッター。速度の UV 差分は各 shader がジッターを除いて書く。
    // カメラの定数を、本描画と同じジッター (TAA のための微小なずれ) で作って書き込む。これで、本描画と同じ画素が覆われる。
    const PerFrameCB frameData = MakeCameraFrameCB(core.GetCamera(), core.Layout().taaJitterNdcX, core.Layout().taaJitterNdcY);
    resources.Update(common.frameCB, &frameData, sizeof(PerFrameCB));

    // 速度は不透明の描画設定 (PSO) で描く。深度テクスチャは、シーンの深度を参照する。
    const VelocityScope scope{parts, out, SceneInput(core.PassInputs()),
        GetOrCreateMaterialPSO(resources, renderer::BlendMode::OPAQUE_BLEND, false),
        resources.RenderTargets().GetDepthTexture(core.Res().Target(resname::HDR))};

    // 本描画パスと同じ物体をもう一度判定するので、カリング統計はパスを抜けるときに打ち消す。
    // 本描画と同じ物体の可視判定をもう一度行うので、カリングの統計がパスの終了時に打ち消されるようにする (数えると 2 倍になるため)。
    const CullStatsRollback rollback(out);

    // 速度を描くのは «動いた物体» だけなので、束ねられるのは同じメッシュが揃って動いて
    // いるとき (回る歯車・同じ動きの群れ) に限られる。
    /// @see Docs/design/gpu-instancing.md
    // インスタンシング (同じメッシュをまとめて 1 回の命令で描く) のバッチ処理器。動いた物体だけを描くので、まとまるのは同じメッシュが揃って動くときだけ。
    InstanceBatcher batcher(visibility, out, velocity.velocityShader,
                            visibility.geometry.gpuInstancing
                                ? velocity.velocityInstancedShader
                                : renderer::ResourceHandle<renderer::ShaderTag>{},
                            false);

    // スキンドでない物体を順に処理する。ワールド行列が前フレームと同じ (動いていない) 物体は、速度が 0 なので描かない。
    for (const auto& object : scope.input.Objects()) {
        if (object.skinned || !MatchesView(core.CullingMask(), object)) {
            continue;
        }
        // 動いていない剛体は深度再投影を使うため、境界球と可視性を再計算しない。
        if (SameMatrix(object.world, object.previousWorld) || !IsRenderObjectVisible(visibility, out, object)) {
            continue;
        }
        DrawStaticVelocityItems(scope, batcher, object);
    }
    // バッチに溜まった描画を出し切る。次に描く繊維とスキンドでは b1 の意味が違うので、持ち越さない。
    // 繊維・スキンドへ進む前に吐き出す。b1 の意味 (2 枠目) が変わるので跨がせない。
    batcher.Flush();

    // スキンドメッシュ
    // world が静止していても風だけで繊維が動く。土台の SameMatrix 判定とは独立して提出する。
    // インスタンシングで描く物と、繊維 (風で揺れる細い物) の速度を描く。繊維は、ワールド行列が静止していても風で動くので、土台の判定とは別に描く。
    ExecuteInstanceVelocity(parts, out);
    ExecuteFiberVelocityPass(parts, out);
    resources.Update(common.frameCB, &frameData, sizeof(frameData));

    // スキンドメッシュの速度を描く。前フレームの骨の位置が必要なので、前フレームのスキニング情報が有効な物体だけが対象。
    if (!velocity.velocitySkinnedShader.IsValid()) {
        return;
    }

    for (const auto& object : scope.input.Objects()) {
        if (!object.skinned || !MatchesView(core.CullingMask(), object) || !object.previousSkinningValid ||
            !IsRenderObjectVisible(visibility, out, object)) {
            continue;
        }
        DrawSkinnedVelocityItems(scope, object);
    }
}

void VelocityPass::Setup(PassBuilder& builder) const
{
    // HDR を読み、速度テクスチャへ書くことを宣言する。
    builder.Read(resname::HDR).Write(resname::VELOCITY).WriteBlackboard(bbkey::VELOCITY_WRITTEN);
}

void VelocityPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 速度パスを実行する。
    ExecuteVelocityPass(in.Parts(), out);
}

FBZZ_DEFINE_PASS_WITH(VelocityPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
