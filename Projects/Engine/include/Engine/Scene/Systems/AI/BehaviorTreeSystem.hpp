/// @file    BehaviorTreeSystem.hpp
/// @brief   BehaviorTreeComponent を毎フレーム評価し、NavMeshAgent 等へ指示を出す System。
/// @author  Hasegawa Jin
/// @date    2026-08-12

/// @note 実行順 (Phase::Navigation): NavMeshSensorSystem → BehaviorTreeSystem → NavMeshPatrolSystem → NavigationSystem
/// @note Patrol より前: BT が先に `SetTarget` を呼べば同フレームで巡回を抑止できる。逆順だと
/// @note Patrol の `SetDestination` (target を INVALID にする) と毎フレーム上書きし合い振動する。
/// @note Sensor より後: 条件ノードはそのフレームに書かれた知覚結果を読む必要がある。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"
#include <Math/LinearAlgebra/Vector3.hpp>
#include <vector>

namespace fbzz::scene {

/// @brief BehaviorTreeComponent を毎フレーム評価し、NavMeshAgent 等へ指示を出す System。
class BehaviorTreeSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "BehaviorTreeSystem"; }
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

private:
    std::vector<math::Vector3> m_cameraPositions; ///< カメラ位置の一時バッファー。更新のたびに作り直す。
};

} // namespace fbzz::scene
