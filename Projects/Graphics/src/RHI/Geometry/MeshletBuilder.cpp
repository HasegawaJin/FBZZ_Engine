/// @file    MeshletBuilder.cpp
/// @brief   静的な形状を meshlet (小さな三角形の束) に分けてブロブを組み立て、クラスター LOD のストリーミング表を作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "MeshletInternal.hpp"

#include <Core/Logger/Logger.hpp>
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

namespace meshlet_detail {

namespace {

// 確定した meshlet の記述子と、頂点参照・三角形の表の中での位置 (要素単位)。
// 最後に表の大きさが決まってからバイト位置へ直すので、それまでは要素番号で持つ。
struct StagedDescriptor {
    MeshletDescriptor descriptor{};
    uint32_t vertexLookupElementOffset = 0;
    uint32_t primitiveElementOffset = 0;
};

// meshlet の境界ボックス (AABB) を、この頂点の位置を含むように広げる。
void IncludePosition(WorkingMeshlet& meshlet, const float position[3])
{
    for (size_t axis = 0; axis < 3; ++axis) {
        meshlet.boundsMin[axis] = (std::min)(meshlet.boundsMin[axis], position[axis]);
        meshlet.boundsMax[axis] = (std::max)(meshlet.boundsMax[axis], position[axis]);
    }
}

// 組み立て中の meshlet を空に戻す (境界ボックスも「何も含まない」状態へ)。
void ResetWorkingMeshlet(WorkingMeshlet& meshlet)
{
    meshlet.vertices.clear();
    meshlet.primitives.clear();
    meshlet.boundsMin = {
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)() };
    meshlet.boundsMax = {
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)() };
}

/// @brief ブロブの内訳 (記述子・頂点参照表・三角形表のバイト数と合計)。
struct BlobLayout {
    size_t descriptorBytes = 0;  ///< 記述子の表のバイト数。
    size_t lookupBytes = 0;  ///< 頂点参照表のバイト数。
    size_t primitiveBytes = 0;  ///< 三角形表のバイト数。
    size_t totalBytes = 0;  ///< 3 つの合計。
};

/// @brief 3 つの表の要素数からブロブの内訳を求める。掛け算・足し算が size_t であふれるなら false。
[[nodiscard]] bool MeasureBlob(size_t descriptorCount, size_t lookupCount, size_t primitiveCount, BlobLayout& layout)
{
    return CheckedMultiply(descriptorCount, sizeof(MeshletDescriptor), layout.descriptorBytes)
        && CheckedMultiply(lookupCount, sizeof(uint32_t), layout.lookupBytes)
        && CheckedMultiply(primitiveCount, sizeof(std::array<uint32_t, 3>), layout.primitiveBytes)
        && CheckedAdd(layout.descriptorBytes, layout.lookupBytes, layout.totalBytes)
        && CheckedAdd(layout.totalBytes, layout.primitiveBytes, layout.totalBytes);
}

/// @brief 入力の大きさ・ストライド・インデックス数が妥当か (バッファの範囲に収まり、上限を超えないか) を確かめる。
[[nodiscard]] bool ValidateMeshletSource(const MeshletSource& source)
{
    if (!source.vertexData || !source.indexData || source.vertexCount == 0 || source.vertexStride < 12 ||
        (source.vertexStride & 3u) != 0 ||
        source.indexCount == 0 || source.indexCount % 3 != 0) {
        return false;
    }
    size_t requiredVertexBytes = 0;
    size_t requiredIndexBytes = 0;
    if (!CheckedMultiply(source.vertexCount, source.vertexStride, requiredVertexBytes) ||
        !CheckedMultiply(source.indexCount, sizeof(uint32_t), requiredIndexBytes) ||
        requiredVertexBytes > source.vertexDataBytes || requiredIndexBytes > source.indexDataBytes ||
        requiredVertexBytes > kMaximumBlobBytes ||
        requiredVertexBytes > (std::numeric_limits<uint32_t>::max)() ||
        requiredIndexBytes > kMaximumBlobBytes) {
        return false;
    }
    return source.vertexCount <= kMaximumBlobBytes / sizeof(uint32_t);
}

