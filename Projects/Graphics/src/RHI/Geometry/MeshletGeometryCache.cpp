/// @file    MeshletGeometryCache.cpp
/// @brief   meshlet の構築結果 (ブロブ) のキャッシュと、その GPU バッファの寿命を管理する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include "MeshletInternal.hpp"
#include "StaticClusterLod.hpp"

#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {

namespace {

using meshlet_detail::BuildMeshlets;
using meshlet_detail::CheckedMultiply;
using meshlet_detail::MeshletSource;
using meshlet_detail::kMaximumBlobBytes;
using meshlet_detail::kMaximumMeshletCount;
using meshlet_detail::kMaximumMeshletPrimitives;

// 1 つのブロブの最大バイト数 (MeshletInternal.hpp) と、キャッシュ全体の最大バイト数・最大件数。メモリの使いすぎを防ぐ。
constexpr size_t kMaximumCacheBytes = 512u * 1024u * 1024u;
constexpr size_t kMaximumCacheEntries = 2048;
// 地形の頂点 1 つぶんのバイト数。地形はバッファの大きさから頂点数を逆算する。
constexpr uint32_t kTerrainVertexStride = 44;

// ブロブ用のバッファをまとめて解放する。キャッシュのロックを外した後で呼ぶ (解放がロックの中で他の処理を呼ばないように)。
void ReleaseBlobs(ResourceRegistry& resources,
                  const std::vector<ResourceHandle<BufferTag>>& handles)
{
    for (ResourceHandle<BufferTag> handle : handles) {
        if (handle.IsValid()) {
            resources.Release(handle);
        }
    }
}

// 頂点・インデックスバッファの中身が、構築を始めたときの版 (contentVersion) のままかを確かめる。構築中に書き換えられていたら false。
[[nodiscard]] bool SameInputVersions(const BufferResourceMetadata& vertexMetadata,
                                     const BufferResourceMetadata& indexMetadata,
                                     uint64_t vertexVersion, uint64_t indexVersion)
{
    return vertexMetadata.contentVersion == vertexVersion &&
           indexMetadata.contentVersion == indexVersion;
}

// すべての meshlet の記述子から、ジオメトリ全体の境界ボックスを求める。値が壊れている (NaN、最小が最大より大きい) と false。
[[nodiscard]] bool CalculateAggregateBounds(const std::vector<uint8_t>& blob,
                                            uint32_t meshletCount,
                                            std::array<float, 3>& outMin,
                                            std::array<float, 3>& outMax)
{
    // 先頭に meshlet の記述子 (descriptor) が meshletCount 個ならんでいる。その分のバイト数がブロブに収まっているかを確かめる。
    size_t descriptorBytes = 0;
    if (meshletCount == 0 ||
        !CheckedMultiply(meshletCount, sizeof(MeshletDescriptor), descriptorBytes) ||
        descriptorBytes > blob.size()) {
        return false;
    }

    std::array<float, 3> boundsMin{
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)() };
    std::array<float, 3> boundsMax{
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)() };
    for (uint32_t meshletIndex = 0; meshletIndex < meshletCount; ++meshletIndex) {
        MeshletDescriptor descriptor{};
        const size_t descriptorOffset = static_cast<size_t>(meshletIndex) * sizeof(descriptor);
        std::memcpy(&descriptor, blob.data() + descriptorOffset, sizeof(descriptor));
        for (size_t axis = 0; axis < boundsMin.size(); ++axis) {
            if (!std::isfinite(descriptor.boundsMin[axis]) ||
                !std::isfinite(descriptor.boundsMax[axis]) ||
                descriptor.boundsMin[axis] > descriptor.boundsMax[axis]) {
                return false;
            }
            boundsMin[axis] = (std::min)(boundsMin[axis], descriptor.boundsMin[axis]);
            boundsMax[axis] = (std::max)(boundsMax[axis], descriptor.boundsMax[axis]);
        }
    }
    outMin = boundsMin;
    outMax = boundsMax;
    return true;
}

} // namespace

