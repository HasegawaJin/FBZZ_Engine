/// @file    PairFilter.hpp
/// @brief   位置を見る前に、コライダーの組を衝突判定から外すかを決める規則。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <cstdint>
#include <functional>

namespace fbzz::physics
{
    /// @brief 組を判定するか、しないならその理由。
    enum class PairFilterResult : uint8_t
    {
        TEST, ///< 位置を調べて、重なっていれば接触にする。
        LAYERS_IGNORED, ///< レイヤー衝突表が、この 2 つのレイヤーをぶつけない設定になっている。
        SAME_BODY, ///< 同じ剛体に属する。
        BOTH_AT_REST, ///< どちらも動かないか、休止している。押し戻しても状態が変わらない。
    };

    /// @brief この組を衝突判定にかけるかを決める。
    /// @param[in] a 1 番目の登録。
    /// @param[in] b 2 番目の登録。
    /// @param[in] layerFilter レイヤーの組を通すか判定する。空ならレイヤーで絞り込まない。
    /// @note 広域判定と、「なぜ当たらないか」の診断が同じ規則を使うための正本。
    [[nodiscard]] FBZZ_PHYSICS_API PairFilterResult FilterCollisionPair(const ColliderInstance& a, const ColliderInstance& b,
                                                                        const std::function<bool(int, int)>& layerFilter);

} // namespace fbzz::physics
