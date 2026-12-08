/// @file    WorldQuery.hpp
/// @brief   World のコライダー登録に対するレイキャスト・球スイープ・球オーバーラップ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Physics/World/ColliderLifetime.hpp>
#include <Physics/World/ColliderQueryIndex.hpp>
#include <functional>
#include <vector>

namespace fbzz::physics {

class World;
class SphereCastBatch;

/// @brief レイキャストの結果。hit = false のときフィールドは未定義。
struct RaycastHit {
    math::Vector3 point;        ///< @note ヒット点 (ワールド空間)
    math::Vector3 normal;       ///< @note ヒット面の外向き法線
    float         distance = 0; ///< @note origin からの距離
    const Collider* collider = nullptr; ///< @note ヒットしたコライダー
    RigidBody*      body     = nullptr; ///< @note 紐づく剛体 (static なら nullptr)
};

/// @brief コライダーの絞り込み。nullptr のとき全コライダーを対象にする。渡すと false を
/// @note 返したコライダーをスキップする。
/// @note 例: 静的かつ非トリガーのみ →
/// @note `[](const ColliderInstance& i){ return !i.isTrigger && (!i.body || i.body->IsStatic()); }`
using ColliderFilter = std::function<bool(const ColliderInstance&)>;

/// @brief World のコライダー登録を読み取る空間クエリの窓口。`World::Query()` で得る。
/// @note Step() の前後どちらでも呼べる。コライダーは UpdateColliders() 後の状態を使う。
/// @note World の登録・索引を借りる軽い値で、World の同期・移動・破棄をまたいで保持しない。
/// @pre 同期・個体の変更・破棄は所有スレッドのみ。並行 read query と重ねない。
/// @see Docs/design/runtime-workset-optimization.md
class WorldQuery {
public:
    /// @brief レイの最も近い交差を求める。
    /// @param[in] origin レイの開始位置。ワールド座標。
    /// @param[in] direction レイの向き。正規化してから距離を求める。
    /// @param[in] maxDistance 開始位置から調べる最大距離 [m]。
    /// @param[out] hit 最近接の結果。交差しなかった場合は未変更。
    /// @param[in] filter 対象とするコライダーの判定。空なら絞り込まない。
    /// @return 交差が見つかれば true。
    FBZZ_PHYSICS_API bool Raycast(const math::Vector3& origin,
                 const math::Vector3& direction,
                 float                maxDistance,
                 RaycastHit&          hit,
                 ColliderFilter       filter = nullptr) const;

    /// @brief 全ヒットを距離昇順で返す。
    FBZZ_PHYSICS_API std::vector<RaycastHit> RaycastAll(const math::Vector3& origin,
                                       const math::Vector3& direction,
                                       float                maxDistance,
                                       ColliderFilter       filter = nullptr) const;

    /// @brief 球形スイープ (Sphere Cast)。最も近い 1 件のみ返す。
    FBZZ_PHYSICS_API bool SphereCast(const math::Vector3& origin,
                    float                radius,
                    const math::Vector3& direction,
                    float                maxDistance,
                    RaycastHit&          hit,
                    ColliderFilter       filter = nullptr) const;

    /// @brief 同じ読み取り区間の球スイープで、BVH の境界照合を一度だけ行う。
    /// @pre バッチの利用中は World の同期・移動・破棄と、登録個体の変更・破棄を行わない。
    [[nodiscard]] FBZZ_PHYSICS_API SphereCastBatch PrepareSphereCasts() const;

    /// @brief 球と重なるコライダーを全て返す (順序未定義)。
    FBZZ_PHYSICS_API std::vector<const ColliderInstance*> OverlapSphere(
                    const math::Vector3& center,
                    float                radius,
                    ColliderFilter       filter = nullptr) const;

private:
    friend class World;
    friend class SphereCastBatch;
    WorldQuery(const std::vector<ColliderInstance>& colliders, const std::vector<ColliderLifetime>& lifetimes,
               const ColliderQueryIndex& index)
        : m_colliders(colliders), m_lifetimes(lifetimes), m_index(index) {}

    bool SphereCastImpl(const math::Vector3& origin, float radius, const math::Vector3& direction,
        float maxDistance, RaycastHit& hit, const ColliderFilter& filter, const bool* preparedIndex) const;

    const std::vector<ColliderInstance>& m_colliders; ///< World が保持するコライダー登録の並び。非所有。
    const std::vector<ColliderLifetime>& m_lifetimes; ///< m_colliders と同じ添字の寿命照合表。非所有。
    const ColliderQueryIndex& m_index; ///< 候補を絞る BVH。非所有。
};

/// @brief 同じ読み取り区間で球スイープを繰り返すための、BVH 照合済みの問い合わせ。
class SphereCastBatch {
public:
    FBZZ_PHYSICS_API bool Cast(const math::Vector3& origin, float radius,
        const math::Vector3& direction, float maxDistance, RaycastHit& hit,
        const ColliderFilter& filter = nullptr) const;

private:
    friend class WorldQuery;
    SphereCastBatch(const WorldQuery& query, bool useIndex) : m_query(query), m_useIndex(useIndex) {}
    WorldQuery m_query; ///< バッチ中に問い合わせる World 登録の借用。
    bool m_useIndex; ///< バッチ開始時に BVH の有効性を照合した結果。
};

} /// @note namespace fbzz::physics
