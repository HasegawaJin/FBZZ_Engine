/// @file    ScriptSystem.hpp
/// @brief   GameObject に付いたユーザースクリプトの実行 System。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note Start / Update などのライフサイクルを Scene 全体に対して進める。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @note RunMode::Always: ExecuteAlways の Script は編集中も回す。System 単位で SimOnly
/// @note にすると「編集中実行の Script が居るか」を ShouldRun で毎フレーム走査することになる
/// @note ため、選別は Script 単位で Update 内に置く。
class ScriptSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "ScriptSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Script; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    ComponentAccess  GetAccess()  const override { return ComponentAccess{}.Unrestricted(); }
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

/// @note 固定ステップでスクリプトの OnFixedUpdate() を回す。
/// @note Phase::Physics に置く: SystemScheduler の固定ステップ (アキュムレータ) の対象は
/// @note ここだけで、1 フレームに 0〜N 回実行される。PhysicsSystem より前に走らせることで
/// @note スクリプトが加えた力が同じステップで積分される。
/// @note ExecuteAlways でも編集中は回さない: PhysicsSystem が SimOnly のため、
/// @note 積分する相手が居ず「効かない AddForce」が積み上がるだけになる。
class FixedScriptSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "FixedScriptSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::Physics; }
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

/// @note Physics 後に実行するスクリプト更新。カメラ追従など物理適用後の位置を必要とする処理に使う。
class LateScriptSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "LateScriptSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateScript; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    ComponentAccess  GetAccess()  const override { return ComponentAccess{}.Unrestricted(); }
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
