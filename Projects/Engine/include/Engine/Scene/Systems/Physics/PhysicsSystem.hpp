/// @file    PhysicsSystem.hpp
/// @brief   Scene と physics::World の同期 System。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note RigidBodyComponent から World へ入力し、シミュレーション後の結果を Transform へ戻す。
/// @note 固定ステップは SystemScheduler::PhaseConfig で制御する。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"
#include <Engine/Scene/Physics/SpatialDebugSnapshot.hpp>
#include <Physics/World/BodyHandle.hpp>

namespace fbzz::scene {

/// @brief Scene と physics::World の同期 System。
class PhysicsSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "PhysicsSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Physics; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @note ctx.fixedDt を使う。固定ステップループは SystemScheduler::RunPhase が担う。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;

    /// @note スレッドセーフ。実際に変更があれば直前の公開データを退役させ、更新版を進める。
    /// @return 現在の要求版。要求内容が同じなら版を保持する。
    FBZZ_ENGINE_API static uint64_t SetSpatialDebugRequest(const PhysicsSpatialDebugRequest& request);
    /// @note スレッドセーフ。採取を停止し、処理中の公開結果も直ちに拒否する。
    FBZZ_ENGINE_API static void InvalidateSpatialDebugSnapshot();
    /// @return このシーンの現在版に対する不変値。無効時やステップ待ちなら null。
    [[nodiscard]] FBZZ_ENGINE_API static std::shared_ptr<const PhysicsSpatialDebugSnapshot>
        GetSpatialDebugSnapshot(uint64_t sceneGeneration);

private:
    /// @brief 流れの場を配る physics::FlowVolume の枠。
    /// @note コンポーネントではなく System が持つ理由: 場はシーン全体に 1 つで、
    /// @note どの GameObject にも属さない (WaterComponent::volumeHandle は水面 1 枚ごと)。
    physics::VolumeHandle m_flowVolumeHandle; ///< 流れの場の枠。Scene 全体で 1 つ。
};

}
