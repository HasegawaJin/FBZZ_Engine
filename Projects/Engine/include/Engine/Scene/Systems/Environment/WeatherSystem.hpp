/// @file    WeatherSystem.hpp
/// @brief   WeatherComponent の降雨量から濡れ量を時間積分する
/// @author  Hasegawa Jin
/// @date    2026-08-25
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>

namespace fbzz::scene {

/// @brief WeatherComponent の降雨量から濡れ量を時間積分する。
class WeatherSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "WeatherSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase GetPhase() const override { return Phase::LateUpdate; }
    /// @note 編集中も走らせる。
    /// @note «手で置いた wetness を残す» には autoWetness を切る。編集中は時間積分せず目標値へ
    /// @note 即座に合わせる (Update 参照)。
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