// キャッシュのキー (どのバッファの、どの形のデータか) のハッシュ値を作る。boost の hash_combine と同じ混ぜ方 (黄金比由来の定数を足してずらす)。
size_t MeshletGeometryCache::InputKeyHash::operator()(const InputKey& key) const
{
    size_t hash = static_cast<size_t>(key.vertexBuffer.id);
    const auto combine = [&hash](uint64_t value) {
        hash ^= std::hash<uint64_t>{}(value) + static_cast<size_t>(0x9e3779b97f4a7c15ull) +
                (hash << 6) + (hash >> 2);
    };
    combine(key.vertexBuffer.gen);
    combine(key.indexBuffer.id);
    combine(key.indexBuffer.gen);
    combine(key.vertexCount);
    combine(key.vertexStride);
    combine(key.indexCount);
    combine(key.terrainCones);
    combine(key.clustered);
    combine(key.paged);
    return hash;
}

// 通常のメッシュ用に、meshlet のブロブを用意する (すでにキャッシュにあればそれを返す)。描画の準備段階で呼ぶ。
bool MeshletGeometryCache::Prepare(ResourceManager& resources,
                                   const MeshletPrepareRequest& request, MeshletGeometry& outGeometry)
{
    // 通常のメッシュは法線コーンを持たない形式で作る。呼び出し側が terrainCones を立てていても、通常の形式として扱う。
    MeshletPrepareRequest normalRequest = request;
    normalRequest.terrainCones = false;
    return PrepareImpl(resources, normalRequest, outGeometry);
}

// 地形用に meshlet を用意する。頂点数はバッファの大きさと固定のストライドから逆算し、法線の円錐も作る。
bool MeshletGeometryCache::PrepareTerrain(ResourceManager& resources,
    ResourceHandle<BufferTag> vertexBuffer, ResourceHandle<BufferTag> indexBuffer,
    uint32_t indexCount, MeshletGeometry& outGeometry)
{
    const MeshletPrepareRequest request{vertexBuffer, indexBuffer, 0, kTerrainVertexStride,
        indexCount, true, nullptr, false};
    return PrepareImpl(resources, request, outGeometry);
}

