/// @file    XAudio2PassGate.hpp
/// @brief   音声スレッドの進行中の処理が終わるまで、ゲーム側のスレッドを待たせる。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#pragma once
#include <xaudio2.h>
#include <atomic>
#include <cstdint>

namespace fbzz::audio {
/// @brief XAudio2 の処理 1 回分 (約 10 ms ごと) の始まりと終わりを数え、処理の合間を知らせる。
/// @note 登録した IXAudio2 より長く生かすこと。
class XAudio2PassGate final : public IXAudio2EngineCallback {
public:
    /// @brief 進行中の処理があれば、終わるまで待つ。無ければすぐ戻る。
    /// @pre 音声スレッドのコールバックから呼ばない。自分の終わりを待つことになり、戻らない。
    /// @note 先に Stop した voice は、戻った時点で処理されておらず、次の処理でも読まれない。
    void WaitForRunningPass() const
    {
        // 呼ばれるスレッド: voice を操作するゲーム側のスレッド。音声スレッドとは m_passEdges だけを共有する。
        // メモリオーダーは既定の seq_cst。「Stop の書き込み → ここの読み取り」と「処理の始まりの書き込み → voice の状態の読み取り」が入れ替わると、
        // 双方が相手を見落とし、処理中の voice を止まったものとして扱ってしまう。
        // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
        const uint64_t observed = m_passEdges.load();
        if (!IsRunning(observed)) {
            return;
        }

        // 数が変われば、見ていた処理は終わっている。wait は値を見直してから戻るので、偽の起床 (通知が無いのに待機から戻ること) は起きない。
        m_passEdges.wait(observed);
    }

    /// @name 音声スレッドから呼ばれる通知
    /// @note リアルタイムの処理の中なので、数を進めて起こすだけにする。
    /// @{
    void STDMETHODCALLTYPE OnProcessingPassStart() override
    {
        const uint64_t edges = m_passEdges.load();
        Publish(IsRunning(edges) ? edges + 2 : edges + 1);
    }
    void STDMETHODCALLTYPE OnProcessingPassEnd() override { FinishRunningPass(); }
    /// @note 処理の途中で失敗すると OnProcessingPassEnd は呼ばれない。ここで終わりとして扱い、待つ側を残さない。
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) override { FinishRunningPass(); }
    /// @}

private:
    /// @note 数は始まりと終わりで 1 ずつ進むので、奇数なら処理中。
    [[nodiscard]] static bool IsRunning(uint64_t edges) { return (edges & 1) != 0; }

    void FinishRunningPass()
    {
        const uint64_t edges = m_passEdges.load();
        if (IsRunning(edges)) {
            Publish(edges + 1);
        }
    }

    void Publish(uint64_t edges)
    {
        // 書くのは音声スレッドだけなので、読んでから書くまでに値は変わらない。待つ側がいなければ、通知は何もせずに戻る。
        m_passEdges.store(edges);
        m_passEdges.notify_all();
    }

    std::atomic<uint64_t> m_passEdges{0}; ///< 処理の始まりと終わりを数えた値。奇数なら処理中。
};
}
