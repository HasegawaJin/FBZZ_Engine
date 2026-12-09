/// @file    LightFlickerSystem.hpp
/// @brief   LightComponent の明滅設定から intensity を毎フレーム作り直す
/// @author  Hasegawa Jin
/// @date    2026-09-12

/// @note 揺れの形は LightComponent (flickerMode/Amplitude/Frequency/Noise/Phase/Seed/Curve) が持ち、
/// @note ここは «掛けて書く» だけを担う。
/// @note Play 中だけ動かす理由: intensity は保存されるフィールドのため、編集中も動かすと揺れの
/// @note 途中値をシーンへ保存してしまい、オーサリングしたピークが戻らなくなる。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>

namespace fbzz::scene {

/// @brief LightComponent の明滅設定から intensity を毎フレーム作り直す。
class LightFlickerSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "LightFlickerSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase GetPhase() const override { return Phase::LateScript; }
    /// @brief 実行モードを返す。
    RunMode GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess GetAccess() const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints GetOrder() const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
