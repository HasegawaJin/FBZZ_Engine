/// @file    ShadowCasterSubmission.cpp
/// @brief   収集済みの影 caster を、メッシュ・切り抜き・スキン・メッシュレットの別で DrawCall へ組み立てて提出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 切り抜き・風のある材質の影が使う GPU 資源 (MaskedShadowResources) もここで作る。
#include "ShadowCaster.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <span>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer::shadow_detail {

void MaskedShadowResources::CreateResources(ResourceManager& resources)
{
    // 切り抜き (アルファ) や風のある材質の影に使うシェーダーと定数バッファーを作る。
    // シェーダーは、通常・インスタンス描画・スキンメッシュの 3 種類。
    constexpr std::array<const char*,3> paths{"Assets/Shaders/Pipeline/Shadow/AlphaShadow.hlsl",
        "Assets/Shaders/Pipeline/Shadow/AlphaShadowInstanced.hlsl","Assets/Shaders/Pipeline/Shadow/AlphaShadowSkinned.hlsl"};
    for (size_t i=0; i<3; ++i) {
        shaders[i]=resources.Shaders().Load(paths[i]);
    }
    // 材質の値 (GBuffer 用のパラメーター) を渡す定数バッファー。サイズは 96 バイト。
    material=resources.Buffers().CreateConstant(96);
}

void MaskedShadowResources::ReleaseResources(ResourceManager& resources)
{
    // 作った定数バッファーを解放し、記録していた直前の材質の内容も捨てる。
    resources.Release(material);
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    shaders={};
    material={};
    lastMaterial={};
    hasMaterial=false;
}

MaskedShadowResources& MaskedShadows(ResourceManager& resources)
{
    // ResourceManager ごとに 1 つ持つ切り抜き影用の資源を取り出す。無ければ作られる。
    return resources.Lifetime().AcquireOwnedSystem<MaskedShadowResources>();
}

namespace {
/// 1 つの影ビューを描く間の共有状態。通常と切り抜きの 2 つの束ね役を、同じ順で提出・無効化するための窓口も持つ。
struct ShadowEmitState {
    const ViewVisibility& vis;              ///< 可視性の束 (共通部分・設定の節)。
    RenderPassOutputs& out;            ///< 統計と提出数の書き込み先。
    const ShadowEmitView& view;        ///< 描く影ビューの指定。
    MaskedShadowResources& masked;     ///< 切り抜き・風の材質の影に使う資源。
    InstanceBatcher& batcher;          ///< 通常の材質の束ね役。
    InstanceBatcher& maskedBatch;      ///< 切り抜き材質の束ね役。
    MeshletClusterView clusterView;    ///< メッシュレットでクラスターを間引くための視点情報。

    /// 溜まっている描画を、通常 -> 切り抜きの順にすべて提出する。
    void FlushAll()
    {
        batcher.Flush();
        maskedBatch.Flush();
    }

