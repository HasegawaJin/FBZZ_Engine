/// @file    SkinningComputeCache.cpp
/// @brief   入力頂点とボーンパレットの GPU 資源を管理し、フレーム全体の実績を集計する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "SkinningComputeCache.hpp"
#include "BoneBakeSkinning.hpp"
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include "../../../Scene/Systems/Animation/AnimationWorkTrace.hpp"

#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Buffers/BufferReadScope.hpp>
#include <Graphics/RHI/Geometry/SkinningPolicy.hpp>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::scene {

namespace skinning_cache_detail {

namespace {

struct SourceVertexCacheKey {
    const renderer::SkinnedVertex* cpuData = nullptr;
    uint32_t vertexCount = 0;
    renderer::ResourceHandle<renderer::BufferTag> vertexBuffer;
    uint64_t contentVersion = 0;

    bool operator==(const SourceVertexCacheKey&) const = default;
};

struct SourceVertexCacheKeyHash {
    size_t operator()(const SourceVertexCacheKey& key) const noexcept
    {
        size_t result = std::hash<const renderer::SkinnedVertex*>{}(key.cpuData);
        result ^= static_cast<size_t>(key.vertexCount) + 0x9e3779b9u +
                  (result << 6u) + (result >> 2u);
        result ^= static_cast<size_t>(key.vertexBuffer.id) + 0x9e3779b9u +
                  (result << 6u) + (result >> 2u);
        result ^= static_cast<size_t>(key.vertexBuffer.gen) + 0x9e3779b9u +
                  (result << 6u) + (result >> 2u);
        result ^= std::hash<uint64_t>{}(key.contentVersion) + 0x9e3779b9u + (result << 6u) + (result >> 2u);
        return result;
    }
};

/// @note 入力頂点はポーズに依存せず共有できる。アドレス再利用は元の GPU ハンドルの世代と内容版で区別する。
struct SourceVertexCacheEntry {
    renderer::ResourceHandle<renderer::StructuredBufferTag> handle;
    uint32_t maxBoneIndex = 0;
};

struct FrameSkinningStats {
    uint32_t dispatches = 0; ///< このフレームで記録したスキニング Dispatch 数
    uint32_t uploads = 0; ///< このフレームのパレット転送回数
    uint64_t vertices = 0; ///< このフレームのスキニング頂点数
    uint64_t bytes = 0; ///< このフレームのパレット転送バイト数
};

/// @brief コンピュートスキニングの GPU 入力キャッシュを ResourceManager ごとに 1 つ持つ持ち主。
/// @note ResourceLifetime::AcquireOwnedSystem で得る。Reset ではフックで返してから作り直されるため、
/// @note 世代や Manager の ID を比べて作り直す必要がない。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
class SkinningComputeSystem final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager&) override
    {
        // 入力頂点とパレットは使用時に作る。ここでは世代の最初の状態へ戻すだけにする。
        ResetState();
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        for (const auto& [key, entry] : m_srcVertexCache) {
            if (entry.handle.IsValid()) {
                resources.Release(entry.handle);
            }
        }
        renderer::ReleaseSkinningRequestCaches(resources);
        m_bonePalettePool.ReleaseAll(resources);
        ResetState();
    }

    std::unordered_map<SourceVertexCacheKey, SourceVertexCacheEntry, SourceVertexCacheKeyHash> m_srcVertexCache; ///< 入力頂点の GPU 資源。同一フレームの全ビューで共有する。
    renderer::DynamicStructuredBufferPool m_bonePalettePool; ///< パレットの貸出元。DX12 の Upload 領域の使い回しで GPU が別ポーズを読むのを避ける。
    std::unordered_map<EntityID, renderer::ResourceHandle<renderer::StructuredBufferTag>, EntityIDHash> m_framePalettes; ///< 同じ Animator で共有するパレット。世代付き EntityID で引く。
    std::unordered_set<SourceVertexCacheKey, SourceVertexCacheKeyHash> m_usedSourceKeys; ///< フレーム内の全ビューで累積する使用集合。Scene View 専用の入力も保持する。
    uint64_t m_cacheUsageFrame = (std::numeric_limits<uint64_t>::max)(); ///< 使用集合を数え始めたフレーム
    FrameSkinningStats m_frameStats; ///< 同一フレーム内の全ビューで累積する実績

private:
    void ResetState()
    {
        m_srcVertexCache.clear();
        m_framePalettes.clear();
        m_usedSourceKeys.clear();
        m_cacheUsageFrame = (std::numeric_limits<uint64_t>::max)();
        m_frameStats = {};
    }
};