namespace {
/// @brief PrepareImpl が確かめた入力の情報。2 つのバッファのメタデータと、検査済みの頂点数・必要バイト数。
struct PreparedInput {
    BufferResourceMetadata vertexMetadata{};  ///< 頂点バッファのメタデータ。
    BufferResourceMetadata indexMetadata{};  ///< インデックスバッファのメタデータ。
    uint32_t vertexCount = 0;  ///< 頂点数。地形ではバッファの大きさから逆算した値。
    size_t requiredVertexBytes = 0;  ///< 頂点 vertexCount 個ぶんのバイト数。
    size_t requiredIndexBytes = 0;  ///< インデックス indexCount 個ぶんのバイト数。
};

/// @brief meshlet を構築する結果。クラスターの結果を使う経路では bytes は空のまま、meshletCount だけ入る。
struct GeneratedMeshlets {
    std::vector<uint8_t> bytes;  ///< CPU で構築したブロブ。
    uint32_t meshletCount = 0;  ///< meshlet の数。
    bool valid = true;  ///< 構築に成功したか。false なら入力が不正で、失敗をキャッシュへ覚えておく。
};

/// @brief 要求の形 (ハンドル・ストライド・インデックス数・クラスターとの組み合わせ) が妥当か。バッファの中身はまだ見ない。
[[nodiscard]] bool IsValidRequestShape(const MeshletPrepareRequest& request)
{
    if (!request.vertexBuffer.IsValid() || !request.indexBuffer.IsValid() || (!request.terrainCones && request.vertexCount == 0) ||
        request.vertexStride < 12 || (request.vertexStride & 3u) != 0 ||
        request.indexCount == 0 || request.indexCount % 3 != 0 ||
        static_cast<uint64_t>(request.indexCount / 3u) >
            static_cast<uint64_t>(kMaximumMeshletCount) * kMaximumMeshletPrimitives) {
        return false;
    }
    return !request.paged || (request.clusters && !request.clusters->streamMetadata.empty());
}

/// @brief 2 つのバッファのメタデータを読み、CPU が読める安定した頂点・インデックス列だけを構築元に使えるか確かめる。
[[nodiscard]] bool LoadReadableMetadata(ResourceManager& resources, const MeshletPrepareRequest& request, PreparedInput& input)
{
    if (!resources.Buffers().GetMetadata(request.vertexBuffer, input.vertexMetadata)
        || !resources.Buffers().GetMetadata(request.indexBuffer, input.indexMetadata)) {
        return false;
    }
    const auto& vertexMetadata = input.vertexMetadata;
    const auto& indexMetadata = input.indexMetadata;
    const bool readableVertexData = vertexMetadata.cpuReadable && !vertexMetadata.gpuWritable
        && !vertexMetadata.indexBuffer;
    if (!readableVertexData) {
        return false;
    }
    const bool readableIndexData = indexMetadata.cpuReadable && !indexMetadata.gpuWritable && indexMetadata.indexBuffer;
    if (!readableIndexData) {
        return false;
    }
    return vertexMetadata.stride == request.vertexStride && vertexMetadata.contentVersion != 0 && indexMetadata.contentVersion != 0;
}

/// @brief 頂点数 (地形は逆算) と必要バイト数を求め、バッファの大きさと上限に収まるか確かめる。
[[nodiscard]] bool ResolveInputSizes(const MeshletPrepareRequest& request, PreparedInput& input)
{
    input.vertexCount = request.vertexCount;
    if (request.terrainCones) {
        const size_t count = input.vertexMetadata.sizeBytes / request.vertexStride;
        if (input.vertexMetadata.sizeBytes % request.vertexStride != 0 || count == 0 || count > UINT32_MAX) {
            return false;
        }
        input.vertexCount = static_cast<uint32_t>(count);
    }
    // 取り込み時に作った階層 (クラスター) は、元の頂点・インデックスバッファの中身を指している。更新されたバッファでは番号が合わなくなるので、その場合は使わず従来の経路で作る。
    if (request.clusters && (input.vertexMetadata.contentVersion != 1 || input.indexMetadata.contentVersion != 1)) {
        return false;
    }
    return CheckedMultiply(input.vertexCount, request.vertexStride, input.requiredVertexBytes) &&
        CheckedMultiply(request.indexCount, sizeof(uint32_t), input.requiredIndexBytes) &&
        input.requiredVertexBytes <= input.vertexMetadata.sizeBytes &&
        input.requiredIndexBytes <= input.indexMetadata.sizeBytes &&
        input.requiredVertexBytes <= kMaximumBlobBytes &&
        input.requiredVertexBytes <= (std::numeric_limits<uint32_t>::max)() &&
        (input.vertexMetadata.sizeBytes & 3u) == 0;
}

/// @brief meshlet の中身を作る。クラスターの結果があればそれを使い、無ければバッファの中身を CPU に読み戻して構築する。
/// @note 読み戻しに失敗したら false。構築した結果が不正な入力だった場合は true を返し、generated.valid を false にする。
[[nodiscard]] bool GenerateMeshlets(ResourceManager& resources, const MeshletPrepareRequest& request,
                                    const PreparedInput& input, GeneratedMeshlets& generated)
{
    if (request.clusters) {
        generated.meshletCount = request.clusters->meshletCount;
        return true;
    }
    IBuffer* sourceVertexBuffer = resources.Get(request.vertexBuffer);
    IBuffer* sourceIndexBuffer = resources.Get(request.indexBuffer);
    std::vector<uint8_t> vertexBytes(input.requiredVertexBytes);
    std::vector<uint8_t> indexBytes(input.requiredIndexBytes);
    if (!sourceIndexBuffer || !sourceVertexBuffer->CopyData(0, input.requiredVertexBytes, vertexBytes.data())
        || !sourceIndexBuffer->CopyData(0, input.requiredIndexBytes, indexBytes.data())) {
        return false;
    }
    const MeshletSource source{vertexBytes.data(), vertexBytes.size(), input.vertexCount, request.vertexStride,
        indexBytes.data(), indexBytes.size(), request.indexCount, request.terrainCones, {}};
    generated.valid = BuildMeshlets(source, generated.bytes, generated.meshletCount);
    return true;
}

/// @brief 登録する blob の中身。クラスターの結果があればページ分割の有無に応じた側を、無ければ CPU で構築したものを使う。
[[nodiscard]] const std::vector<uint8_t>& SelectBlobBytes(const MeshletPrepareRequest& request, const GeneratedMeshlets& generated)
{
    if (!request.clusters) {
        return generated.bytes;
    }
    return request.paged ? request.clusters->streamMetadata : request.clusters->bytes;
}

/// @brief blob 内のクラスター節点テーブルの開始位置 [byte]。クラスターを使わないなら 0。
[[nodiscard]] uint32_t ClusterNodeOffsetBytes(const MeshletPrepareRequest& request)
{
    if (!request.clusters) {
        return 0;
    }
    return request.paged ? request.clusters->streamNodeOffsetBytes : request.clusters->nodeOffsetBytes;
}

/// @brief 元の頂点・インデックスバッファの版が、構築を始めたときのままかを、メタデータを取り直して確かめる。
[[nodiscard]] bool InputsUnchanged(ResourceManager& resources, const MeshletPrepareRequest& request, const PreparedInput& input)
{
    BufferResourceMetadata vertexMetadata{};
    BufferResourceMetadata indexMetadata{};
    return resources.Buffers().GetMetadata(request.vertexBuffer, vertexMetadata) &&
           resources.Buffers().GetMetadata(request.indexBuffer, indexMetadata) &&
           SameInputVersions(vertexMetadata, indexMetadata,
                             input.vertexMetadata.contentVersion, input.indexMetadata.contentVersion);
}

/// @brief ブロブを GPU のバッファとして作る (シェーダーが meshlet の情報を読む)。作れなかった・SRV が無いなら、解放して無効なハンドルを返す。
[[nodiscard]] ResourceHandle<BufferTag> UploadBlob(ResourceManager& resources, const std::vector<uint8_t>& blobBytes)
{
    ResourceHandle<BufferTag> blob = resources.Buffers().CreateVertex(
        blobBytes.data(), blobBytes.size(), sizeof(uint32_t));
    if (!blob.IsValid()) {
        FBZZ_LOG_WARN("MeshletGeometryCache: backend failed to create the packed blob buffer");
        return {};
    }
    IBuffer* uploadedBlob = resources.Get(blob);
    if (!uploadedBlob || uploadedBlob->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        resources.Release(blob);
        return {};
    }
    // ブロブを読むのはシェーダーだけ。
    uploadedBlob->ReleaseCpuCopy();
    return blob;
}
} // namespace

