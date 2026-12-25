/// @file    CommandStoragePool.hpp
/// @brief   送信済みコマンド列の容量を再利用する置き場と、コマンド列の型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <array>
#include <cassert>
#include <cstddef>
#include <mutex>
#include "RenderCommand.hpp"
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 描画スレッドで順に実行する未送信のコマンド列。
using CommandList = std::vector<RenderCommand>;

/// @brief 送信済みコマンド列の容量を再利用する置き場。
/// @note スレッド親和性: 生産側が Acquire し、描画スレッドが Recycle する。フレームの続きを並べるときは、描画スレッドが前のパケットを片付けている間に生産側が借りるので、m_mutex が一覧を守る。
/// @note 錠は一覧の出し入れの間だけ取る。配列の中身は、借りた側か返す側のどちらか一方だけが触る。
class CommandStoragePool final {
public:
    /// @brief 大きな命令を置くブロックの置き場。命令の寿命が尽きるまで、この置き場を壊さない。
    CommandBlockPool& Blocks() { return m_blocks; }
    CommandList Acquire()
    {
        std::lock_guard lock(m_mutex);
        size_t selected = 0;
        for (size_t index = 1; index < m_recycled.size(); ++index) {
            if (m_recycled[index].capacity() > m_recycled[selected].capacity()) {
                selected = index;
            }
        }
        return std::move(m_recycled[selected]);
    }
    /// @pre Capture の破棄が完了した空配列だけを渡す。
    void Recycle(CommandList&& commands)
    {
        assert(commands.empty());
        if (commands.capacity() == 0 || commands.capacity() > MAX_COMMANDS) {
            return;
        }
        std::lock_guard lock(m_mutex);
        size_t selected = 0;
        for (size_t index = 1; index < m_recycled.size(); ++index) {
            if (m_recycled[index].capacity() < m_recycled[selected].capacity()) {
                selected = index;
            }
        }
        if (commands.capacity() > m_recycled[selected].capacity()) {
            m_recycled[selected] = std::move(commands);
        }
    }
private:
    static constexpr size_t MAX_COMMANDS = 16384;  ///< プールが保持できるコマンドの上限。
    CommandBlockPool m_blocks; ///< 大きな命令のブロックの置き場。生産側が借り、描画スレッドが返す。
    std::mutex m_mutex; ///< m_recycled を守る。生産側スレッドと描画スレッドの両方が触る。
    std::array<CommandList, 3> m_recycled; ///< 再利用する空のコマンド列。容量の大きい順に貸し出す。
};

} // namespace fbzz::renderer
