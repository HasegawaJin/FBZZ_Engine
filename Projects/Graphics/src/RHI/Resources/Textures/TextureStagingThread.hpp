/// @file    TextureStagingThread.hpp
/// @brief   テクスチャの下準備 (GPU メモリの確保と画素のコピー) を、ゲームと描画のスレッドの外で進める。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>

namespace fbzz::renderer {

/// @brief 預かった仕事を、専用のスレッド 1 本で、預かった順に実行する。
/// @note 大きな画像の確保は、OS が GPU メモリを用意するのを 10 ms 以上待つことがある。待っても画面が止まらない場所で行う。
/// @note 破棄すると、始めていない仕事を捨て、実行中の仕事を待つ。
/// @see Docs/design/asset-streaming.md «GPU 転送と公開»
class TextureStagingThread final {
public:
    /// @brief 仕事を積んで戻る。最初の 1 件でスレッドを起こす。
    /// @param[in] work 実行する仕事。終わるとすぐに壊すので、握っていた物もそのときに手放す。
    void Push(std::function<void()> work);
    /// @brief 始めていない仕事を捨て、実行中の仕事が終わるまで待つ。仕事が借りている物を片付ける前に呼ぶ。
    void Drain();

private:
    void Run(const std::stop_token& stop);

    std::mutex m_mutex; ///< m_works、m_busy、m_worker の起動を守る。
    std::condition_variable_any m_changed; ///< 仕事の追加で作業スレッドを、仕事の終わりで Drain を起こす。
    std::deque<std::function<void()>> m_works; ///< 始めていない仕事。古い順に実行する。
    bool m_busy = false; ///< 作業スレッドが、取り出した仕事をまだ持っているか。
    std::jthread m_worker; ///< 最初の仕事で起動する。ほかのメンバーより先に止まるよう最後に置く。
};

} // namespace fbzz::renderer