    /// 束ね役が覚えている物体定数 (b1) を、外から上書きしたので無効にして、次に必ず書き直させる。
    void InvalidateAll()
    {
        batcher.InvalidateObjectConstants();
        maskedBatch.InvalidateObjectConstants();
    }
};

/// この caster が、このビューに映り、フィルターの対象かを返す。
/// 方向光 (カスケード) か点光源かで見るマスクを切り替える。ビットが立っていなければ映らない。
/// フィルターが静的キャッシュ用か動的のみ用かで合わない caster は飛ばす (キャッシュする影と毎フレーム描く影を別パスで描き分けるため)。
bool IsCasterInView(const ShadowCaster& caster, const ShadowEmitView& view)
{
    const uint32_t mask = view.punctual ? caster.punctualMask : caster.cascadeMask;
    if ((mask & (1u << view.viewIndex)) == 0) {
        return false;
    }
    const bool cacheable = view.punctual ? caster.punctualCache : caster.staticCache;
    return view.filter == ShadowCasterFilter::ALL || (view.filter == ShadowCasterFilter::STATIC_ONLY) == cacheable;
}

/// 描く caster を決める。アルファや風などを持つ形状の位置は維持し、差し替え可能な位置だけをこのタイルの順序で埋める。
/// まとめて描ける caster は、事前に作った並び順 (directionalBatchOrder) で取り出す。同じキーの caster が隣り合い、束ねやすくなる。
const ShadowCaster& PickOrderedCaster(const std::vector<ShadowCaster>& casters, const ShadowCaster& slot, const ShadowEmitView& view,
    std::span<const DirectionalShadowBatchEntry>::iterator& nextBatch)
{
    if (view.directionalBatchOrder.empty() || !slot.directionalBatchable) {
        return slot;
    }
    const uint32_t viewBit = 1u << view.viewIndex;
    const auto next = std::find_if(nextBatch, view.directionalBatchOrder.end(), [&](const auto& entry) {
        return (casters[entry.casterIndex].cascadeMask & viewBit) != 0;
    });
    assert(next != view.directionalBatchOrder.end());
    nextBatch = next + 1;
    return casters[next->casterIndex];
}

/// 描画命令の頂点・インデックス・シェーダー・カメラ定数を設定する。スキンの準備済み出力が使えなければ描けないので false。
/// common は既定の PSO とカメラ定数を持つフレーム共通の資源。
bool BindCasterGeometry(const CommonRenderResources& common, const ShadowCaster& caster, DrawCall& dc)
{
    dc.vertexBuffer       = caster.vertexBuffer;
    dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = caster.gpuBones.current;
    // スキンメッシュは、準備済みのスキニング結果を束縛する。結果が使えなければ描けないので飛ばす。
    if (caster.skinned && caster.item && !BindPreparedSkinningOutput(*caster.item, dc)) {
        return false;
    }
    // 変形済みの頂点バッファーがあり、頂点シェーダーのスキニングも使わない場合は、変形の元になる頂点バッファーを指定する。
    if (caster.skinned && caster.item && caster.item->Geometry().deformedVertexBuffer.IsValid()
        && !caster.skinningCB.IsValid()) {
        dc.deformationSource = caster.item->Geometry().skinningVertexBuffer;
    }
    dc.indexBuffer        = caster.indexBuffer;
    dc.indexCount         = caster.indexCount;
    dc.shader             = caster.shader;
    dc.pipelineState      = common.defaultPSO;
    dc.constantBuffers[cb::CAMERA] = common.frameCB;
    return true;
}

/// 材質に合わせた影の PSO を選ぶ。色を出さず深度だけを描ける条件 (切り抜きではない・スキンではない・LOD ディザ中ではない・CPU 描画モード) なら、深度専用の PSO を使う。
void SelectCasterPipeline(const ViewVisibility& vis, const ShadowCaster& caster, bool maskedSurface, DrawCall& dc)
{
    if (!caster.item) {
        return;
    }
    const auto& material = caster.item->material;
    // 通常の影 PS は LOD 遷移時の画素破棄だけを行う。
    const bool depthOnly = !maskedSurface && !caster.skinned && caster.lodDither == 0.0f
        && vis.geometry.drawMode == GeometryDrawMode::CPU;
    if (depthOnly) {
        dc.pipelineState = GetOrCreateOpaqueShadowPSO(vis.core.Resources(), material.doubleSided,
            material.depthBias, material.depthBiasSlope);
        return;
    }
    dc.pipelineState = GetOrCreateMaterialPSO(vis.core.Resources(), BlendMode::OPAQUE_BLEND,
        material.doubleSided, material.depthBias, material.depthBiasSlope, renderer::MaterialFillMode::SOLID);
}

/// 切り抜き・風の材質の描画準備。通常の束ねを先に提出 (Flush) してから、切り抜き用シェーダーに切り替える。使えなければ false。
bool BindMaskedSurface(ShadowEmitState& state, const ShadowCaster& caster, DrawCall& dc)
{
    auto& resources = state.vis.core.Resources();
    auto& masked = state.masked;
    state.batcher.Flush();
    const auto& material = caster.item->material;
    dc.shader = caster.skinningCB.IsValid() ? masked.shaders[2] : masked.shaders[0];
    if (!resources.Get(dc.shader) || !resources.Get(masked.material)) {
        return false;
    }
    // 材質の値が直前と違うときだけ、定数バッファーを更新する。更新前に、古い値の描画を提出して順序を守る。
    if (!masked.hasMaterial || masked.lastMaterial != material.gbufferParams) {
        state.maskedBatch.Flush();
        resources.Update(masked.material, material.gbufferParams.data(), material.gbufferParams.size());
        masked.lastMaterial = material.gbufferParams;
        masked.hasMaterial = true;
    }
    dc.constantBuffers[cb::MATERIAL] = masked.material;
    for (size_t i = 0; i < material.textures.size(); ++i) {
        dc.textures[i] = material.textures[i];
    }
    return true;
}

/// メッシュシェーダー描画のモードでは、メッシュレット (メッシュを小さな塊に分けたもの) として描く。準備できれば束ねの待ちを先に提出し、
/// 物体の定数を書いて専用の命令で描く。描いたら true (束ね役へは入れない)。
bool TrySubmitCasterMeshlet(ShadowEmitState& state, const ShadowCaster& caster, bool maskedSurface, const PerObjectCB& objData,
    const DrawCall& dc)
{
    const auto& core = state.vis.core;
    auto& out = state.out;
    if (state.vis.geometry.drawMode != GeometryDrawMode::MESH_SHADER || !caster.item) {
        return false;
    }
    renderer::DrawCall meshCall = dc;
    auto objectClusterView = state.clusterView;
    if (caster.skinned) {
        objectClusterView.skinDisplacement = caster.skinClusterDisplacement;
    }
    const auto meshPass = maskedSurface ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
    const MeshletDrawRequest meshRequest{state.view.viewProjection, caster.world, meshPass, *caster.item, caster.skinned,
        true, false, !caster.staticCache && caster.lodDither == 0.0f ? &objectClusterView : nullptr};
    if (!TryPrepareMeshletDraw(core.Resources(), core.Info(), core.ResourceOps(), meshRequest, meshCall)) {
        return false;
    }
    state.FlushAll();
    const auto& common = core.Owner<CommonRenderResources>();
    core.Resources().Update(common.objectCB, &objData, sizeof(objData));
    meshCall.constantBuffers[cb::OBJECT] = common.objectCB;
    SubmitMeshletDraw(core, out, meshCall, meshPass);
    state.InvalidateAll();
    return true;
}

/// caster 1 件を描画命令にして、束ね役へ追加する (メッシュレットで描けるならその場で提出する)。
void EmitOneCaster(ShadowEmitState& state, const ShadowCaster& caster)
{
    const auto& core = state.vis.core;
    // 物体ごとの定数 (ワールド行列・LOD ディザ・GPU 骨の有無とオフセット) を作る。
    PerObjectCB objData{};
    objData.world          = caster.world;
    objData.objectParams.x = caster.lodDither;
    objData.objectParams.z = caster.gpuBones.current.IsValid() ? 1.0f : 0.0f;
    objData.objectParams.w = static_cast<float>(caster.gpuBones.currentOffset);

    // ここから 1 件ぶんの描画命令 (DrawCall) を組み立てる。
    renderer::DrawCall dc;
    if (!BindCasterGeometry(core.Owner<CommonRenderResources>(), caster, dc)) {
        return;
    }
    // アルファ切り抜き、または風で揺れる材質かを調べる。この 2 つは通常の深度のみの描画ができず、材質専用の処理が要る (maskedSurface)。
    const bool alpha = caster.item && caster.item->material.alphaCutoff > 0.0f;
    const float windStrength = caster.item ? ReadShadowWindStrength(caster.item->material) : 0.0f;
    const bool maskedSurface = alpha || windStrength > 0.0f;
    // 風の材質には、風の動きを表す定数を渡す。
    if (windStrength > 0.0f) {
        dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(core);
    }
    SelectCasterPipeline(state.vis, caster, maskedSurface, dc);
    if (maskedSurface) {
        if (!BindMaskedSurface(state, caster, dc)) {
            return;
        }
    } else {
        // 切り抜きではない caster が来たら、切り抜き側で溜まっている描画を先に提出する。
        state.maskedBatch.Flush();
    }
    // 頂点シェーダー用のスキニング定数 (骨の行列) を渡す。VS スキニングの caster は b1 の world も使うが、束ねないので従来どおり載る。
    if (caster.skinningCB.IsValid() && !caster.gpuBones.current.IsValid()) {
        dc.constantBuffers[cb::SKINNING] = caster.skinningCB;
    }
    if (TrySubmitCasterMeshlet(state, caster, maskedSurface, objData, dc)) {
        return;
    }
    // 通常の描画は、束ね (バッチ) へ追加する。実際の提出は Flush で行う。切り抜き材質は専用のバッチに入れる。
    (maskedSurface ? state.maskedBatch : state.batcher).Add(dc, objData, caster.worldSphere);
}
} // namespace

