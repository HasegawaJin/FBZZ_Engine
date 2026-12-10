/// @file    RenderFiberResources.cpp
/// @brief   繊維の GPU ジオメトリ・流れのバッファとキャッシュの寿命。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderFiberExtraction.hpp"
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include "FlowFieldGpu.hpp"
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <bit>
#include <utility>

namespace fbzz::scene::fiber_extraction_detail {

namespace {

/// @note 同じ面の形状設定違いも一緒に返す。先頭 4 語の範囲検索で、全パッチの根元を毎回走査しない。
void ReleaseFiberTerrainMesh(FiberResources& cache, renderer::ResourceManager& resources, const renderer::Mesh& mesh)
{
    const std::array<uint32_t, 8> first{mesh.vertexBuffer.id, mesh.vertexBuffer.gen,
        mesh.indexBuffer.id, mesh.indexBuffer.gen, 0, 0, 0, 0};
    for (auto it = cache.m_fins.lower_bound(first); it != cache.m_fins.end();) {
        if (!std::equal(first.begin(), first.begin() + 4, it->first.begin())) {
            break;
        }
        resources.Release(it->second.m_vertices);
        resources.Release(it->second.m_indices);
        resources.Release(it->second.m_blades);
        it = cache.m_fins.erase(it);
    }
    resources.Release(mesh.vertexBuffer);
    resources.Release(mesh.indexBuffer);
}

}

namespace {

/// @brief 繊維の GPU キャッシュを ResourceManager ごとに 1 つ持つ持ち主。
/// @note Reset ではフックで返してから作り直されるため、世代や Manager の ID を比べて作り直す必要がない。
/// @note 個々の GPU 実体は ResourceManager が単独所有し、Reset と破棄で一括して返る。ここでは参照を手放し、借用プールを返す。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
class FiberResourceOwner final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager&) override
    {
        cache = FiberResources{};
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        cache.m_flowBuffers.ReleaseAll(resources);
        cache = FiberResources{};
    }

    FiberResources cache; ///< 繊維の GPU キャッシュ。
};

}

namespace {

/// @brief 最後に使われてから 120 フレームを超えた要素を、release で GPU 資源を返してから map から消す。
template<class Map, class FrameOf, class Release>
void EraseStaleFiberEntries(Map& map, uint64_t frameCount, FrameOf frameOf, Release release)
{
    for (auto it = map.begin(); it != map.end();) {
        const uint64_t lastUsed = frameOf(it->second);
        if (frameCount > lastUsed && frameCount - lastUsed > 120) {
            release(it->second);
            it = map.erase(it);
        } else {
            ++it;
        }
    }
}

/// @brief 地形パッチのキャッシュを掃除し、使われなくなった地形ごと消す。
void SweepFiberTerrains(FiberResources& cache, renderer::ResourceManager& resources, uint64_t frame)
{
    for (auto it=cache.m_terrains.begin();it!=cache.m_terrains.end();) {
        SweepFiberTerrain(it->second, frame, [&](const renderer::Mesh& mesh) { ReleaseFiberTerrainMesh(cache, resources, mesh); });
        if (FiberTerrainExpired(frame, it->second.m_seen)) {
            it=cache.m_terrains.erase(it);
        }
        else {
            ++it;
        }
    }
}

/// @brief フィン・ブレードのバッファを掃除する。期限切れ (地形は 2 フレーム、他は 120 フレーム) か、元バッファが失効したものを返却する。
void SweepFiberFins(FiberResources& cache, renderer::ResourceManager& resources, uint64_t frame)
{
    for (auto it = cache.m_fins.begin(); it != cache.m_fins.end();) {
        const auto& entry = it->second;
        const auto& key = it->first;
        const bool expired = frame > entry.m_seen && frame - entry.m_seen > (entry.m_terrain ? 2u : 120u);
        // 地形パッチが元バッファを所有し、ReleaseFiberTerrainMesh は返却前にフィンを登録解除する。ここで照会すると保留中の描画処理に同期してしまう。
        const bool staleSource = !expired && !entry.m_terrain
            && (!resources.Get(renderer::ResourceHandle<renderer::BufferTag>{key[0], key[1], resources.GetInstanceId()})
                || !resources.Get(renderer::ResourceHandle<renderer::BufferTag>{key[2], key[3], resources.GetInstanceId()}));
        if (expired || staleSource) {
            resources.Release(it->second.m_vertices);
            resources.Release(it->second.m_indices);
            resources.Release(it->second.m_blades);
            it = cache.m_fins.erase(it);
        } else {
            ++it;
        }
    }
}

}

