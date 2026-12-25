/// @file    ColliderDebugFilter.hpp
/// @brief   当たり判定の表示の区分と、区分ごとの色・絞り込み。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>

namespace fbzz::scene {

/// @brief コライダーが、シミュレーションで何として扱われているか。表示の色はこれで決まる。
/// @note 上から順に調べ、最初に当てはまった区分になる。例えば、トリガーは剛体に付いていてもトリガーとして出す。
enum class ColliderDebugState : uint8_t {
    TRIGGER,   ///< 重なりを調べるだけで、ぶつからない。
    CHARACTER, ///< CharacterController が動かす物の当たり。
    STATIC,    ///< 動かない。剛体が無い物も含む。
    SLEEPING,  ///< 動ける剛体だが、止まっていて計算を休んでいる。
    MOVING,    ///< 動いている剛体。
};

/// @brief 区分の色を返す。Scene View の線と、Editor の凡例が同じ色を使う。
/// @param[in] state 区分。
[[nodiscard]] constexpr math::Vector4 ColliderDebugColor(ColliderDebugState state)
{
    switch (state) {
    case ColliderDebugState::TRIGGER:
        return {0.85f, 0.35f, 1.00f, 1.0f};
    case ColliderDebugState::CHARACTER:
        return {1.00f, 0.45f, 0.35f, 1.0f};
    case ColliderDebugState::STATIC:
        return {0.10f, 1.00f, 0.35f, 1.0f};
    case ColliderDebugState::SLEEPING:
        return {0.60f, 0.55f, 0.35f, 1.0f};
    case ColliderDebugState::MOVING:
        return {1.00f, 0.85f, 0.20f, 1.0f};
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

inline constexpr math::Vector4 WHEEL_DEBUG_COLOR = {0.25f, 0.80f, 1.00f, 1.0f}; ///< 車輪とサスペンションの線の色。

/// @brief 当たり判定の表示の絞り込み。状態と形の両方が true のコライダーだけを描く。
/// @note 描き方の設定なので、Game View 用に表示を消すとき (StripForGameView) も変えない。
struct ColliderDebugFilter {
    /// @name 状態
    /// @{
    bool staticBodies = true;   ///< 動かない物を描くか。
    bool movingBodies = true;   ///< 動いている剛体を描くか。
    bool sleepingBodies = true; ///< 止まって休んでいる剛体を描くか。
    bool triggers = true;       ///< トリガーを描くか。
    bool characters = true;     ///< CharacterController の当たりを描くか。
    /// @}
    /// @name 形
    /// @{
    bool primitives = true;  ///< 箱・球・カプセル・円柱を描くか。
    bool convexHulls = true; ///< 凸包を描くか。
    bool meshes = true;      ///< 三角形メッシュを描くか。
    bool terrain = true;     ///< 地形を描くか。
    bool wheels = true;      ///< 車輪を描くか。
    /// @}
    bool selectedOnly = false; ///< 選択した物とその子だけを描くか。

    /// @brief この状態の物を描くか。
    /// @param[in] state 調べる区分。
    [[nodiscard]] constexpr bool Shows(ColliderDebugState state) const
    {
        switch (state) {
        case ColliderDebugState::TRIGGER:
            return triggers;
        case ColliderDebugState::CHARACTER:
            return characters;
        case ColliderDebugState::STATIC:
            return staticBodies;
        case ColliderDebugState::SLEEPING:
            return sleepingBodies;
        case ColliderDebugState::MOVING:
            return movingBodies;
        }
        return true;
    }

    /// @return 全てのメンバーが等しければ true。
    [[nodiscard]] bool operator==(const ColliderDebugFilter&) const = default;
};

} // namespace fbzz::scene
