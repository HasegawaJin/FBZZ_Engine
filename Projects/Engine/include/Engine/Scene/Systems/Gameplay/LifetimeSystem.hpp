/// @file    LifetimeSystem.hpp
/// @brief   LifetimeComponent を持つ GO の残り寿命を毎フレーム減算し、。
/// @author  Hasegawa Jin
/// @date    2026-06-10

/// @note 0 以下になったら DestroyQueue に積む。
/// @note FlushDestroyQueueSystem が実際の削除を行う。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @brief LifetimeComponent を持つ GO の残り寿命を毎フレーム減算し。
class LifetimeSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "LifetimeSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Cleanup; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

/// @note Scene::FlushDestroyQueue() を ISystem として包む。
/// @note ComponentAccess は Unrestricted — 任意の Component を持つ GO が破棄されうるため。
class FlushDestroyQueueSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "FlushDestroyQueueSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Cleanup; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    ComponentAccess  GetAccess()  const override { return ComponentAccess{}.Unrestricted(); }
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
