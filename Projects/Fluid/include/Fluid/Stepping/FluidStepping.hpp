/// @file    FluidStepping.hpp
/// @brief   .fluid を解く刻みの正本 — コマ間隔・substeps・warmup のコマ数
/// @author  Hasegawa Jin
/// @date    2026-09-14
/// @note 刻み方を 1 か所に集める理由: 2D の焼き・プレビュー・GPU で warmup の進め方が食い違うと、プレビューで見た絵と焼いた絵が別のシミュレーションになる。
/// @note substeps は既定 2・プリセットは 3〜4 なので、warmup を substeps なしの 1 刻みで進めると差が大きい。刻みはここだけが決め、4 つのソルバー経路が必ず通る。
/// @note 決め事: **warmup も «普通のコマ» として解く**。端数は切り上げてコマ数に丸める。
/// @note こうすると「焼きの第 n コマ」= 「warmupFrames + n コマ進めた状態」で、どの経路でも一致する。
#pragma once
#include <Fluid/Api.hpp>

#include <Fluid/Recipe/FluidRecipe.hpp>

namespace fbzz::fluid {

/// @brief 1 本のレシピを解く刻み。
struct FluidStepPlan {
    static constexpr float DEFAULT_FRAMES_PER_SECOND = 24.0f; ///< レシピから計算する前の既定のコマ数 [コマ/秒]。
    float frameDt = 1.0f / DEFAULT_FRAMES_PER_SECOND; ///< コマ間隔 [秒] (= duration ÷ コマ数)。
    int substeps = 2; ///< 1 コマを何回に分けて解くか。
    int warmupFrames = 0; ///< 焼き始めの前に進めるコマ数 (= ceil(warmup ÷ frameDt))。
    int frameCount = 1; ///< 焼くコマ数 (columns × rows)。
    int loopOverlap = 0; ///< ループのために末尾へ余分に解くコマ数 (ループしなければ 0)。

    /// @return 1 サブステップの刻み [秒] (= frameDt ÷ substeps)。
    [[nodiscard]] float StepDt() const { return frameDt / static_cast<float>(substeps); }
    /// @brief 焼き始めから frame コマ目の時刻 [秒]。
    /// @param[in] frame コマ番号。0 が焼き始め。
    /// @return 焼き始めからの時刻 [秒] (= frame × frameDt)。
    [[nodiscard]] float TimeOfFrame(int frame) const { return static_cast<float>(frame) * frameDt; }
    /// @brief 秒をコマ番号へ吸着させる ([0, frameCount + loopOverlap - 1] に収める)。
    /// @param[in] seconds 焼き始めからの時刻 [秒]。
    /// @return 吸着したコマ番号。
    /// @note プレビューの time 指定はここを通し、コマ境界に乗らない «どのコマでもない状態» を作らない。
    [[nodiscard]] FBZZ_FLUID_API int FrameOfTime(float seconds) const;
};

/// @brief output の値域を揃える。焼き・プレビュー・3D が別々にクランプすると、境目の値で刻みがずれる。
/// @param[in,out] output 値域へ丸める出力設定。
FBZZ_FLUID_API void NormalizeFluidOutput(FluidOutputSettings& output);

/// @brief 2D / 3D 共通のループ重ねコマ数。0 はクロスフェードしない。
/// @param[in] frameCount 焼くコマ数。
/// @param[in] loop ループするなら true。
/// @param[in] blendFraction 全コマ数に対する重ねの割合。[0, 0.5] に丸める。
/// @return 重ねるコマ数。0 または 1 以上 frameCount / 2 以下。
[[nodiscard]] FBZZ_FLUID_API int FluidLoopOverlapFrames(int frameCount, bool loop, float blendFraction);

/// @brief 続きのコマから元の先頭へ戻す重み。混合区間の両端で重みの傾きを 0 にする。
/// @param[in] index 重なり区間の先頭からのコマ番号。
/// @param[in] overlap 重ねるコマ数。0 以下なら重みは常に 1。
/// @return 元の先頭へ戻す重み [0,1]。
[[nodiscard]] FBZZ_FLUID_API float FluidLoopKeepWeight(int index, int overlap);

/// @brief warmup [秒] を «コマ数» へ切り上げる。コマ間隔をレシピから導かない経路 (3D の焼き設定) も使う。
/// @param[in] warmupSeconds 焼き始めの前に進める時間 [秒]。
/// @param[in] frameDt コマ間隔 [秒]。0 以下なら 0 コマ。
/// @return 切り上げたコマ数。
/// @note ここを通し、warmup の長さが経路ごとに 1 コマずれるのを防ぐ。ちょうど割り切れる値で 1 コマ余分に数えないよう、1e-4 コマを引いてから切り上げる。
[[nodiscard]] FBZZ_FLUID_API int FluidWarmupFrames(float warmupSeconds, float frameDt);

/// @brief レシピから刻みを組む (recipe は書き換えない)。
/// @param[in] recipe 出力設定を読むレシピ。
/// @return 正規化した出力設定から組んだ刻み。
[[nodiscard]] FBZZ_FLUID_API FluidStepPlan MakeFluidStepPlan(const FluidRecipe& recipe);

/// @brief 同じ刻みで指定したコマ数だけ進める。
/// @param[in] plan コマ間隔とサブステップ数を指定する。
/// @param[in] frames 進めるコマ数。0 以下なら advanceStep を呼ばない。
/// @param[in,out] advanceStep 1 サブステップ分の秒数を受け取り、処理を続けられない場合は false を返す。
/// @return 全サブステップが完了すれば true。false の場合は完了した分の状態更新が残る。
template <class AdvanceStep>
[[nodiscard]] bool TryAdvanceFluidFrames(const FluidStepPlan& plan, int frames, AdvanceStep&& advanceStep)
{
    const float stepDt = plan.StepDt();
    for (int frame = 0; frame < frames; ++frame) {
        for (int step = 0; step < plan.substeps; ++step) {
            if (!advanceStep(stepDt)) {
                return false;
            }
        }
    }
    return true;
}

/// @brief ソルバーを指定したコマ数だけ進める。
/// @tparam Solver Advance(float) を持つソルバー。
/// @param[in,out] solver 進めるソルバー。
/// @param[in] plan コマ間隔とサブステップ数。
/// @param[in] frames 進めるコマ数。
template <class Solver>
void AdvanceFluidFrames(Solver& solver, const FluidStepPlan& plan, int frames)
{
    static_cast<void>(TryAdvanceFluidFrames(plan, frames, [&solver](float stepDt) {
        solver.Advance(stepDt);
        return true;
    }));
}

/// @brief ソルバーを 1 コマ進める。
/// @tparam Solver Advance(float) を持つソルバー。
/// @param[in,out] solver 進めるソルバー。
/// @param[in] plan コマ間隔とサブステップ数。
template <class Solver>
void AdvanceFluidFrame(Solver& solver, const FluidStepPlan& plan)
{
    AdvanceFluidFrames(solver, plan, 1);
}

/// @brief Reset 直後の場を «焼き始め» の状態まで進める。
/// @tparam Solver Advance(float) を持つソルバー。
/// @param[in,out] solver 進めるソルバー。
/// @param[in] plan warmupFrames を読む刻み。
template <class Solver>
void AdvanceFluidWarmup(Solver& solver, const FluidStepPlan& plan)
{
    AdvanceFluidFrames(solver, plan, plan.warmupFrames);
}

} // namespace fbzz::fluid