/// @brief 三角形を 1 つずつ足して meshlet を組み立てる。頂点数 64・三角形数 126 の上限に達するたびに meshlet を確定し、
/// @note 最後に記述子・頂点参照表・三角形表を 1 つのブロブへ詰める。
class MeshletAssembler {
public:
    /// @brief 作業用の表 (元の頂点番号 → 現在の meshlet 内の番号) を、すべて未割り当てで用意する。
    explicit MeshletAssembler(const MeshletSource& source)
        : m_source(source), m_localIndex(source.vertexCount, kUnassignedLocalIndex)
    {
        m_current.vertices.reserve(kMaximumMeshletVertices);
        m_current.primitives.reserve(kMaximumMeshletPrimitives);
        const size_t estimatedMeshletCount = (source.indexCount / 3u + kMaximumMeshletPrimitives - 1u) /
                                             kMaximumMeshletPrimitives;
        m_staged.reserve((std::min)(estimatedMeshletCount, static_cast<size_t>(kMaximumMeshletCount)));
    }

    /// @brief 全三角形を順に足す。クラスターの境目では今の meshlet を確定する (別のクラスターの三角形を混ぜないため)。
    [[nodiscard]] bool AddAllTriangles()
    {
        const auto& ranges = m_source.clusterRanges;
        for (size_t firstIndex = 0; firstIndex < m_source.indexCount; firstIndex += 3) {
            if (!ranges.empty() && firstIndex == ranges[m_clusterRangeIndex].endIndex) {
                if (!Flush()) {
                    return false;
                }
                ++m_clusterRangeIndex;
            }
            uint32_t triangle[3]{};
            std::memcpy(triangle, m_source.indexData + firstIndex * sizeof(uint32_t), sizeof(triangle));
            for (uint32_t vertexIndex : triangle) {
                if (vertexIndex >= m_source.vertexCount) {
                    return false;
                }
            }
            if (!AddTriangle(triangle)) {
                return false;
            }
        }
        return true;
    }

    /// @brief 最後の meshlet を確定し、全体の大きさを検査して、1 つのブロブへ詰める。成功したときだけ出力を書き換える。
    [[nodiscard]] bool Finish(std::vector<uint8_t>& outBlob, uint32_t& outMeshletCount)
    {
        if (!Flush() || m_staged.empty() || m_staged.size() > kMaximumMeshletCount) {
            return false;
        }
        // 32 ビットで表せて、4 の倍数であることも確認する。
        BlobLayout layout;
        if (!MeasureBlob(m_staged.size(), m_vertexLookup.size(), m_primitives.size(), layout)) {
            return false;
        }
        const bool validBlobSize = layout.totalBytes != 0 && layout.totalBytes <= kMaximumBlobBytes
            && layout.totalBytes <= (std::numeric_limits<uint32_t>::max)() && (layout.totalBytes & 3u) == 0;
        std::vector<MeshletDescriptor> descriptors;
        if (!validBlobSize || !ResolveOffsets(layout, descriptors)) {
            return false;
        }
        // 記述子・頂点参照・三角形表を、この順に 1 つのブロブへ詰める。
        std::vector<uint8_t> blob(layout.totalBytes);
        std::memcpy(blob.data(), descriptors.data(), layout.descriptorBytes);
        std::memcpy(blob.data() + layout.descriptorBytes, m_vertexLookup.data(), layout.lookupBytes);
        std::memcpy(blob.data() + layout.descriptorBytes + layout.lookupBytes, m_primitives.data(), layout.primitiveBytes);
        outBlob.swap(blob);
        outMeshletCount = static_cast<uint32_t>(descriptors.size());
        return true;
    }

private:
    /// @brief 組み立て中の meshlet を確定して表へ追加し、作業用の状態を空に戻す。上限を超える・サイズがあふれるなら false。
    bool Flush()
    {
        if (m_current.primitives.empty()) {
            return true;
        }
        if (m_staged.size() >= kMaximumMeshletCount ||
            m_vertexLookup.size() > (std::numeric_limits<uint32_t>::max)() ||
            m_primitives.size() > (std::numeric_limits<uint32_t>::max)()) {
            return false;
        }
        m_staged.push_back(MakeStagedDescriptor());
        m_vertexLookup.insert(m_vertexLookup.end(), m_current.vertices.begin(), m_current.vertices.end());
        m_primitives.insert(m_primitives.end(), m_current.primitives.begin(), m_current.primitives.end());
        BlobLayout layout;
        if (!MeasureBlob(m_staged.size(), m_vertexLookup.size(), m_primitives.size(), layout) ||
            layout.totalBytes > kMaximumBlobBytes) {
            return false;
        }
        for (uint32_t vertexIndex : m_current.vertices) {
            m_localIndex[vertexIndex] = kUnassignedLocalIndex;
        }
        ResetWorkingMeshlet(m_current);
        return true;
    }

