/// @file    StaticClusterLod.cpp
/// @brief   静的・スキン付き・水面の形状を調べて、クラスター LOD の木 (ClusterTree) へ渡す。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#include "StaticClusterLod.hpp"
#include "ClusterTree.hpp"
#include <Graphics/RHI/Geometry/WaterSurfaceCluster.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <utility>

namespace fbzz::renderer {
namespace {

using cluster_detail::CLUSTER_LEAF_TRIANGLES;
using math::Vector3;

/// 元のメッシュの三角形の上限。これより多いメッシュはクラスターにしない。
constexpr size_t CLUSTER_MAX_SOURCE_TRIANGLES = 1000000;

/// 位置が完全に同じか (-0 と +0 は同じとみなす)。
[[nodiscard]] bool IsSamePosition(const Vector3& a, const Vector3& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

/// 位置から表の置き場所を決める値を作る。-0 は +0 に直してから混ぜる。
[[nodiscard]] size_t HashPosition(const Vector3& position)
{
    constexpr uint64_t MIX = 0x9E3779B97F4A7C15ull;
    uint64_t hash = std::bit_cast<uint32_t>(position.x + 0.0f);
    hash = (hash ^ (hash >> 32u)) * MIX + std::bit_cast<uint32_t>(position.y + 0.0f);
    hash = (hash ^ (hash >> 32u)) * MIX + std::bit_cast<uint32_t>(position.z + 0.0f);
    hash = (hash ^ (hash >> 32u)) * MIX;
    return static_cast<size_t>(hash >> 32u);
}

/// 同じ位置に 2 つ以上ある頂点の全部に印を付ける。
void MarkSharedPositions(std::span<const Vector3> positions, std::vector<uint8_t>& marks)
{
    const size_t mask = std::bit_ceil(positions.size() * 2) - 1;
    std::vector<uint32_t> firstVertices(mask + 1, UINT32_MAX);
    for (uint32_t vertex = 0; vertex < positions.size(); ++vertex) {
        size_t slot = HashPosition(positions[vertex]) & mask;
        while (firstVertices[slot] != UINT32_MAX && !IsSamePosition(positions[firstVertices[slot]], positions[vertex])) {
            slot = (slot + 1) & mask;
        }
        if (firstVertices[slot] == UINT32_MAX) {
            firstVertices[slot] = vertex;
            continue;
        }
        marks[vertex] = marks[firstVertices[slot]] = 1;
    }
}

// 位置・インデックスからクラスター LOD の木を作る共通処理。三角形が少なすぎる・多すぎる・入力が不正なら false。
// protectedVertices は動かせない頂点、preserveXZ は水面用 (上下の向きを保つ)、skinGroups はスキニング用の骨の組み合わせの番号。
bool BuildClusterLod(std::span<const Vector3> positions, std::span<const uint32_t> indices,
    std::span<const uint8_t> protectedVertices, bool preserveXZ, StaticClusterBuild& output,
    std::span<const uint32_t> skinGroups = {})
{
    const size_t triangleCount = indices.size() / 3;
    if (indices.size() % 3 != 0 || triangleCount <= CLUSTER_LEAF_TRIANGLES
        || triangleCount > CLUSTER_MAX_SOURCE_TRIANGLES || positions.size() > indices.size()
        || (!protectedVertices.empty() && protectedVertices.size() != positions.size())) {
        return false;
    }

    // 範囲外の頂点番号と、非有限の座標は拒否する。
    if (std::any_of(indices.begin(), indices.end(), [&](uint32_t vertex) { return vertex >= positions.size(); })
        || !std::all_of(positions.begin(), positions.end(), [](const Vector3& position) { return math::IsFinite(position); })) {
        return false;
    }

    // 位置が同じ頂点は、UV の継ぎ目や法線の角 (ハードエッジ) かもしれない。つながり方が違っても、形が崩れないよう動かせない頂点 (継ぎ目) として扱う。
    std::vector<uint8_t> seams(positions.size());
    if (!protectedVertices.empty()) {
        std::copy(protectedVertices.begin(), protectedVertices.end(), seams.begin());
    }
    MarkSharedPositions(positions, seams);
    // 一時の入れ物に作って、成功してから出力へ移す (失敗時に出力を壊さないため)。簡略化が何も起きなかったときは、LOD にする意味が無いので false。
    StaticClusterBuild staged;
    if (!cluster_detail::BuildClusterTree({positions, seams, skinGroups, preserveXZ}, indices, staged)
        || (!preserveXZ && staged.indices.size() == indices.size())) {
        return false;
    }
    output = std::move(staged);
    return true;
}

} // namespace

// 静的メッシュ (骨で動かないもの) のクラスター LOD を作る。
bool BuildStaticClusterLod(std::span<const Vertex> vertices, std::span<const uint32_t> indices,
    StaticClusterBuild& output)
{
    if (vertices.size() > indices.size() || indices.size() / 3 > CLUSTER_MAX_SOURCE_TRIANGLES) {
        return false;
    }
    std::vector<Vector3> positions;
    positions.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        positions.push_back(vertex.position);
    }
    return BuildClusterLod(positions, indices, {}, false, output);
}

// スキニングメッシュのクラスター LOD を作る。頂点の骨の影響 (番号と重み) が同じものを同じ組として番号を付け、違う組の頂点は統合しないようにする。
// 重みが負・非有限、骨番号が 128 以上、重みの合計が 1 でないものは不正として拒否する。
bool BuildStaticClusterLod(std::span<const SkinnedVertex> vertices, std::span<const uint32_t> indices,
    StaticClusterBuild& output)
{
    if (vertices.size() > indices.size() || indices.size() / 3 > CLUSTER_MAX_SOURCE_TRIANGLES) {
        return false;
    }
    using Influence = std::pair<uint32_t, float>;
    std::map<std::array<Influence, 4>, uint32_t> uniqueGroups;
    std::vector<Vector3> positions;
    std::vector<uint32_t> groups;
    positions.reserve(vertices.size());
    groups.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        std::array<Influence, 4> influences{};
        float totalWeight = 0.0f;
        for (size_t i = 0; i < influences.size(); ++i) {
            const float weight = vertex.boneWeights[i];
            if (!std::isfinite(weight) || weight < 0.0f || vertex.boneIndices[i] >= 128u) {
                return false;
            }
            totalWeight += weight;
            if (weight > 0.0f) {
                influences[i] = {vertex.boneIndices[i], weight};
            }
        }
        if (std::abs(totalWeight - 1.0f) > 1.0e-6f) {
            return false;
        }
        std::sort(influences.begin(), influences.end());
        const auto [group, inserted] = uniqueGroups.try_emplace(influences, static_cast<uint32_t>(uniqueGroups.size()));
        static_cast<void>(inserted);
        positions.push_back(vertex.position);
        groups.push_back(group->second);
    }
    return BuildClusterLod(positions, indices, {}, false, output, groups);
}

