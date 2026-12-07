/// @file    RenderMeshSpatialTypes.hpp
/// @brief   空間索引と問い合わせが共有する値型 (球の入力・設定・診断値) を定義する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Math/LinearAlgebra/Vector3.hpp>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace fbzz::renderer::spatial_detail {

enum class QueryMode { LINEAR, BVH, AUTO };
enum class DenseUpdate { REFIT, REBUILD, LINEAR };
enum class UpdateMode { LEGACY, STABLE };

struct MeshIdentity {
    uint32_t index = 0, generation = 0;
    uint64_t lifetime = 0;
    bool skinned = false;
    bool operator==(const MeshIdentity&) const = default;
};

struct MeshSource {
    MeshIdentity identity;
    math::Vector3 center{};
    float radius = 0.0f;
    bool dynamic = false;
};

struct IndexOptions {
    QueryMode mode = QueryMode::LINEAR;
    DenseUpdate denseUpdate = DenseUpdate::REBUILD;
    UpdateMode updateMode = UpdateMode::LEGACY;
    uint32_t minimumTreeItems = 16;
    float denseChangeRatio = 0.5f;
};

[[nodiscard]] inline bool SameOptions(const IndexOptions& a, const IndexOptions& b)
{
    return a.mode == b.mode && a.denseUpdate == b.denseUpdate && a.updateMode == b.updateMode
        && a.minimumTreeItems == b.minimumTreeItems
        && std::bit_cast<uint32_t>(a.denseChangeRatio) == std::bit_cast<uint32_t>(b.denseChangeRatio);
}

struct UpdateDiagnostics {
    size_t sources = 0, staticSources = 0, dynamicSources = 0, unboundedSources = 0;
    size_t witnessedSources = 0;
    size_t changedBounds = 0, changedMembership = 0;
    size_t rebuiltTrees = 0, refittedTrees = 0, refittedLeaves = 0;
    size_t refitSortedAncestors = 0, refitScannedNodes = 0;
    size_t nodes = 0, retainedBytes = 0;
    bool denseLinearFallback = false;
};

struct QueryDiagnostics {
    size_t visitedNodes = 0, testedLeaves = 0, candidates = 0;
    bool linear = false, numericFallback = false;
};

} // namespace fbzz::renderer::spatial_detail
