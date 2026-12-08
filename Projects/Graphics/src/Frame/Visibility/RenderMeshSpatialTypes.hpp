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
    uint32_t index = 0, generation = 0;  ///< メッシュの番号と世代。
    uint64_t lifetime = 0;  ///< 寿命の識別子。
    bool skinned = false;  ///< スキンメッシュか。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const MeshIdentity&) const = default;
};

struct MeshSource {
    MeshIdentity identity;  ///< メッシュの識別子。
    math::Vector3 center{};  ///< 境界球の中心。
    float radius = 0.0f;  ///< 境界球の半径。
    bool dynamic = false;  ///< 動的に動くか。
};

struct IndexOptions {
    QueryMode mode = QueryMode::LINEAR;  ///< 問い合わせの方式。
    DenseUpdate denseUpdate = DenseUpdate::REBUILD;  ///< 変更が多いときの更新方式。
    UpdateMode updateMode = UpdateMode::LEGACY;  ///< 更新の方式。
    uint32_t minimumTreeItems = 16;  ///< 木を作る最小の項目数。それ未満は線形走査にする。
    float denseChangeRatio = 0.5f;  ///< 変更の割合がこの値を超えたら全体を再構築する。
};

[[nodiscard]] inline bool SameOptions(const IndexOptions& a, const IndexOptions& b)
{
    return a.mode == b.mode && a.denseUpdate == b.denseUpdate && a.updateMode == b.updateMode
        && a.minimumTreeItems == b.minimumTreeItems
        && std::bit_cast<uint32_t>(a.denseChangeRatio) == std::bit_cast<uint32_t>(b.denseChangeRatio);
}

struct UpdateDiagnostics {
    size_t sources = 0, staticSources = 0, dynamicSources = 0, unboundedSources = 0;  ///< 項目数の内訳 (全体・静的・動的・境界なし)。
    size_t witnessedSources = 0;  ///< 境界を確認済みの項目数。
    size_t changedBounds = 0, changedMembership = 0;  ///< 境界の変更数と所属の変更数。
    size_t rebuiltTrees = 0, refittedTrees = 0, refittedLeaves = 0;  ///< 再構築した木の数・再フィットした木の数・再フィットした葉の数。
    size_t refitSortedAncestors = 0, refitScannedNodes = 0;  ///< 再フィットで並べ直した祖先の数と、走査したノード数。
    size_t nodes = 0, retainedBytes = 0;  ///< ノード数と保持しているバイト数。
    bool denseLinearFallback = false;  ///< 線形走査へ切り替えたか。
};

struct QueryDiagnostics {
    size_t visitedNodes = 0, testedLeaves = 0, candidates = 0;  ///< 走査したノード数・テストした葉の数・候補数。
    bool linear = false, numericFallback = false;  ///< 線形走査したか・数値誤差の対策へ切り替えたか。
};

} // namespace fbzz::renderer::spatial_detail