FiberResources& GetFiberResources(renderer::ResourceManager& resources, uint64_t frameCount)
{
    // 持ち主は ResourceManager ごとに 1 つ。複数の Renderer を交互に抽出しても、既に返した別所有者の非所有ハンドルを失効させない。
    auto& cache = resources.Lifetime().AcquireOwnedSystem<FiberResourceOwner>().cache;
    // 世代切れの掃除は 1 フレーム 1 回。影のカスケード・面ごとに繰り返さない。
    const uint64_t frame = resources.Lifetime().FrameStamp();
    if (cache.m_sweptFrame == frame) {
        return cache;
    }
    cache.m_sweptFrame = frame;
    // 配置・材質・地形・流れ・接触・フィンの各キャッシュを順に掃除する。
    // 最後に使われてから 120 フレームを超えたものは、GPU 資源を返してから削除する。
    EraseStaleFiberEntries(cache.m_placements, frameCount, [](const auto& entry) { return entry.seen; },
        [&](auto& entry) { ReleaseFiberPlacement(entry, resources); });
    EraseStaleFiberEntries(cache.m_materials, frameCount, [](const auto& entry) { return entry.m_frame; },
        [&](auto& entry) {
            auto& buffer = entry.m_appearance.material.paramsBuffer;
            if (buffer.IsValid()) {
                resources.Release(buffer);
            }
            buffer = {};
        });
    SweepFiberTerrains(cache, resources, frame);
    EraseStaleFiberEntries(cache.m_flows, frameCount, [](const auto& entry) { return entry.m_frame; }, [](auto&) {});
    EraseStaleFiberEntries(cache.m_contactStates, frameCount, [](const auto& entry) { return entry.m_frame; }, [](auto&) {});
    SweepFiberFins(cache, resources, frame);
    return cache;
}

const FiberFinBuffers& GetFiberFinBuffers(FiberResources& cache, renderer::ResourceManager& resources,
                                          const renderer::Mesh& mesh, const FiberComponent& fiber, const FiberShapeRequest& request)
{
    const bool blades = request.blades;
    const float bladeDensity = request.bladeDensity;
    const std::array<uint32_t,8> key{mesh.vertexBuffer.id,mesh.vertexBuffer.gen,mesh.indexBuffer.id,mesh.indexBuffer.gen,
        blades ? 1u : 0u, blades ? std::bit_cast<uint32_t>(bladeDensity) : 0u,
        blades ? std::bit_cast<uint32_t>(fiber.m_bladeWidth) : 0u, blades ? static_cast<uint32_t>(fiber.m_seed) : 0u};
    const auto [it, inserted] = cache.m_fins.try_emplace(key);
    auto& meshBuffers = it->second;
    meshBuffers.m_seen=resources.Lifetime().FrameStamp();
    meshBuffers.m_terrain = request.terrain;
    if (!inserted) {
        return meshBuffers;
    }
    if (blades) {
        // 頂点は GPU で SV_VertexID から組み立てる。CPU で作って送るのは 1 葉 64 バイトの根元だけ。
        std::vector<renderer::FiberBladeRoot> roots;
        if (!renderer::BuildFiberBlades(mesh, bladeDensity, fiber.m_bladeWidth, static_cast<uint32_t>(fiber.m_seed), roots,
                request.densityFromAlpha)) {
            core::Logger::Warn("Fiber: blade roots rejected invalid input or budget above 32768; reduce density/patch size");
            return meshBuffers;
        }
        // 面積×密度が 1 未満なら葉は 0 本。黙って描かない。
        if (roots.empty()) {
            return meshBuffers;
        }
        meshBuffers.m_blades = resources.Buffers().CreateGpuLocalStructured(roots.data(), static_cast<uint32_t>(roots.size()),
            sizeof(renderer::FiberBladeRoot));
        meshBuffers.m_bladeCount = meshBuffers.m_blades.IsValid() ? static_cast<uint32_t>(roots.size()) : 0;
        return meshBuffers;
    }
    renderer::FiberFinMesh fins;
    if (!renderer::BuildFiberFins(mesh, fins)) {
        core::Logger::Warn("Fiber: geometry rejected invalid input, unsupported surface or blade budget above 32768; reduce density/patch size");
        return meshBuffers;
    }
    if (fins.m_indices.empty()) {
        core::Logger::Warn("Fiber: Fin requires CPU triangle data; this mesh has no usable triangles");
        return meshBuffers;
    }
    meshBuffers.m_vertices = resources.Buffers().CreateVertex(fins.m_vertices.data(),
        fins.m_vertices.size() * sizeof(renderer::FiberFinVertex), sizeof(renderer::FiberFinVertex));
    meshBuffers.m_indices = resources.Buffers().CreateIndex(fins.m_indices.data(), static_cast<uint32_t>(fins.m_indices.size()));
    meshBuffers.m_indexCount = static_cast<uint32_t>(fins.m_indices.size());
    return meshBuffers;
}