// 水面メッシュのクラスターを作る。作ったノードごとに、子孫の先頭と、描画に使うインデックスの範囲 (開始・個数) を持たせて返す。
bool BuildWaterSurfaceClusters(std::span<const WaterVertex> vertices, std::span<const uint32_t> indices,
    std::span<const uint8_t> protectedVertices, std::vector<WaterSurfaceCluster>& outClusters,
    std::vector<uint32_t>& outIndices)
{
    if (indices.size() / 3 <= CLUSTER_LEAF_TRIANGLES
        || indices.size() / 3 > CLUSTER_MAX_SOURCE_TRIANGLES || vertices.size() > indices.size()) {
        return false;
    }
    std::vector<Vector3> positions;
    positions.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        positions.push_back(vertex.position);
    }
    StaticClusterBuild hierarchy;
    if (!BuildClusterLod(positions, indices, protectedVertices, true, hierarchy)) {
        return false;
    }

    std::vector<WaterSurfaceCluster> clusters(hierarchy.nodes.size());
    for (uint32_t i = 0; i < clusters.size(); ++i) {
        clusters[i].firstDescendant = i;
    }
    for (uint32_t i = 0; i < clusters.size(); ++i) {
        const auto& node = hierarchy.nodes[i];
        auto& cluster = clusters[i];
        cluster.boundsMin = node.boundsMin;
        cluster.boundsMax = node.boundsMax;
        cluster.error = node.error;
        if (node.parent != UINT32_MAX) {
            auto& first = clusters[node.parent].firstDescendant;
            first = (std::min)(first, cluster.firstDescendant);
        }
    }
    std::vector<uint32_t> orderedIndices;
    orderedIndices.reserve(hierarchy.indices.size());
    // Contiguous leaf ranges merge into a single draw when all fine clusters are visible.
    // 葉のクラスターを先に連続して並べる。全部の細かいクラスターが見えるときは、連続した範囲を 1 回の描画にまとめられる。
    for (bool leaves : {true, false}) {
        size_t begin = 0;
        for (const auto& range : hierarchy.ranges) {
            auto& cluster = clusters[range.node];
            if ((cluster.firstDescendant == range.node) == leaves) {
                cluster.startIndex = static_cast<uint32_t>(orderedIndices.size());
                cluster.indexCount = static_cast<uint32_t>(range.endIndex - begin);
                orderedIndices.insert(orderedIndices.end(), hierarchy.indices.begin() + begin,
                    hierarchy.indices.begin() + range.endIndex);
            }
            begin = range.endIndex;
        }
    }
    outClusters = std::move(clusters);
    outIndices = std::move(orderedIndices);
    return true;
}

} // namespace fbzz::renderer
