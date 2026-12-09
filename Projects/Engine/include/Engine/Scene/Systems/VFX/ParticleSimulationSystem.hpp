/// @file    ParticleSimulationSystem.hpp
/// @brief   Particleの再生時間・Emission要求を描画回数から独立してフレーム単位で更新する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>

namespace fbzz::scene {

/// @note ParticleSimulationSystem — Particleの再生状態とEmissionスケジュールをLateUpdateで一度だけ進める。
class ParticleSimulationSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "ParticleSimulationSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase GetPhase() const override { return Phase::LateUpdate; }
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
