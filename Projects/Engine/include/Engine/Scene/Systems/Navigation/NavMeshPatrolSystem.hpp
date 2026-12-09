/// @file    NavMeshPatrolSystem.hpp
/// @brief   NavMeshPatrolComponent を持つ GameObject の NavMeshAgentComponent へ、。
/// @author  Hasegawa Jin
/// @date    2026-06-17

/// @note 巡回ウェイポイントの目的地を順番に SetDestination する。NavigationSystem の前に呼ぶ。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @brief NavMeshPatrolComponent を持つ GameObject の NavMeshAgentComponent へ。
class NavMeshPatrolSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "NavMeshPatrolSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Navigation; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
