/// @file    TextureStagingThread.cpp
/// @brief   テクスチャの下準備を 1 件ずつ実行する専用スレッド。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#include "TextureStagingThread.hpp"

#include <Core/Logger/Logger.hpp>

#include <utility>

namespace fbzz::renderer {

void TextureStagingThread::Push(std::function<void()> work)
{
    {
        const std::lock_guard lock(m_mutex);
        m_works.push_back(std::move(work));
        // 画像を流し込まない構成でスレッドを作らないよう、最初の仕事まで起動を遅らせる。
        if (!m_worker.joinable()) {
            m_worker = std::jthread([this](const std::stop_token& stop) { Run(stop); });
        }
    }
    m_changed.notify_all();
}

void TextureStagingThread::Drain()
{
    // 捨てる仕事が握っている物は、ロックを放してから手放す。
    std::deque<std::function<void()>> dropped;
    std::unique_lock lock(m_mutex);
    dropped.swap(m_works);
    m_changed.wait(lock, [this] { return !m_busy; });
    lock.unlock();
}

void TextureStagingThread::Run(const std::stop_token& stop)
{
    while (true) {
        std::function<void()> work;
        {
            // 前の仕事は、ここへ戻る前に壊れている。Drain は、仕事が握っていた物まで手放された後に戻る。
            std::unique_lock lock(m_mutex);
            m_busy = false;
            m_changed.notify_all();
            // stop を渡す版は、jthread の停止要求でも起きる。
            /// @see https://en.cppreference.com/w/cpp/thread/condition_variable_any/wait std::condition_variable_any::wait
            if (!m_changed.wait(lock, stop, [this] { return !m_works.empty(); }) || stop.stop_requested()) {
                return;
            }
            work = std::move(m_works.front());
            m_works.pop_front();
            m_busy = true;
        }
        // jthread の本体から例外が漏れると、プロセスごと終わる。メモリ不足などは、その 1 件の下準備だけを諦める。
        try {
            work();
        } catch (...) {
            FBZZ_LOG_ERROR("TextureStagingThread: preparing a texture threw an exception");
        }
    }
}

} // namespace fbzz::renderer