SkinningComputeSystem& System(renderer::ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<SkinningComputeSystem>();
}

}

void BeginSkinningCacheFrame(renderer::ResourceManager& resources, uint64_t frameStamp, AnimationSkinningCpuRow* trace)
{
    SkinningComputeSystem& system = System(resources);
    if (system.m_cacheUsageFrame == frameStamp) {
        return;
    }

    if (system.m_cacheUsageFrame != (std::numeric_limits<uint64_t>::max)()) {
        for (auto it = system.m_srcVertexCache.begin(); it != system.m_srcVertexCache.end();) {
            if (system.m_usedSourceKeys.contains(it->first)) {
                ++it;
                continue;
            }
            if (it->second.handle.IsValid()) {
                if(trace) {
                    ++trace->sourceReleaseCalls;
                }
                resources.Release(it->second.handle);
            }
            it = system.m_srcVertexCache.erase(it);
        }
    }

    system.m_usedSourceKeys.clear();
    system.m_framePalettes.clear();
    system.m_frameStats = {};
    system.m_cacheUsageFrame = frameStamp;
}

/// @note EnsureSourceVertexBuffer — スキニング入力の StructuredBuffer を Mesh 単位で用意する。
renderer::ResourceHandle<renderer::StructuredBufferTag> EnsureSourceVertexBuffer(
    renderer::ResourceManager& resources, const renderer::Mesh& mesh,
    renderer::ResourceHandle<renderer::BufferTag> source, size_t boneCount, const SourceVertexObserver& observer)
{
    AnimationSkinningCpuRow* trace = observer.trace;
    auto* bufferReads = observer.bufferReads;
    uint64_t* capturedVersion = observer.capturedVersion;
    // cpuSkinnedVertices はインポート時に保持される。空なら GPU スキニングは行えない。
    const auto* sourceBuffer = bufferReads ? bufferReads->Get(source) : resources.Get(source);
    if (mesh.cpuSkinnedVertices.empty() || mesh.cpuSkinnedVertices.size() > UINT32_MAX
        || !sourceBuffer || sourceBuffer->GetContentVersion() == 0
        || sourceBuffer->GetStride() != sizeof(renderer::SkinnedVertex)
        || sourceBuffer->GetSize() < mesh.cpuSkinnedVertices.size() * sizeof(renderer::SkinnedVertex)) {
        return {};
    }

    const SourceVertexCacheKey key{
        mesh.cpuSkinnedVertices.data(),
        static_cast<uint32_t>(mesh.cpuSkinnedVertices.size()),
        source, sourceBuffer->GetContentVersion()};
    if (capturedVersion) {
        *capturedVersion = key.contentVersion;
    }
    SkinningComputeSystem& system = System(resources);
    system.m_usedSourceKeys.insert(key);
    const auto it = system.m_srcVertexCache.find(key);
    if (it != system.m_srcVertexCache.end()) {
        if (resources.Get(it->second.handle)) {
            if(trace) {
                ++trace->sourceCacheHits;
            }
            return it->second.maxBoneIndex < boneCount ? it->second.handle : renderer::ResourceHandle<renderer::StructuredBufferTag>{};
        }
        system.m_srcVertexCache.erase(it);
    }

    if(trace) {
        ++trace->sourceCacheMisses;
    }
    // 元 mesh と同じ handle でも内容更新を持つため、authoritative な版付き入力を読む。
    std::vector<renderer::SkinnedVertex> currentVertices(mesh.cpuSkinnedVertices.size());
    if (!sourceBuffer->CopyData(0, currentVertices.size() * sizeof(renderer::SkinnedVertex), currentVertices.data())) {
        return {};
    }
    if(trace) {
        trace->sourceCopyBytes+=currentVertices.size()*sizeof(renderer::SkinnedVertex);
    }
    uint32_t maxBoneIndex = 0;
    for (const auto& vertex : currentVertices)
        for (uint32_t index : vertex.boneIndices) {
            maxBoneIndex = (std::max)(maxBoneIndex, index);
        }
    // ウェイトがゼロの頂点も含め、パレットの参照が次のキャラクターの領域へはみ出さないようにする。
    if (maxBoneIndex >= boneCount) {
        return {};
    }
    if(trace) {
        ++trace->sourceCreateAttempts;
    }
    const auto handle = resources.Buffers().CreateGpuLocalStructured(
        currentVertices.data(),
        static_cast<uint32_t>(mesh.cpuSkinnedVertices.size()),
        static_cast<uint32_t>(sizeof(renderer::SkinnedVertex)));

    if(trace && handle.IsValid()) {
        ++trace->sourceCreateSuccesses;
    }
    system.m_srcVertexCache[key] = {handle, maxBoneIndex};
    return handle;
}