    /// @brief 今の meshlet の記述子を作る。表の中の位置は、まだバイトではなく要素番号で持つ。
    StagedDescriptor MakeStagedDescriptor() const
    {
        StagedDescriptor staged{};
        staged.vertexLookupElementOffset = static_cast<uint32_t>(m_vertexLookup.size());
        staged.primitiveElementOffset = static_cast<uint32_t>(m_primitives.size());
        staged.descriptor.vertexCount = static_cast<uint32_t>(m_current.vertices.size());
        staged.descriptor.primitiveCount = static_cast<uint32_t>(m_current.primitives.size());
        for (size_t axis = 0; axis < 3; ++axis) {
            staged.descriptor.boundsMin[axis] = m_current.boundsMin[axis];
            staged.descriptor.boundsMax[axis] = m_current.boundsMax[axis];
        }
        if (m_source.terrainCones) {
            TerrainNormalCone cone;
            if (BuildTerrainNormalCone(m_current, m_source.vertexData, m_source.vertexStride, cone)) {
                // 地形は、バウンディングボックスの 4 つ目の要素 (w、幾何の境界には使わない余白) に円錐の情報を詰める。円錐を使わない通常の静的 meshlet では 0 のまま。
                staged.descriptor.boundsMin[3] = std::bit_cast<float>(cone.packedAxisCutoff);
                staged.descriptor.boundsMax[3] = cone.apexDistance;
            }
        }
        if (!m_source.clusterRanges.empty()) {
            staged.descriptor.boundsMin[3] = std::bit_cast<float>(m_source.clusterRanges[m_clusterRangeIndex].node);
        }
        return staged;
    }

