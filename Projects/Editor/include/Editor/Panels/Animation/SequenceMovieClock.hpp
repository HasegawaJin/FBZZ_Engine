/// @file    SequenceMovieClock.hpp
/// @brief   保存済みの映像フレーム数から次の撮影時刻を求める。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#pragma once
#include <cstdint>

namespace fbzz::editor {

/// @brief 連番の添字を使う固定刻みの時計。呼び出し側が範囲と FPS を検証する。
struct SequenceMovieClock {
    uint32_t firstFrame = 0; ///< シーケンスの開始時刻を指定するフレーム番号。
    uint32_t frameCount = 0; ///< 保存対象のフレーム数。
    uint32_t fps = 60; ///< 1 秒あたりに出力するフレーム数。
    uint32_t samples = 1; ///< 1 フレームの保存に必要な画素あたりのサンプル数。
    uint32_t savedFrames = 0; ///< 保存を完了した連番画像の枚数。

    [[nodiscard]] double TimeSeconds() const { return (static_cast<double>(firstFrame) + savedFrames) / fps; }
    [[nodiscard]] bool IsFinished() const { return savedFrames >= frameCount; }
    [[nodiscard]] bool FrameReady(uint32_t committedSamples) const { return !IsFinished() && committedSamples == samples; }
    void FrameSaved()
    {
        if (!IsFinished()) {
            ++savedFrames;
        }
    }
};

} // namespace fbzz::editor