/// @note b1 は 1 本を使い回すため更新と Submit は交互に行う。同一オブジェクトの連続 submesh は
/// @note world が同じなので InstanceBatcher が載せ直しを省く。
/// @note 方向光の動的な不透明メッシュ以外は、収集時の深度順を使う。
void EmitShadowCasters(const ViewVisibility& vis, RenderPassOutputs& out, const std::vector<ShadowCaster>& casters, const ShadowEmitView& view)
{
    // 集めた影 caster を、1 つの影のビュー (カスケード 1 枚、またはライトの 1 面) へ描く命令にして提出する関数。影の描画パスの中で、ビューごとに呼ばれる。
    // 定数バッファー b1 (物体ごとの値) は 1 本を使い回すので、更新と提出を交互に行う。
    // この影ビューの視錐台。インスタンス描画で、見えない物体を除くのに使う。
    const auto gpuFrustum = math::Frustum::FromViewProjection(view.viewProjection);
    auto& masked=MaskedShadows(vis.core.Resources());
    // インスタンス描画のまとめ役 (InstanceBatcher) を 2 つ作る。1 つは切り抜き材質用、もう 1 つは通常の材質用。
    // 同じメッシュと材質の描画を束ね、1 回の命令で複数個を描けるようにする。GPU インスタンシングの設定が無効なら、インスタンス用シェーダーは渡さない。
    InstanceBatcher maskedBatch(vis, out, masked.shaders[0],vis.geometry.gpuInstancing ? masked.shaders[1] : ResourceHandle<ShaderTag>{},true,&gpuFrustum);
    const auto& shadow = vis.core.Owner<ShadowResources>();
    InstanceBatcher batcher(vis, out, shadow.shadowShader,
                            vis.geometry.gpuInstancing
                                ? shadow.shadowInstancedShader
                                : renderer::ResourceHandle<renderer::ShaderTag>{},
                            true, &gpuFrustum);
    // メッシュシェーダー描画 (メッシュレット) で、クラスターを間引くための視点情報も渡す。
    ShadowEmitState state{vis, out, view, masked, batcher, maskedBatch, {view.viewProjection, view.viewportSize, view.viewportSize}};

    auto nextBatch = view.directionalBatchOrder.begin();
    // caster を 1 つずつ見て、このビューに映るものだけ描く。
    for (const auto& casterSlot : casters) {
        if (!IsCasterInView(casterSlot, view)) {
            continue;
        }
        EmitOneCaster(state, PickOrderedCaster(casters, casterSlot, view, nextBatch));
    }
    // 最後に、溜まっている描画をすべて提出する。
    state.FlushAll();
}

} // namespace fbzz::renderer::shadow_detail
