/// @file    PipelineCompileWorkers.hpp
/// @brief   PSO の作成を描画スレッドの外で並列に行うワーカー。
/// @author  Hasegawa Jin
/// @date    2026-12-10
///
/// @note ID3D12Device の作成関数は複数スレッドから同時に呼べるので、鍵ごとの作成を独立したジョブとして流す。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/design-philosophy-of-command-queues-and-command-lists Free-threaded device
#pragma once
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fbzz::renderer {

/// @brief 固定本数のスレッドでジョブを順に実行する。停止時は積まれたジョブを最後まで実行してから終わる。
/// @note 予約した PSO を作らずに捨てると Acquire が待ち続けるので、停止でジョブを捨てない。
/// @note 列は 2 本ある。Enqueue (これから描く PSO) を先に、EnqueueBackground (起動時にファイルから読んだ PSO) を後に取る。
/// @note 描画スレッドが待つのは前者だけなので、大量の後者が積まれていても描画の待ちは延びない。
/// @note 後者は 1 本目のワーカーだけが取る。起動直後に数百件を全ワーカーで作ると、メインスレッドや描画スレッドと CPU を取り合うため。
class PipelineCompileWorkers {
public:
    PipelineCompileWorkers() = default;
    PipelineCompileWorkers(const PipelineCompileWorkers&) = delete;
    PipelineCompileWorkers& operator=(const PipelineCompileWorkers&) = delete;
    ~PipelineCompileWorkers() { Stop(); }

    /// @brief ワーカーを起動する。起動済みなら何もしない。
    /// @param[in] count スレッド数。0 ならジョブは Enqueue を呼んだスレッドでその場で実行する。
    void Start(uint32_t count)
    {
        std::lock_guard lock(m_mutex);
        if (!m_threads.empty()) {
            return;
        }
        m_stopping = false;
        for (uint32_t index = 0; index < count; ++index) {
            m_threads.emplace_back([this, index] { Run(index == 0); });
        }
    }

    /// @brief 積まれたジョブを最後まで実行してから、ワーカーを止めて合流する。
    void Stop()
    {
        std::vector<std::thread> threads;
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
            threads.swap(m_threads);
        }
        m_wake.notify_all();
        for (auto& thread : threads) {
            thread.join();
        }
    }

    /// @brief ジョブを積む。ワーカーが無ければその場で実行する。
    /// @param[in] job 実行する処理。例外を投げないこと。
    void Enqueue(std::function<void()> job)
    {
        {
            std::lock_guard lock(m_mutex);
            if (!m_threads.empty()) {
                m_jobs.push_back(std::move(job));
                m_wake.notify_one();
                return;
            }
        }
        job();
    }

    /// @brief 急がないジョブを積む。Enqueue のジョブが残っていない間にだけ実行する。ワーカーが無ければその場で実行する。
    /// @param[in] job 実行する処理。例外を投げないこと。描画スレッドが待つ鍵の予約は、ジョブの中で (実行が始まってから) 行うこと。
    void EnqueueBackground(std::function<void()> job)
    {
        {
            std::lock_guard lock(m_mutex);
            if (!m_threads.empty()) {
                m_background.push_back(std::move(job));
                // 取れるのは 1 本目だけなので、1 本だけ起こすと別のワーカーが起きて取り逃がすことがある。
                m_wake.notify_all();
                return;
            }
        }
        job();
    }

    /// @brief 既定のスレッド数。描画スレッドと生産側スレッドの分を残し、1 以上 4 以下にする。
    [[nodiscard]] static uint32_t DefaultThreadCount()
    {
        const uint32_t hardware = std::thread::hardware_concurrency();
        return std::clamp<uint32_t>(hardware > 2u ? hardware - 2u : 1u, 1u, 4u);
    }

private:
    /// @brief ワーカー 1 本の本体。停止の合図があっても、積まれたジョブが残る間は実行を続ける。
    /// @param[in] takesBackground 急がない列も取るか。1 本目のワーカーだけが取る。
    void Run(bool takesBackground)
    {
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait(lock, [this, takesBackground] {
                    return m_stopping || !m_jobs.empty() || (takesBackground && !m_background.empty());
                });
                auto& queue = (m_jobs.empty() && takesBackground) ? m_background : m_jobs;
                if (queue.empty()) {
                    return;
                }
                job = std::move(queue.front());
                queue.pop_front();
            }
            job();
        }
    }

    std::mutex m_mutex; ///< ジョブの列と停止の合図を守る。
    std::condition_variable m_wake; ///< ジョブが積まれたか停止したときに起こす。
    std::deque<std::function<void()>> m_jobs; ///< 実行待ちのジョブ。
    std::deque<std::function<void()>> m_background; ///< m_jobs が空のときだけ実行する、急がないジョブ。
    std::vector<std::thread> m_threads; ///< ワーカー。
    bool m_stopping = false; ///< 停止の合図。
};

} // namespace fbzz::renderer
