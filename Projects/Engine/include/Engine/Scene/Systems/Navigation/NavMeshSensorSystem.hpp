/// @file    NavMeshSensorSystem.hpp
/// @brief   NavMeshSensorComponent の視野角・距離・遮蔽判定を毎フレーム評価し、。
/// @author  Hasegawa Jin
/// @date    2026-06-17

/// @note autoChase が有効なら同 GO の NavMeshAgentComponent を自動で追跡させる。
/// @note NavMeshPatrolSystem より前、NavigationSystem より前に呼ぶ。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @brief NavMeshSensorComponent の視野角・距離・遮蔽判定を毎フレーム評価し。
class NavMeshSensorSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "NavMeshSensorSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Navigation; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
