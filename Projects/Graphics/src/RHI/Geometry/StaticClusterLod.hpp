/// @file    StaticClusterLod.hpp
/// @brief   Import-time hierarchy for opaque static triangle meshes.
/// @author  Hasegawa Jin
/// @date    2026-11-11
#pragma once
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <span>

namespace fbzz::renderer {

/// @note The 32-byte GPU node bounds enclose the source geometry, including all descendants.
struct StaticClusterNode {
    math::Vector3 boundsMin;  ///< ノードの AABB の最小点。
    float error = 0.0f;  ///< ノードの幾何誤差。
    math::Vector3 boundsMax;  ///< ノードの AABB の最大点。
    uint32_t parent = UINT32_MAX;  ///< 親ノードの番号。無ければ UINT32_MAX。
};
static_assert(sizeof(StaticClusterNode) == 32);

struct StaticClusterRange {
    size_t endIndex;  ///< ノードが担当する index 範囲の終端。
    uint32_t node;  ///< 範囲に対応するノードの番号。
};

struct StaticClusterBuild {
    std::vector<StaticClusterNode> nodes;  ///< ノードの列。
    std::vector<StaticClusterRange> ranges;  ///< ノードごとの index 範囲。
    std::vector<uint32_t> indices;  ///< 並べ替えた index。
};

/// @see https://dev.epicgames.com/documentation/unreal-engine/nanite-in-unreal-engine Nanite Virtualized Geometry Overview, hierarchical clusters.
[[nodiscard]] bool BuildStaticClusterLod(std::span<const Vertex> vertices,
    std::span<const uint32_t> indices, StaticClusterBuild& output);
[[nodiscard]] bool BuildStaticClusterLod(std::span<const SkinnedVertex> vertices,
    std::span<const uint32_t> indices, StaticClusterBuild& output);

} // namespace fbzz::renderer
