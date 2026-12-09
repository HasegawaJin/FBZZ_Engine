/// @file    UIAnimatorSystem.hpp
/// @brief   UIAnimator の Tween を進める System。
/// @author  Hasegawa Jin
/// @date    2026-05-23

/// @note 色・位置・スケールの補間結果を UIImage / UIText / Transform へ書き込む。
/// @note TransformLateUpdate より前に実行し、世界行列再計算へ反映させる。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @brief UIAnimator の Tween を進める System。
class UIAnimatorSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "UIAnimatorSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateUpdate; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
