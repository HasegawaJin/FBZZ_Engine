/// @file    SplashHandoff.hpp
/// @brief   通常描画の提出結果から起動表示の遷移を決める。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/RHI/IRenderFrameControl.hpp>
#include <chrono>
#include <cstddef>

namespace fbzz::core::splash_detail {
enum class Handoff { WAIT, REVEAL_BEHIND, FADE, FAIL };

/// @brief タイトルの描画に必要な画像を待つ。転送が進まない場合も起動画面に閉じ込めない。
class TextureWait {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto STALL_LIMIT = std::chrono::seconds(30);

    /// @brief 未公開の画像が減るごとに、転送の停止を判定する起点を更新する。
    [[nodiscard]] bool Update(std::size_t pending, Clock::time_point now)
    {
        if (pending == 0 || m_stalled) {
            m_remaining = 0;
            return false;
        }

        if (m_remaining == 0 || pending < m_remaining) {
            m_lastProgress = now;
            m_remaining = pending;
        }
        if (now - m_lastProgress >= STALL_LIMIT) {
            m_stalled = true;
            m_remaining = 0;
            return false;
        }
        return true;
    }

    [[nodiscard]] bool Waiting() const { return m_remaining != 0; }
    [[nodiscard]] bool Stalled() const { return m_stalled; }

private:
    std::size_t m_remaining = 0; ///< 待機中に記録した未公開の画像の最少件数。待機外は 0。
    Clock::time_point m_lastProgress{}; ///< 待機開始または最少件数を更新した時刻。
    bool m_stalled = false; ///< 転送の停止を検知し、今回の起動では再び待たない。
};

/// @brief 遮蔽された場合は窓だけを先に表示し、次の実提出まで起動表示を保持する。
[[nodiscard]] constexpr Handoff DecideHandoff(renderer::PresentStatus status, bool waitingForTextures = false)
{
    switch (status) {
    case renderer::PresentStatus::PRESENTED:
        return waitingForTextures ? Handoff::WAIT : Handoff::FADE;
    case renderer::PresentStatus::OCCLUDED:
        return Handoff::REVEAL_BEHIND;
    case renderer::PresentStatus::FAILED:
        return Handoff::FAIL;
    default:
        return Handoff::WAIT;
    }
}
} // namespace fbzz::core::splash_detail
