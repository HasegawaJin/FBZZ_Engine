/// @file    TextureCompressionQueue.cpp
/// @brief   専用スレッドでのブロック圧縮とキャッシュの書き出し。
/// @author  Hasegawa Jin
/// @date    2026-12-19
#include "TextureCompressionQueue.hpp"

#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <utility>

namespace fbzz::asset {

void TextureCompressionQueue::Request(TextureCompressionRequest request)
{
    // 呼ばれるスレッド: テクスチャを展開している TaskSystem のワーカー (複数が同時に呼ぶことがある)。
    // 依頼は move で渡す。積んだ後に触るのは作業スレッドだけ。
    // 最大辺は世代に含まれないので別に足す。足さないと、最大辺を変えた後の依頼を「受け付け済み」とみなして捨ててしまう。
    const std::string identity = request.cachePath + '|' + std::to_string(request.sourceStamp)
        + '|' + std::to_string(request.settings.maxSize);
    {
        // 2 つのワーカーが同時に積むと deque と集合が壊れるので、受け付けの判定から追加までを 1 つのロックで囲む。
        const std::lock_guard lock(m_mutex);
        if (!m_accepted.insert(identity).second) {
            return;
        }
        m_requests.push_back(std::move(request));

        // 圧縮を使わないプロジェクトでスレッドを作らないよう、最初の依頼まで起動を遅らせる。
        if (!m_worker.joinable()) {
            m_worker = std::jthread([this](std::stop_token stop) { Run(std::move(stop)); });
        }
    }
    m_wake.notify_one();
}

void TextureCompressionQueue::Run(std::stop_token stop)
{
    // 呼ばれるスレッド: m_worker の 1 本だけ。共有するのは m_requests で、圧縮中はロックを持たない。
    // 描画や読み込みの邪魔をしないよう、ほかのスレッドが休んでいる間に進める優先度へ下げる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadpriority SetThreadPriority
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_LOWEST);

    // 1 枚の中のブロックは手分けして変換できる。ゲームが使う分を残すため、コアの 4 分の 1 までにする。
    // hardware_concurrency は数を調べられないと 0 を返すので、その場合も 1 本で進める。
    const std::uint32_t threadCount = (std::max)(1u, std::thread::hardware_concurrency() / 4);

    while (true) {
        TextureCompressionRequest request;
        {
            // Request の通知で起きる。述語を渡すので、通知が無いのに起きても (偽の起床) 依頼が無ければ待ち直す。
            // stop を渡す版は、jthread の停止要求でも起きて false を返す。
            /// @see https://en.cppreference.com/w/cpp/thread/condition_variable_any/wait std::condition_variable_any::wait
            std::unique_lock lock(m_mutex);
            if (!m_wake.wait(lock, stop, [this] { return !m_requests.empty(); }) || stop.stop_requested()) {
                return;
            }
            request = std::move(m_requests.front());
            m_requests.pop_front();
        }

        // jthread の本体から例外が漏れるとプロセスごと終わる。大きな画像でのメモリ不足などは、その画像の圧縮だけを諦める。
        bool succeeded = false;
        std::string error;
        try {
            succeeded = texturecache::Bake(request.sourcePath, request.cachePath, request.sourceStamp,
                                           request.settings, threadCount, stop, error);
        } catch (...) {
            error = "Compression threw an exception";
        }
        if (stop.stop_requested()) {
            return;
        }

        // 失敗しても画面には無圧縮の画像が出ている。次の起動でまた試す。
        if (succeeded) {
            FBZZ_LOG_INFO("TextureCompressionQueue: compressed '%s'", request.sourcePath.c_str());
        }
        else {
            FBZZ_LOG_WARN("TextureCompressionQueue: '%s' stays uncompressed: %s",
                          request.sourcePath.c_str(), error.c_str());
        }
    }
}

} // namespace fbzz::asset
