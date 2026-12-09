/// @file    AnimatorSystem.hpp
/// @brief   スケルタルアニメーションのサンプリングと GPU 転送。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"

namespace fbzz::scene {

/// @brief AnimationClip を評価し、ボーン姿勢と SkinnedMeshRenderer 用の骨行列を更新する。
/// @note 頂点の変形は行わない。GPU スキニングは SkinningComputePass が boneMatrices を読んで行う。
class AnimatorSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "AnimatorSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateUpdate; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::Always; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @note ctx.resources が nullptr のときは何もしない (定数バッファを作れないため)。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

} // namespace fbzz::scene