/// @brief 同じキーで版も一致するエントリの使用時刻を更新して返す。版が違う古いエントリは取り除いて evicted へ積み、nullptr を返す。
/// @note 呼び出し側は m_mutex を持っていること。
MeshletGeometryCache::Entry* MeshletGeometryCache::TouchMatchingEntry(const InputKey& key,
    const InputVersions& versions, std::vector<ResourceHandle<BufferTag>>& evicted)
{
    auto found = m_entries.find(key);
    if (found == m_entries.end()) {
        return nullptr;
    }
    if (found->second.vertexVersion == versions.vertex && found->second.indexVersion == versions.index) {
        found->second.lastUseStamp = ++m_useStamp;
        return &found->second;
    }
    DropEntry(found, evicted);
    return nullptr;
}

/// @brief エントリを取り除き、保持していたバイト数を差し引く。blob は呼び出し側がロックの外で解放できるよう evicted へ積む。
void MeshletGeometryCache::DropEntry(EntryIterator entry, std::vector<ResourceHandle<BufferTag>>& evicted)
{
    m_cachedBytes -= entry->second.blobBytes;
    if (entry->second.geometry.blob.IsValid()) {
        evicted.push_back(entry->second.geometry.blob);
    }
    m_entries.erase(entry);
}

/// @brief 使用時刻 (lastUseStamp) が一番古いエントリを 1 つ追い出す (LRU 方式)。空なら false。
bool MeshletGeometryCache::EvictOldest(std::vector<ResourceHandle<BufferTag>>& evicted)
{
    auto oldest = std::min_element(m_entries.begin(), m_entries.end(),
        [](const auto& left, const auto& right) {
            return left.second.lastUseStamp < right.second.lastUseStamp;
        });
    if (oldest == m_entries.end()) {
        return false;
    }
    DropEntry(oldest, evicted);
    return true;
}

