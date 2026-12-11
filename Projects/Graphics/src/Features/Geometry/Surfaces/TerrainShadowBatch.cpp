/// @file    TerrainShadowBatch.cpp
/// @brief   地形の影のキャッシュ鍵と、影ビューごとの GPU 選別 (アトラス描画より前に記録する) の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainShadowBatch.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "TerrainChunkCulling.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainGpuSelection.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainMeshletView.hpp"
#include "../Instancing/InstanceShadowBatch.hpp"
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <bit>
#include <cstdint>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

bool IsStaticShadowTerrain(const ViewVisibility& visibility, const RenderTerrainInput& input)
{
    // 静的な地形の影 (ライトと地形が動かないので、結果を保存して使い回せる影) として扱ってよい地形かを返す。形状のハッシュがあり、GPU 間接描画ではない (またはメッシュシェーダー描画の) ときに真。
    return IsDirectionalShadowBakeTerrain(input) && input.shadowBakeGeometryHash != 0
        && (!UsesGpuIndirectTerrain(visibility.culling, visibility.geometry) || TerrainMeshletView::IsSupported(visibility));
}

std::array<uint64_t, kMaxShadowCascades> TerrainShadowCacheContentKeys(const ViewVisibility& visibility, uint32_t mask)
{
    // ハッシュには FNV-1a (値を 1 つずつ混ぜて 64 ビットにまとめる簡単な方式) を使う。
    // カスケードごとに、地形の影の「内容を表す鍵」(ハッシュ値) を求める。鍵が前回と同じなら、保存した影をそのまま使える。
    // 地形の形状・ワールド行列・そのカスケードに入る区画と LOD から鍵を作るので、どれかが変わると鍵も変わる。
    constexpr uint64_t HASH_OFFSET = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
    std::array<uint64_t, kMaxShadowCascades> keys;
    keys.fill(HASH_OFFSET);
    mask &= (1u << kMaxShadowCascades) - 1u;
    if (!visibility.core.PassInputs().renderInputs || mask == 0) {
        return keys;
    }
    // 鍵に値を 1 つ混ぜる関数。
    const auto append = [](uint64_t& key, uint64_t value) { key = (key ^ value) * ::fbzz::util::FNV1A_64_PRIME; };
    for (const auto& input : visibility.core.PassInputs().renderInputs->View().terrains) {
        if (input.layer >= 32 || (visibility.core.CullingMask() & (1u << input.layer)) == 0
            || !IsStaticShadowTerrain(visibility, input)) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        std::array<uint64_t, kMaxShadowCascades> patchKeys;
        patchKeys.fill(HASH_OFFSET);
        uint32_t terrainMask = 0;
        for (size_t patchIndex = 0; patchIndex < input.patches.size(); ++patchIndex) {
            const auto& patch = input.patches[patchIndex];
            const auto bounds = ComputeTerrainChunkCullBounds(world, patch.aabbMin, patch.aabbMax);
            uint32_t patchMask = 0;
            // 区画 (パッチ) ごとに、その区画がどのカスケード (視点からの距離で分けた影の範囲) の視錐台に入るかを、ビットの集合として求める。
            for (uint32_t candidates = mask; candidates != 0; candidates &= candidates - 1u) {
                const auto cascade = std::countr_zero(candidates);
                if (visibility.core.PassInputs().Lighting().shadowCascades[cascade].frustum.IntersectsAABB(bounds.center, bounds.halfExtents)) {
                    patchMask |= 1u << cascade;
                }
            }
            if (patchMask == 0) {
                continue;
            }
            // どのカスケードにも入る区画だけ、LOD を選び、鍵へ区画の番号と LOD を混ぜる。
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, visibility.core.GetCamera().m_position);
            if (patch.indexCountLOD[lod] == 0) {
                continue;
            }
            terrainMask |= patchMask;
            for (; patchMask != 0; patchMask &= patchMask - 1u) {
                auto& key = patchKeys[std::countr_zero(patchMask)];
                append(key, patchIndex);
                append(key, static_cast<uint64_t>(lod));
            }
        }
        if (terrainMask == 0) {
            continue;
        }
        // 地形全体の鍵。形状のハッシュにワールド行列の全要素を混ぜて作り、地形を動かすと鍵が変わるようにする。
        uint64_t terrainKey = input.shadowBakeGeometryHash;
        for (const auto& row : world.m) {
            for (const float value : row) {
                append(terrainKey, std::bit_cast<uint32_t>(value));
            }
        }
        for (; terrainMask != 0; terrainMask &= terrainMask - 1u) {
            const auto cascade = std::countr_zero(terrainMask);
            append(keys[cascade], terrainKey);
            append(keys[cascade], patchKeys[cascade]);
        }
    }
    return keys;
}

PreparedTerrainShadowBatch PrepareTerrainShadowBatch(const ViewVisibility& visibility,
    std::span<const InstanceShadowView> views, std::vector<ComputeCall>& commands, size_t bakedViewIndex)
{
    // 影のためのビュー (カスケードなど) ごと・地形ごとに、GPU の LOD 選択と視錐台カリングの呼び出しを、まとめて前もって準備する。
    // 呼び出しは commands へ積み、後でまとめて実行される。実行結果は、影の描画 (SubmitTerrainShadowBatchView) が使う。
    PreparedTerrainShadowBatch batch;
    batch.scene = visibility.core.PassInputs().renderInputs;
    batch.resourceEpoch = visibility.core.Resources().Lifetime().CurrentEpoch();
    batch.resourceFrame = visibility.core.Resources().Lifetime().FrameStamp();
    // 地形が無い、GPU 間接描画ではない、メッシュシェーダー描画を使う、影のシェーダーが無い場合は、準備しない (空の結果を返す)。
    if (!batch.scene || batch.scene->View().terrains.empty() || !UsesGpuIndirectTerrain(visibility.culling, visibility.geometry)
        || TerrainMeshletView::IsSupported(visibility)
        || !visibility.core.Owner<ShadowResources>().shadowShader.IsValid() || !visibility.core.Owner<CommonRenderResources>().defaultPSO.IsValid()) {
        return batch;
    }
    const auto shader = TerrainGpuResources::GpuShader(visibility.core.Resources(), TerrainShaderVariant::SHADOW);
    if (!visibility.core.Resources().Get(shader)) {
        return batch;
    }
    const auto& terrains = batch.scene->View().terrains;
    // ビューと地形の組み合わせごとに準備する。焼き込み済みの静的な影のビューで、焼き込み対象の地形は飛ばす。
    batch.sets.resize(views.size() * terrains.size());
    for (size_t view = 0; view < views.size(); ++view) {
        for (size_t index = 0; index < terrains.size(); ++index) {
            const auto& input = terrains[index];
            if (input.layer >= 32 || (visibility.core.CullingMask() & (1u << input.layer)) == 0) {
                continue;
            }
            if (view == bakedViewIndex && IsDirectionalShadowBakeTerrain(input)) {
                continue;
            }
            auto& prepared = batch.sets[view * terrains.size() + index];
            ComputeCall compute;
            if (!PrepareTerrainGpu(visibility, input, views[view].frustum, prepared.dispatch, false, &compute)) {
                continue;
            }
            prepared.shader = shader;
            prepared.commandIndex = commands.size();
            commands.push_back(std::move(compute));
        }
    }
    return batch;
}

} // namespace fbzz::renderer