    /// @brief この三角形を足すと、meshlet に何個新しい頂点が増えるかを数える。同じ三角形の中で同じ頂点が重なる場合は 1 回だけ数える。
    uint32_t CountAdditionalVertices(const uint32_t (&triangle)[3]) const
    {
        uint32_t additionalVertices = 0;
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t candidate = triangle[corner];
            if (m_localIndex[candidate] != kUnassignedLocalIndex) {
                continue;
            }
            bool repeated = false;
            for (size_t earlier = 0; earlier < corner; ++earlier) {
                repeated = repeated || triangle[earlier] == candidate;
            }
            if (!repeated) {
                ++additionalVertices;
            }
        }
        return additionalVertices;
    }

    /// @brief 三角形の 3 つの頂点を meshlet 内の番号に直す。初めて出てきた頂点は、位置を読んで番号を振り、境界ボックスも広げる。
    bool ToLocalTriangle(const uint32_t (&triangle)[3], std::array<uint32_t, 3>& localTriangle)
    {
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t vertexIndex = triangle[corner];
            uint8_t local = m_localIndex[vertexIndex];
            if (local == kUnassignedLocalIndex) {
                float position[3]{};
                if (!ReadPosition(m_source.vertexData, m_source.vertexStride, vertexIndex, position)) {
                    return false;
                }
                local = static_cast<uint8_t>(m_current.vertices.size());
                m_localIndex[vertexIndex] = local;
                m_current.vertices.push_back(vertexIndex);
                IncludePosition(m_current, position);
            }
            localTriangle[corner] = local;
        }
        return true;
    }

    /// @brief 三角形を 1 つ足す。三角形数か頂点数が上限を超えるなら、先に今の meshlet を確定して新しく始める。
    bool AddTriangle(const uint32_t (&triangle)[3])
    {
        const uint32_t additionalVertices = CountAdditionalVertices(triangle);
        if (m_current.primitives.size() == kMaximumMeshletPrimitives ||
            m_current.vertices.size() + additionalVertices > kMaximumMeshletVertices) {
            if (!Flush()) {
                return false;
            }
        }
        std::array<uint32_t, 3> localTriangle{};
        if (!ToLocalTriangle(triangle, localTriangle)) {
            return false;
        }
        m_current.primitives.push_back(localTriangle);
        return true;
    }

    /// @brief 記述子に、頂点参照表と三角形表の先頭位置 (ブロブの先頭からのバイト数) を書き込む。表の大きさが決まった今、初めて計算できる。
    bool ResolveOffsets(const BlobLayout& layout, std::vector<MeshletDescriptor>& descriptors) const
    {
        descriptors.reserve(m_staged.size());
        for (const StagedDescriptor& staged : m_staged) {
            const size_t vertexOffset = layout.descriptorBytes +
                static_cast<size_t>(staged.vertexLookupElementOffset) * sizeof(uint32_t);
            const size_t primitiveOffset = layout.descriptorBytes + layout.lookupBytes +
                static_cast<size_t>(staged.primitiveElementOffset) * sizeof(std::array<uint32_t, 3>);
            if (vertexOffset > (std::numeric_limits<uint32_t>::max)() ||
                primitiveOffset > (std::numeric_limits<uint32_t>::max)()) {
                return false;
            }
            MeshletDescriptor descriptor = staged.descriptor;
            descriptor.vertexOffsetBytes = static_cast<uint32_t>(vertexOffset);
            descriptor.primitiveOffsetBytes = static_cast<uint32_t>(primitiveOffset);
            descriptors.push_back(descriptor);
        }
        return true;
    }

    const MeshletSource& m_source;  ///< 構築元の入力。呼び出しの間だけ有効。
    std::vector<StagedDescriptor> m_staged;  ///< 確定済みの meshlet の記述子。
    std::vector<uint32_t> m_vertexLookup;  ///< 確定済みの meshlet が参照する頂点番号を並べた表。
    std::vector<std::array<uint32_t, 3>> m_primitives;  ///< 確定済みの meshlet の三角形 (meshlet 内の頂点番号の組) を並べた表。
    std::vector<uint8_t> m_localIndex;  ///< 元の頂点番号 → 現在の meshlet 内の番号。未割り当ては kUnassignedLocalIndex。
    WorkingMeshlet m_current;  ///< 組み立て中の meshlet。
    size_t m_clusterRangeIndex = 0;  ///< 今のクラスター範囲の番号。
};

} // namespace

// 頂点・インデックスの配列から meshlet のブロブを作る (このファイルの中心の処理)。
// ブロブの並びは [記述子 x N][頂点参照表 (uint32)][三角形表 (局所番号 3 つ)]。cluster 指定があるときは、クラスター (LOD の単位) の境目でも meshlet を切る。
// 呼び出しは、メッシュを初めて描くとき (キャッシュに無いとき) などで、描画前の準備として CPU で行う。
bool BuildMeshlets(const MeshletSource& source, std::vector<uint8_t>& outBlob, uint32_t& outMeshletCount)
{
    if (!ValidateMeshletSource(source)) {
        return false;
    }
    MeshletAssembler assembler(source);
    return assembler.AddAllTriangles() && assembler.Finish(outBlob, outMeshletCount);
}