/// @brief キャッシュを探す。同じキーで、しかも頂点・インデックスの版も同じなら、前回の結果をそのまま返す。
/// @note 戻り値は、見つからなければ nullopt。見つかれば PrepareImpl の結果 (失敗を覚えているエントリなら false)。
std::optional<bool> MeshletGeometryCache::LookupCached(ResourceManager& resources, const InputKey& key,
    const InputVersions& versions, MeshletGeometry& outGeometry)
{
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
    std::optional<bool> result;
    {
        std::lock_guard lock(m_mutex);
        if (m_releasing) {
            return false;
        }
        if (m_ownerInstanceId == 0) {
            m_ownerInstanceId = resources.GetInstanceId();
        } else if (m_ownerInstanceId != resources.GetInstanceId()) {
            // Reset では ResourceManager が Release してからこのキャッシュを作り直すので、世代は比べない。
            FBZZ_LOG_ERROR("MeshletGeometryCache: called with a different ResourceManager lifetime");
            return false;
        }
        // 版が違う古いエントリは捨てる (ブロブの解放はロックの外で行う)。
        if (const Entry* matched = TouchMatchingEntry(key, versions, releaseHandles)) {
            result = !matched->rejected;
            if (!matched->rejected) {
                outGeometry = matched->geometry;
            }
        }
    }
    ReleaseBlobs(resources, releaseHandles);
    return result;
}

/// @brief 構築に失敗した事実もキャッシュに残す (rejected)。同じ入力で何度も重い構築をやり直さないため。
/// @note ただし別のスレッドが先に成功結果を登録していたら、それを使う (Reused)。
MeshletGeometryCache::StoreOutcome MeshletGeometryCache::RememberRejected(ResourceManager& resources,
    const InputKey& key, const InputVersions& versions, MeshletGeometry& outGeometry)
{
    std::vector<ResourceHandle<BufferTag>> evictedHandles;
    StoreOutcome outcome = StoreOutcome::Skipped;
    {
        std::lock_guard lock(m_mutex);
        if (!m_releasing && m_ownerInstanceId == resources.GetInstanceId()) {
            if (const Entry* matched = TouchMatchingEntry(key, versions, evictedHandles)) {
                if (!matched->rejected) {
                    outGeometry = matched->geometry;
                    outcome = StoreOutcome::Reused;
                }
            } else {
                while (m_entries.size() >= kMaximumCacheEntries && EvictOldest(evictedHandles)) {
                }
                if (m_entries.size() < kMaximumCacheEntries) {
                    Entry entry{};
                    entry.vertexVersion = versions.vertex;
                    entry.indexVersion = versions.index;
                    entry.lastUseStamp = ++m_useStamp;
                    entry.rejected = true;
                    m_entries.emplace(key, entry);
                    outcome = StoreOutcome::Stored;
                }
            }
        }
    }
    ReleaseBlobs(resources, evictedHandles);
    if (outcome == StoreOutcome::Stored) {
        FBZZ_LOG_WARN("MeshletGeometryCache: geometry failed meshlet validation or blob capacity");
    }
    return outcome;
}

