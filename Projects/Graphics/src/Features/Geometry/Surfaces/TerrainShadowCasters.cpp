/// @file    TerrainShadowCasters.cpp
/// @brief   地形の影の描画 (ライトの視錐台へ描けるチャンクの提出) と、影の PSO の要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainGpuSelection.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainMeshletView.hpp"
#include "TerrainShadowBatch.hpp"

namespace fbzz::renderer {

namespace {
/// 1 つの地形について、影の描画に必要な GPU 選択・メッシュシェーダーの準備結果。
struct TerrainShadowInputState {
    TerrainMeshletView meshView;      ///< メッシュシェーダーで描くときの視錐台カリングなどの束縛。無効なら使わない。
    ResourceHandle<ShaderTag> gpuShader; ///< GPU 選択の描画に使うシェーダー。
    GpuGeometryDispatch gpuDispatch;  ///< GPU が LOD を選んだ結果の間接引数。
    bool gpu = false;                 ///< GPU が選ぶ方式で描くか。偽なら CPU で LOD を選ぶ。
};

/// 影を落とす対象の地形かを判定する。レイヤーがカリングマスクに無い地形、焼き込み済みの静的深度と二重になる地形、フィルターの対象外の地形は描かない。
bool IsTerrainShadowCaster(const ViewVisibility& visibility, const RenderTerrainInput& input, const TerrainShadowSelection& selection)
{
    if (input.layer >= 32 || (visibility.core.CullingMask() & (1u << input.layer)) == 0) {
        return false;
    }
    // 焼き込み済みの静的な深度を使うときは、その地形を描かない (二重に描かないため)。フィルターで、静的か動的かの一方だけに絞ることもある。
    if (selection.usesBakedStaticDepth && IsDirectionalShadowBakeTerrain(input)) {
        return false;
    }
    const auto filter = selection.filter;
    if (filter != TerrainShadowCasterFilter::ALL
        && (filter == TerrainShadowCasterFilter::STATIC_ONLY) != IsStaticShadowTerrain(visibility, input)) {
        return false;
    }
    return true;
}

/// 事前に準備された GPU 選択の結果 (batch) の中から、この地形の分を取り出して使えるかを確かめる。
/// 世代とフレームが今のものでなければ使えない。使えるときだけ state へ書き込む。
void UseTerrainShadowPreparedSet(const ViewVisibility& visibility, const RenderTerrainInput& input, const TerrainShadowSelection& selection,
    size_t terrainIndex, TerrainShadowInputState& state)
{
    auto& resources = visibility.core.Resources();
    const auto& batch = *selection.batch;
    if (batch.scene != visibility.core.PassInputs().renderInputs || !batch.resourceEpoch.IsCurrent(resources)
        || batch.resourceFrame != resources.Lifetime().FrameStamp()) {
        return;
    }
    const size_t entry = selection.viewIndex * visibility.core.PassInputs().renderInputs->View().terrains.size() + terrainIndex;
    if (entry >= batch.sets.size()) {
        return;
    }
    const auto& prepared = batch.sets[entry];
    state.gpuShader = prepared.shader;
    state.gpuDispatch = prepared.dispatch;
    state.gpu = prepared.commandIndex < selection.receipts.size() && selection.receipts[prepared.commandIndex]
        && resources.Get(state.gpuShader) && resources.Get(state.gpuDispatch.indirectArguments)
        && resources.Get(input.gpuHeights) && resources.Get(input.gpuPatches)
        && HasTerrainBuffer(resources, input.gpuIndices);
}

/// GPU で LOD を選ぶ描画を使う場合の準備。事前に準備された結果 (batch) があれば使い、無ければここで GPU の選択を準備する。
void PrepareTerrainShadowGpu(const ViewVisibility& visibility, const RenderTerrainInput& input, const math::Frustum& lightFrustum,
    const TerrainShadowSelection& selection, size_t terrainIndex, TerrainShadowInputState& state)
{
    if (!selection.batch) {
        state.gpuShader = TerrainGpuResources::GpuShader(visibility.core.Resources(), TerrainShaderVariant::SHADOW);
        state.gpu = visibility.core.Resources().Get(state.gpuShader) && PrepareTerrainGpu(visibility, input, lightFrustum, state.gpuDispatch);
        return;
    }
    UseTerrainShadowPreparedSet(visibility, input, selection, terrainIndex, state);
}

/// 影用の描画コールの共通部分 (頂点・インデックス・シェーダー・PSO・定数バッファ) を組み立てる。
renderer::DrawCall MakeTerrainShadowDrawCall(const TerrainShadowHandles& handles, const RenderTerrainPatch& chunk, int lod)
{
    renderer::DrawCall dc;
    dc.vertexBuffer       = chunk.vertexBuffer;
    dc.indexBuffer        = chunk.indexBufferLOD[lod];
    dc.indexCount         = chunk.indexCountLOD[lod];
    dc.shader             = handles.shadowShader;
    dc.pipelineState      = handles.pipelineState;
    dc.layer              = renderer::RenderLayer::OPAQUE_LAYER;
    dc.topology           = renderer::PrimitiveTopology::TRIANGLE_LIST;
    dc.constantBuffers[cb::CAMERA] = handles.frameCB;
    dc.constantBuffers[cb::OBJECT] = handles.objectCB;
    return dc;
}

/// 1 つの地形の区画を、影の深度テクスチャへ描く。GPU が選ぶ方式でなければ、ライトの視錐台の外の区画は描かず、LOD は CPU で選ぶ。
void SubmitTerrainShadowChunks(const ViewVisibility& visibility, RenderPassOutputs& out, const math::Frustum& lightFrustum, const TerrainShadowHandles& handles,
    const RenderTerrainInput& input, TerrainShadowInputState& state)
{
    const auto& world = input.constants.worldMatrix;
    size_t patchIndex = 0;
    for (const auto& chunk : input.patches) {
        const size_t currentPatch = patchIndex++;
        if (!state.gpu && !IsTerrainChunkVisible(lightFrustum, world, chunk.aabbMin, chunk.aabbMax)) {
            continue;
        }
        const int lod = terrain_lod_detail::SelectTerrainLOD(input, chunk, visibility.core.GetCamera().m_position);
        if (chunk.indexCountLOD[lod] == 0) {
            continue;
        }

        // 影用の描画コールを組み立てる。メッシュシェーダーで描けるならそれで、そうでなければ GPU 間接描画かトライアングルストリップで描く。
        auto dc = MakeTerrainShadowDrawCall(handles, chunk, lod);
        if (state.meshView.Bind(visibility.core.Resources(), dc)) {
            FBZZ_PROFILE_SCOPE("TerrainMeshlet::Submit");
            SubmitCountedShadow(visibility.core, out, dc);
            continue;
        }
        if (state.gpu) {
            BindTerrainGpu(dc, input, state.gpuDispatch, currentPatch, state.gpuShader);
        } else {
            BindTerrainStrip(visibility.geometry, chunk, lod, dc);
        }
        SubmitCountedShadow(visibility.core, out, dc);
    }
}

void SubmitTerrainShadowCastersImpl(const ViewVisibility& visibility, RenderPassOutputs& out, const math::Frustum& lightFrustum,
    const TerrainShadowHandles& handles, const TerrainShadowSelection& selection)
{
    // 影を落とす地形の区画を、指定されたライトの視錐台に対して描く (影の深度テクスチャへ書く) 共通処理。
    // GPU で LOD を選んだ結果 (batch) があればそれを使い、無ければ CPU で LOD を選び、メッシュシェーダーが使えるときはそれで描く。
    // ライト種別・shadow atlas・cascade の選択は ShadowPass 側に閉じ込め、
    // 影のシェーダーと PSO が無ければ描けない。描画データも必要。
    if (!handles.shadowShader.IsValid() || !handles.pipelineState.IsValid()) {
        return;
    }
    const auto scene = visibility.core.PassInputs().renderInputs;
    if (!scene) {
        return;
    }
    auto& resources = visibility.core.Resources();
    // メッシュシェーダーで描けるか (対応していて、PSO が SOLID であるか) を調べ、使えるならメッシュシェーダー用のシェーダーを用意する。
    const bool terrainMeshlets = selection.lightViewProjection && TerrainMeshletView::IsSupported(visibility);
    const auto* pipeline = terrainMeshlets ? resources.Get(handles.pipelineState) : nullptr;
    const auto meshShader = pipeline && pipeline->GetDesc().rasterizer == RasterizerMode::SOLID
        ? TerrainGpuResources::MeshletShader(resources, TerrainShaderVariant::SHADOW) : ResourceHandle<ShaderTag>{};
    for (size_t index = 0; index < scene->View().terrains.size(); ++index) {
        const auto& input = scene->View().terrains[index];
        if (!IsTerrainShadowCaster(visibility, input, selection)) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        // 地形のワールド行列と、法線用の逆転置行列を、オブジェクト定数として書き込む。
        PerObjectCB object{};
        object.world = world;
        object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        resources.Update(handles.objectCB, &object, sizeof(object));
        TerrainShadowInputState state;
        if (meshShader.IsValid()) {
            state.meshView = TerrainMeshletView::Make(meshShader, lightFrustum, world, *selection.lightViewProjection);
        }
        if (!terrainMeshlets && UsesGpuIndirectTerrain(visibility.culling, visibility.geometry)) {
            PrepareTerrainShadowGpu(visibility, input, lightFrustum, selection, index, state);
        }
        SubmitTerrainShadowChunks(visibility, out, lightFrustum, handles, input, state);
    }
}
} // namespace

void SubmitTerrainShadowBatchView(const ViewVisibility& visibility, RenderPassOutputs& out, const math::Frustum& frustum,
    const TerrainShadowHandles& handles, const TerrainShadowSelection& selection)
{
    // 事前に準備された GPU の選択結果 (selection.batch) を使って、1 つのビュー (カスケードなど) に対する地形の影を描く。
    SubmitTerrainShadowCastersImpl(visibility, out, frustum, handles, selection);
}

} // namespace fbzz::renderer