/// @note 頂点ごとの動的インデックス参照が定数キャッシュの高速経路を外れやすいため、StructuredBuffer を使う。
renderer::ResourceHandle<renderer::StructuredBufferTag> AcquireBonePalette(
    renderer::ResourceManager& resources,
    EntityID animatorEntity,
    const std::vector<math::Matrix4>& matrices, AnimationSkinningCpuRow* trace)
{
    if (matrices.empty()) {
        return {};
    }
    SkinningComputeSystem& system = System(resources);
    if (const auto it = system.m_framePalettes.find(animatorEntity); it != system.m_framePalettes.end()) {
        return it->second;
    }

    const size_t count  = matrices.size();
    const auto   handle = system.m_bonePalettePool.Acquire(
        resources, count, static_cast<uint32_t>(sizeof(math::Matrix4)));
    if (handle.IsValid()) {
        resources.Update(handle, matrices.data(), count * sizeof(math::Matrix4));
        if (trace) {
            ++trace->requests.bonePaletteUploadCalls;
            trace->requests.bonePaletteUploadBytes += count * sizeof(math::Matrix4);
        }
    }
    system.m_framePalettes[animatorEntity] = handle;
    return handle;
}

void ResetSkinningPalettes(renderer::ResourceManager& resources)
{
    System(resources).m_framePalettes.clear();
}

bool HasSkinningPalette(renderer::ResourceManager& resources, EntityID entity)
{
    return System(resources).m_framePalettes.contains(entity);
}

void RetainSkinningSource(renderer::ResourceManager& resources, const renderer::Mesh& mesh, renderer::ResourceHandle<renderer::BufferTag> source,
    uint64_t contentVersion)
{
    System(resources).m_usedSourceKeys.insert({mesh.cpuSkinnedVertices.data(), static_cast<uint32_t>(mesh.cpuSkinnedVertices.size()),
        source, contentVersion});
}

void RecordDeferredSkinningDispatches(renderer::ResourceManager& resources, uint32_t dispatches, uint64_t vertices)
{
    FrameSkinningStats& stats = System(resources).m_frameStats;
    stats.dispatches += dispatches;
    stats.vertices += vertices;
}

void AccumulateSkinningFrameStats(const RenderViewInputs& context, renderer::RenderPassOutputs& out)
{
    FrameSkinningStats& stats = System(context.resources).m_frameStats;
    stats.dispatches += out.stats.skinningDispatchCount;
    stats.vertices += out.stats.skinningVertexCount;
    stats.uploads += out.stats.skinningPaletteUploads;
    stats.bytes += out.stats.skinningPaletteUploadBytes;
    // ビューごとに、先行するビューで準備して再利用した分も含め、エンジンの同一フレーム内の実処理を報告する。
    out.stats.skinningDispatchCount = stats.dispatches;
    out.stats.skinningVertexCount = stats.vertices;
    out.stats.skinningPaletteUploads = stats.uploads;
    out.stats.skinningPaletteUploadBytes = stats.bytes;
}

}

/// @note 共有資源の作り直し時に退役させる。デバイスリセットは持ち主のフックが扱う。
void ReleaseSkinningComputeCaches(renderer::ResourceManager& resources)
{
    ReleaseBoneBakeSkinningCaches(resources);
    skinning_cache_detail::System(resources).ReleaseResources(resources);
}

}