/// @brief 結果をキャッシュへ登録する。入れる余地がなければ、使用時刻が一番古いエントリから順に追い出す (LRU 方式)。
/// @note すでに同じ版の結果が登録されていれば、それを outGeometry へ返す (Reused)。登録できなければ Skipped。
MeshletGeometryCache::StoreOutcome MeshletGeometryCache::StoreGeometry(ResourceManager& resources,
    const InputKey& key, const InputVersions& versions, const MeshletGeometry& geometry, size_t blobBytes,
    MeshletGeometry& outGeometry)
{
    std::vector<ResourceHandle<BufferTag>> evictedHandles;
    StoreOutcome outcome = StoreOutcome::Skipped;
    {
        std::lock_guard lock(m_mutex);
        if (!m_releasing && m_ownerInstanceId == resources.GetInstanceId()) {
            if (const Entry* matched = TouchMatchingEntry(key, versions, evictedHandles)) {
                outGeometry = matched->geometry;
                outcome = StoreOutcome::Reused;
            } else {
                while (!m_entries.empty() &&
                       (m_entries.size() >= kMaximumCacheEntries || blobBytes > kMaximumCacheBytes - m_cachedBytes)) {
                    EvictOldest(evictedHandles);
                }
                if (m_entries.size() < kMaximumCacheEntries && blobBytes <= kMaximumCacheBytes - m_cachedBytes) {
                    Entry entry{};
                    entry.vertexVersion = versions.vertex;
                    entry.indexVersion = versions.index;
                    entry.lastUseStamp = ++m_useStamp;
                    entry.blobBytes = blobBytes;
                    entry.geometry = geometry;
                    m_entries.emplace(key, entry);
                    m_cachedBytes += blobBytes;
                    outGeometry = geometry;
                    outcome = StoreOutcome::Stored;
                }
            }
        }
    }
    ReleaseBlobs(resources, evictedHandles);
    return outcome;
}

// meshlet の準備の本体。流れは、(1) 引数とバッファの性質を検査、(2) キャッシュを探す (内容の版が同じなら再利用)、
// (3) CPU で meshlet を構築 (またはクラスターの結果を使う)、(4) 構築中にバッファが書き換わっていないか確認、(5) GPU 用のブロブバッファを作ってキャッシュへ登録、の順。
// 構築のような重い処理は、キャッシュのロックの外で行う (他のスレッドを待たせないため)。ロックを取り直したときは、状態が変わっていないかをもう一度確かめる。
bool MeshletGeometryCache::PrepareImpl(ResourceManager& resources, const MeshletPrepareRequest& request,
    MeshletGeometry& outGeometry)
{
    PreparedInput input;
    if (!IsValidRequestShape(request) || !LoadReadableMetadata(resources, request, input)
        || !ResolveInputSizes(request, input)) {
        return false;
    }
    // キャッシュの検索キー。バッファ・サイズ・種類 (地形・クラスター・ページ) の組み合わせ。
    const InputKey key{ request.vertexBuffer, request.indexBuffer, input.vertexCount, request.vertexStride,
        request.indexCount, request.terrainCones, request.clusters != nullptr, request.paged };
    const InputVersions versions{ input.vertexMetadata.contentVersion, input.indexMetadata.contentVersion };
    if (const std::optional<bool> cached = LookupCached(resources, key, versions, outGeometry)) {
        return *cached;
    }

    // 構築に進む。GPU から読める (bindless の SRV 番号を持つ) 頂点バッファでなければ使えない。
    IBuffer* sourceVertexBuffer = resources.Get(request.vertexBuffer);
    if (!sourceVertexBuffer || sourceVertexBuffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }
    GeneratedMeshlets generated;
    if (!GenerateMeshlets(resources, request, input, generated)) {
        return false;
    }
    // 構築に時間がかかっている間に、元のバッファが書き換えられていないかを再確認する。
    if (!InputsUnchanged(resources, request, input)) {
        return false;
    }
    if (!generated.valid) {
        return RememberRejected(resources, key, versions, outGeometry) == StoreOutcome::Reused;
    }

    // 全体の境界ボックスを求め、記述子の値が壊れていないかも兼ねて検査する。
    const std::vector<uint8_t>& blobBytes = SelectBlobBytes(request, generated);
    std::array<float, 3> aggregateBoundsMin{};
    std::array<float, 3> aggregateBoundsMax{};
    if (!CalculateAggregateBounds(blobBytes, generated.meshletCount, aggregateBoundsMin, aggregateBoundsMax)) {
        FBZZ_LOG_ERROR("MeshletGeometryCache: packed descriptors contain invalid aggregate bounds");
        return false;
    }
    if (blobBytes.size() > kMaximumCacheBytes) {
        return false;
    }
    const ResourceHandle<BufferTag> blob = UploadBlob(resources, blobBytes);
    if (!blob.IsValid()) {
        return false;
    }
    // 登録の直前にも版を確かめる。バッファ作成の間に書き換えられていたら、作ったブロブは捨てる。
    if (!InputsUnchanged(resources, request, input)) {
        resources.Release(blob);
        return false;
    }

    // 結果をまとめ、キャッシュへ登録する。
    MeshletGeometry geometry{ blob, generated.meshletCount, input.vertexCount, request.vertexStride, request.indexCount };
    geometry.boundsMin = aggregateBoundsMin;
    geometry.boundsMax = aggregateBoundsMax;
    geometry.clusterNodeOffsetBytes = ClusterNodeOffsetBytes(request);
    const StoreOutcome outcome = StoreGeometry(resources, key, versions, geometry, blobBytes.size(), outGeometry);
    if (outcome != StoreOutcome::Stored) {
        resources.Release(blob);
    }
    return outcome != StoreOutcome::Skipped;
}

