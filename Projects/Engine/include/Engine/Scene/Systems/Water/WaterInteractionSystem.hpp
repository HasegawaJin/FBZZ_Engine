/// @file    WaterInteractionSystem.hpp
/// @brief   Cleanupの直列境界で接触演出の寿命・粒子・数値snapshotを更新する。
/// @author  Hasegawa Jin
/// @date    2026-10-09
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>
#include <Engine/Scene/Water/WaterInteraction.hpp>
#include <memory>

namespace fbzz::scene {
/// @brief Cleanupの直列境界で接触演出の寿命・粒子・数値snapshotを更新する。
class WaterInteractionSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "WaterInteractionSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase GetPhase() const override { return Phase::Cleanup; }
    /// @brief 実行モードを返す。
    RunMode GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    ComponentAccess GetAccess() const override { return ComponentAccess{}.Unrestricted(); }
    /// @brief システムの更新を行う。
    /// @param[in,out] context 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& context) override;
private:
    std::shared_ptr<WaterInteractionSceneStore> m_store; ///< 水面との相互作用を持つ Scene ごとの共有状態。
};
} // namespace fbzz::scene
