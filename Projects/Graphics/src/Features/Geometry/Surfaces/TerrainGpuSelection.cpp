/// @file    TerrainGpuSelection.cpp
/// @brief   地形パッチの GPU 間接描画 (LOD と視錐台の GPU 選択) の準備と、描画呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainGpuSelection.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainLodSelection.hpp"
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::renderer {

bool UsesGpuIndirectTerrain(const RenderCullingState& culling, const GeometrySettings& geometry)
{
    // 地形を、GPU が選んだ描画引数による間接描画で描くべきかを返す。視錐台カリングが有効で、CPU の遮蔽判定は使わず、描画モードが GPU 間接かメッシュシェーダーのときに真。
    return culling.frustumCullingEnabled && !culling.occlusionCullingEnabled
        && (geometry.drawMode == GeometryDrawMode::GPU_INDIRECT || geometry.drawMode == GeometryDrawMode::MESH_SHADER);
}

/// @note LOD (遠いほど粗くする詳細度の段階) は色と影のどちらでも見ているカメラで決める。ライトの視錐台は可視判定にだけ使う。
bool PrepareTerrainGpu(const ViewVisibility& visibility, const RenderTerrainInput& input,
    const math::Frustum& frustum, GpuGeometryDispatch& output, bool selection, ComputeCall* deferred)
{
    // GPU に、地形の各区画 (パッチ) の LOD 選択と視錐台カリングを実行させる準備をする。結果は output に入り、後の間接描画が引数として使う。
    // selection が真のときは選択マスク用で、LOD を最も細かいものに固定する。必要な GPU バッファやシェーダーがそろっていなければ偽を返す。
    if ((visibility.geometry.drawMode != GeometryDrawMode::GPU_INDIRECT
        && visibility.geometry.drawMode != GeometryDrawMode::MESH_SHADER) || !visibility.core.Info().SupportsIndirectDraw()
        || input.patches.empty() || !visibility.core.Resources().Get(input.gpuHeights)
        || !visibility.core.Resources().Get(input.gpuPatches)
        || (deferred ? !HasTerrainBuffer(visibility.core.Resources(), input.gpuIndices) : !visibility.core.Resources().Get(input.gpuIndices))) {
        return false;
    }
    // 色・GBuffer・影のすべてのシェーダーがそろってから LOD を選ぶ。一部だけ欠けた状態で選ぶと、選択結果が使われないまま無駄になるため。
    // All visible and shadow variants must be ready before selecting a GPU LOD for either pass.
    for (const auto variant : {TerrainShaderVariant::COLOR, TerrainShaderVariant::GBUFFER, TerrainShaderVariant::SHADOW}) {
        if (!visibility.core.Resources().Get(TerrainGpuResources::GpuShader(visibility.core.Resources(), variant))) {
            return false;
        }
    }
    // 視錐台の 6 平面とカメラ位置・射影の縮尺を、GPU の選択処理へ渡す形に詰める。縮尺は、画面上の大きさ (ピクセル) から LOD を決めるために使う。
    GpuGeometrySelectionView view;
    for (int i = 0; i < math::Frustum::PLANE_COUNT; ++i) {
        const auto& plane = frustum.GetPlane(i);
        view.frustumPlanes[i] = {plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
    }
    const float projectionScale = std::abs(visibility.core.GetCamera().GetProjectionMatrix().m[1][1])
        * static_cast<float>(std::max(visibility.core.Layout().height, 1u)) * 0.5f;
    view.cameraAndProjectionScale = {visibility.core.GetCamera().m_position.x, visibility.core.GetCamera().m_position.y,
        visibility.core.GetCamera().m_position.z, projectionScale};
    view.projectionMetrics = {projectionScale, 16.0f, std::max(visibility.core.GetCamera().m_near, 0.001f),
        GetProjectionModeTraits(visibility.core.GetCamera().m_projection).shaderFlag};
    const auto& world = input.constants.worldMatrix;
    // ワールド行列の XZ 方向の成分のフロベニウスノルム (全要素の 2 乗和の平方根) を、伸び率の上限として使う。拡大が非均一・負の拡大・せん断でも、伸び率を小さく見積もらない。
    const float stretch = std::sqrt(world.m[0][0]*world.m[0][0] + world.m[0][2]*world.m[0][2]
        + world.m[1][0]*world.m[1][0] + world.m[1][2]*world.m[1][2]
        + world.m[2][0]*world.m[2][0] + world.m[2][2]*world.m[2][2]);
    // 区画ごとに、GPU へ渡す候補 (境界の箱・使える LOD の数・LOD ごとのインデックス数と大きさ) を作る。
    std::vector<GpuGeometryCandidate> candidates;
    candidates.reserve(input.patches.size());
    static_assert(TERRAIN_LOD_STEPS.size() <= kGpuGeometryMaxLods);
    for (const auto& patch : input.patches) {
        const auto bounds = terrain_lod_detail::TerrainWorldBounds(world, patch.aabbMin, patch.aabbMax);
        GpuGeometryCandidate candidate;
        candidate.boundsMin = {bounds[0].x, bounds[0].y, bounds[0].z, 0};
        candidate.boundsMax = {bounds[1].x, bounds[1].y, bounds[1].z, 0};
        candidate.lodCount = 1;
        // 選択マスク用でない通常の描画では、遠くの区画が粗い LOD も使えるようにする。ただし繊維 (草など) を載せる区画は、細かさを保つために粗い LOD を使わない。
        if (!selection && !terrain_lod_detail::PreserveFiberTerrainDetail(input, patch, visibility.core.GetCamera().m_position)) {
            candidate.lodCount = static_cast<uint32_t>(TERRAIN_FAR_LOD_INDEX);
            if (input.farLodDistance > 0.0f && terrain_lod_detail::UseFarTerrainLOD(input, patch,
                terrain_lod_detail::TerrainLODDistanceSquared(input, patch, visibility.core.GetCamera().m_position))) {
                ++candidate.lodCount;
            }
        }
        for (uint32_t lod = 0; lod < candidate.lodCount; ++lod) {
            candidate.lods[lod] = {patch.indexCountLOD[lod], patch.gpuStartIndexLOD[lod], 0,
                patch.gpuPatch.columns * patch.gpuPatch.rows,
                std::max(patch.gpuPatch.cellSize * stretch * static_cast<float>(TERRAIN_LOD_STEPS[lod]), 0.0001f), {}};
        }
        candidates.push_back(candidate);
    }
    // 選択処理を実行する。deferred が渡されたときは、すぐ実行せずに、後で実行する呼び出しとして組み立てる。
    auto& service = TerrainGpuResources::Selection(visibility.core.Resources());
    if (deferred) {
        return service.PrepareDispatch(visibility.core.Commands(), visibility.core.Info(), visibility.core.Resources(),
            {view, candidates, input.gpuIndexCount, input.gpuVertexCapacity}, *deferred, output);
    }
    return service.Prepare(visibility.core.Commands(), visibility.core.Info(), visibility.core.Resources(),
        {view, candidates, input.gpuIndexCount, input.gpuVertexCapacity}, output);
}

void BindTerrainGpu(DrawCall& call, const RenderTerrainInput& input,
    const GpuGeometryDispatch& dispatch, size_t patchIndex, ResourceHandle<ShaderTag> shader)
{
    // GPU が決めた描画引数 (どの区画をどの LOD で何個描くか) を、地形の描画コールへ結び付ける。頂点は持たず、高さとパッチの情報を頂点シェーダーが読む。
    call.vertexBuffer = {};
    call.indexBuffer = input.gpuIndices;
    call.shader = shader;
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = input.gpuHeights;
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = input.gpuPatches;
    call.indirectArguments = dispatch.indirectArguments;
    call.indirectArgumentOffset = dispatch.indirectArgumentOffset + patchIndex * kGpuGeometryIndexedArgumentStride;
    call.indirectInstanceOffset = true;
}

} // namespace fbzz::renderer