// 指定したバッファを使っているエントリ (またはそのバッファ自身がブロブのエントリ) を、キャッシュから取り除く。バッファが解放・更新されるときに呼ばれる。
void MeshletGeometryCache::Invalidate(ResourceRegistry& resources,
                                      ResourceHandle<BufferTag> buffer)
{
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
    {
        std::lock_guard lock(m_mutex);
        if (m_ownerInstanceId != 0 && m_ownerInstanceId != resources.GetInstanceId()) {
            FBZZ_LOG_ERROR("MeshletGeometryCache: refused invalidation through a different ResourceManager");
            return;
        }
        for (auto entry = m_entries.begin(); entry != m_entries.end();) {
            const bool usesBuffer = entry->first.vertexBuffer == buffer ||
                                    entry->first.indexBuffer == buffer;
            const bool isBlob = entry->second.geometry.blob == buffer;
            if (!usesBuffer && !isBlob) {
                ++entry;
                continue;
            }
            m_cachedBytes -= entry->second.blobBytes;
            const ResourceHandle<BufferTag> blob = entry->second.geometry.blob;
            if (blob.IsValid() && blob != buffer) {
                releaseHandles.push_back(blob);
            }
            entry = m_entries.erase(entry);
        }
    }
    ReleaseBlobs(resources, releaseHandles);
}

// キャッシュの全エントリを解放して空にする。ResourceManager の終了・作り直しのときに呼ぶ。
// 解放中に別のスレッドが登録しないよう、m_releasing の旗を立てておく。
void MeshletGeometryCache::Release(ResourceRegistry& resources)
{
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
    {
        std::lock_guard lock(m_mutex);
        if (m_ownerInstanceId != 0 && m_ownerInstanceId != resources.GetInstanceId()) {
            FBZZ_LOG_ERROR("MeshletGeometryCache: refused release through a different ResourceManager");
            return;
        }
        m_releasing = true;
        releaseHandles.reserve(m_entries.size());
        for (const auto& [key, entry] : m_entries) {
            static_cast<void>(key);
            if (entry.geometry.blob.IsValid()) {
                releaseHandles.push_back(entry.geometry.blob);
            }
        }
        m_entries.clear();
        m_cachedBytes = 0;
        m_ownerInstanceId = 0;
        m_useStamp = 0;
    }
    ReleaseBlobs(resources, releaseHandles);
    {
        std::lock_guard lock(m_mutex);
        m_releasing = false;
    }
}

} // namespace fbzz::renderer