namespace {

/// @see https://dev.epicgames.com/documentation/unreal-engine/nanite-technical-details Streaming geometry and always-resident detail.
/// @brief クラスター (LOD の単位) の meshlet を、深さごとのページ (64 KiB) に分けて、ストリーミング用の表を作る。
/// @note ページは「同じ深さの meshlet をまとめた塊」で、深さの順に GPU へ読み込めるようにする。
/// @note 手順は、(1) ノードの深さと全体の境界を求める、(2) meshlet を深さごとに分ける、(3) 各ページに入れる meshlet を決め、頂点参照と三角形表の位置を表に記録する。
/// @note ページの中身そのものは、GPU へ送るときに PackStreamPage で集める。
void BuildClusterStream(MeshletClusterData& data, std::span<const StaticClusterNode> nodes)
{
    // 1 ページの大きさ。uint32 の個数で数える。
    constexpr size_t PAGE_WORDS = (64u * 1024u) / sizeof(uint32_t);
    std::vector<uint32_t> depths(nodes.size());
    uint32_t maxDepth = 0;
    auto low = nodes.front().boundsMin;
    auto high = nodes.front().boundsMax;
    for (size_t i = nodes.size(); i > 0; --i) {
        const uint32_t parent = nodes[i - 1].parent;
        if (parent != UINT32_MAX) {
            depths[i - 1] = depths[parent] + 1u;
        }
        else {
            const auto& node = nodes[i - 1];
            data.streamRootError = (std::max)(data.streamRootError, node.error);
            low = {(std::min)(low.x, node.boundsMin.x), (std::min)(low.y, node.boundsMin.y),
                (std::min)(low.z, node.boundsMin.z)};
            high = {(std::max)(high.x, node.boundsMax.x), (std::max)(high.y, node.boundsMax.y),
                (std::max)(high.z, node.boundsMax.z)};
        }
        maxDepth = (std::max)(maxDepth, depths[i - 1]);
    }
    data.streamBoundsCenter = low * 0.5f + high * 0.5f;
    data.streamBoundsRadius = (high * 0.5f - low * 0.5f).Length();
    std::vector<std::vector<uint32_t>> depthMeshlets(maxDepth + 1u);
    const size_t descriptorBytes = data.meshletCount * sizeof(MeshletDescriptor);
    data.streamMetadata.reserve(descriptorBytes + data.bytes.size() - data.nodeOffsetBytes);
    data.streamMetadata.assign(data.bytes.begin(), data.bytes.begin() + descriptorBytes);
    data.streamNodeOffsetBytes = static_cast<uint32_t>(descriptorBytes);
    data.streamMetadata.insert(data.streamMetadata.end(), data.bytes.begin() + data.nodeOffsetBytes, data.bytes.end());
    data.streamTable = depths;
    data.streamTable.resize(nodes.size() + data.meshletCount * 3u);
    for (uint32_t i = 0; i < data.meshletCount; ++i) {
        uint32_t node = 0;
        std::memcpy(&node, data.bytes.data() + i * sizeof(MeshletDescriptor) + 12u, sizeof(node));
        depthMeshlets[depths[node]].push_back(i);
    }
    for (uint32_t depth = 0; depth <= maxDepth; ++depth) {
        MeshletStreamPage* page = nullptr;
        for (uint32_t index : depthMeshlets[depth]) {
            MeshletDescriptor descriptor;
            const size_t offset = index * sizeof(MeshletDescriptor);
            std::memcpy(&descriptor, data.bytes.data() + offset, sizeof(descriptor));
            const uint32_t meshletWords = descriptor.vertexCount + descriptor.primitiveCount * 3u;
            if (!page || page->wordCount + meshletWords > PAGE_WORDS) {
                data.streamPages.push_back({.depth = depth});
                page = &data.streamPages.back();
            }
            const size_t row = nodes.size() + index * 3u;
            data.streamTable[row] = static_cast<uint32_t>(data.streamPages.size() - 1u);
            data.streamTable[row + 1u] = page->wordCount;
            data.streamTable[row + 2u] = page->wordCount + descriptor.vertexCount;
            page->meshlets.push_back(index);
            page->wordCount += meshletWords;
            descriptor.boundsMax[3] = std::bit_cast<float>(index);
            std::memcpy(data.streamMetadata.data() + offset, &descriptor, sizeof(descriptor));
        }
    }
}

// クラスター LOD の階層を作り、その三角形の並びで meshlet のブロブを作って、結果をまとめる。
// 通常の頂点 (Vertex) のときは、ストリーミング用の表も作る。スキン付き頂点では、ボーンの重みの合計が 1 からどれだけずれているかも記録する。
template<class VertexType>
bool PackClusters(std::span<const VertexType> vertices,
    std::span<const uint32_t> indices, MeshletClusterData& output)
{
    StaticClusterBuild hierarchy;
    if (!BuildStaticClusterLod(vertices, indices, hierarchy)) {
        return false;
    }
    const auto* vertexBytes = static_cast<const uint8_t*>(static_cast<const void*>(vertices.data()));
    const auto* indexBytes = static_cast<const uint8_t*>(static_cast<const void*>(hierarchy.indices.data()));
    MeshletClusterData packed;
    const MeshletSource source{vertexBytes, vertices.size_bytes(), static_cast<uint32_t>(vertices.size()), sizeof(VertexType),
        indexBytes, hierarchy.indices.size() * sizeof(uint32_t), static_cast<uint32_t>(hierarchy.indices.size()),
        false, hierarchy.ranges};
    if (!BuildMeshlets(source, packed.bytes, packed.meshletCount)) {
        return false;
    }
    const size_t nodeBytes = hierarchy.nodes.size() * sizeof(StaticClusterNode);
    if (nodeBytes > kMaximumBlobBytes - packed.bytes.size()) {
        return false;
    }
    packed.nodeOffsetBytes = static_cast<uint32_t>(packed.bytes.size());
    // メッシュを使う間ずっと残るデータなので、resize の「大きめに確保」に任せず、ちょうどの大きさで取る。
    packed.bytes.reserve(packed.bytes.size() + nodeBytes);
    packed.bytes.resize(packed.bytes.size() + nodeBytes);
    std::memcpy(packed.bytes.data() + packed.nodeOffsetBytes, hierarchy.nodes.data(), nodeBytes);
    if constexpr (std::is_same_v<VertexType, SkinnedVertex>) {
        for (const auto& vertex : vertices) {
            const double sum = static_cast<double>(vertex.boneWeights[0]) + vertex.boneWeights[1]
                + vertex.boneWeights[2] + vertex.boneWeights[3];
            packed.maximumSkinWeightError = (std::max)(packed.maximumSkinWeightError, static_cast<float>(std::abs(sum - 1.0)));
        }
    }
    if constexpr (std::is_same_v<VertexType, Vertex>) {
        BuildClusterStream(packed, hierarchy.nodes);
    }
    output = std::move(packed);
    return true;
}

} // namespace

} // namespace meshlet_detail

