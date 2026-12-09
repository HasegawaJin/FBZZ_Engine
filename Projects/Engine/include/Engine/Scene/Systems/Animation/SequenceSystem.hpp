/// @file    SequenceSystem.hpp
/// @brief   .sequence を時刻で評価し、複数の GameObject を 1 本の時間軸へ載せる
/// @author  Hasegawa Jin
/// @date    2026-08-26
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Scheduler/ISystem.hpp>

namespace fbzz::scene {

/// @note Phase::LateScript: Transform (TransformLateUpdate) も Animator の Slot も VFX も Audio
/// @note も同じフレームで拾える。Phase::LateUpdate だと TransformLateUpdate より後ろになり、
/// @note ワールド行列が 1 フレーム古いまま描画される。
/// @note RunMode::Always: エディタ停止中もスクラブできるようにする。シミュレーション中でない
/// @note ときは editorScrubTime が指定された Player だけを評価する。
class SequenceSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name() const override { return "SequenceSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase   GetPhase()   const override { return Phase::LateScript; }
    /// @brief 実行モードを返す。
    RunMode GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess GetAccess() const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints   GetOrder()  const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