/// @brief シーンの FlowField を今フレームぶん詰め、前フレームと連結して VS 用 StructuredBuffer へ送る。
/// @note 連続しないフレーム (初回・描画の空白) は前フレーム = 今フレームとし、流れの変化を速度に出さない。
FiberFlowCache& UpdateFiberFlows(FiberResources& cache, Scene& scene, renderer::ResourceManager& resources, uint64_t frameCount)
{
    auto& flowCache = cache.m_flows[scene.GetRenderSceneGeneration()];
    if (flowCache.m_frame == frameCount) {
        return flowCache;
    }
    const bool hasPreviousFrame = flowCache.m_frame != (std::numeric_limits<uint64_t>::max)() && frameCount == flowCache.m_frame + 1;
    flowCache.m_frame = frameCount;
    std::swap(flowCache.m_previous, flowCache.m_current);
    std::swap(flowCache.m_previousPacked, flowCache.m_currentPacked);
    const auto& flowFrame = scene.FlowFrame();
    const auto fields = SelectFlowFields(flowFrame, false);
    flowCache.m_current.assign(fields.begin(), fields.end());
    flowCache.m_currentPacked.clear();
    for (const auto& field : flowCache.m_current) {
        flowCache.m_currentPacked.push_back(PackGpuFlowField(field, resources));
    }
    for (auto& field : flowCache.m_current) {
        field.vectorField = nullptr;
    }
    if (!hasPreviousFrame) {
        flowCache.m_previous = flowCache.m_current;
        flowCache.m_previousPacked = flowCache.m_currentPacked;
    }
    flowCache.m_upload = flowCache.m_currentPacked;
    flowCache.m_upload.insert(flowCache.m_upload.end(), flowCache.m_previousPacked.begin(), flowCache.m_previousPacked.end());
    // 0 本でも 1 要素は借りる。未束縛の SRV を VS が静的に参照しないようにする。
    flowCache.m_buffer = cache.m_flowBuffers.Acquire(resources, (std::max)(flowCache.m_upload.size(), size_t{ 1 }),
                                                static_cast<uint32_t>(sizeof(renderer::GpuFlowField)));
    if (flowCache.m_buffer.IsValid() && !flowCache.m_upload.empty()) {
        resources.Update(flowCache.m_buffer, flowCache.m_upload.data(), flowCache.m_upload.size() * sizeof(renderer::GpuFlowField));
    }
    return flowCache;
}

/// @return 球 (ワールド [m]) に届き、channels が重なる場の本数。0 本なら VS で場を評価しない。
/// @note radius < 0 は境界不明 (スキン) として全本数を返す。
uint32_t CountFiberFlows(const std::vector<ActiveFlowField>& fields, uint32_t channels,
                         const math::Vector3& center, float radius)
{
    if (channels == 0u) {
        return 0;
    }
    for (const auto& field : fields)
        if (FlowReceiver{true, channels}.Intersects(field, center, radius)) {
            return static_cast<uint32_t>(fields.size());
        }
    return 0;
}

}