/// @brief ページの中身を、meshlet ごとに「頂点参照、三角形表」の順で並べる。BuildClusterStream が表に書いた位置と同じ並びにする。
std::vector<uint32_t> MeshletClusterData::PackStreamPage(size_t page) const
{
    const MeshletStreamPage& source = streamPages[page];
    std::vector<uint32_t> words(source.wordCount);
    size_t written = 0;
    const auto append = [&](size_t offsetBytes, size_t count) {
        std::memcpy(words.data() + written, bytes.data() + offsetBytes, count * sizeof(uint32_t));
        written += count;
    };
    for (const uint32_t index : source.meshlets) {
        MeshletDescriptor descriptor;
        std::memcpy(&descriptor, bytes.data() + index * sizeof(descriptor), sizeof(descriptor));
        append(descriptor.vertexOffsetBytes, descriptor.vertexCount);
        append(descriptor.primitiveOffsetBytes, descriptor.primitiveCount * size_t{3});
    }
    return words;
}

// 通常の頂点用のクラスター構築。実体は PackClusters。
bool MeshletGeometryBuilder::BuildClusters(std::span<const Vertex> vertices,
    std::span<const uint32_t> indices, MeshletClusterData& output)
{
    return meshlet_detail::PackClusters(vertices, indices, output);
}

// スキン付き頂点用のクラスター構築。実体は PackClusters。
bool MeshletGeometryBuilder::BuildClusters(std::span<const SkinnedVertex> vertices,
    std::span<const uint32_t> indices, MeshletClusterData& output)
{
    return meshlet_detail::PackClusters(vertices, indices, output);
}

// クラスターなし・地形の円錐なしの、通常の meshlet ブロブを作る入口。実体は BuildMeshlets。
bool MeshletGeometryBuilder::Build(const MeshletBuildInput& input,
                                   std::vector<uint8_t>& outBlob,
                                   uint32_t& outMeshletCount)
{
    const meshlet_detail::MeshletSource source{input.vertexData, input.vertexDataBytes, input.vertexCount, input.vertexStride,
        input.indexData, input.indexDataBytes, input.indexCount, false, {}};
    return meshlet_detail::BuildMeshlets(source, outBlob, outMeshletCount);
}

} // namespace fbzz::renderer
