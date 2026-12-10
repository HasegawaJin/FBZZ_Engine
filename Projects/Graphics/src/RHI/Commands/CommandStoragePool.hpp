/// @file    CommandStoragePool.hpp
/// @brief   送信済みコマンド列の容量を再利用する置き場と、コマンド列の型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <array>
#include <cassert>
#include <cstddef>
#include "RenderCommand.hpp"
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 描画スレッドで順に実行する未送信のコマンド列。
using CommandList = std::vector<RenderCommand>;

/// @brief 送信済みコマンド列の容量を再利用する置き場。
/// @note Producer は idle 待ちまたは submission reservation 後だけ取得する。worker は完了通知前に返却し、RenderThread の既存 mutex で同期する。
/// @note スレッド親和性: 自身は排他を持たない。生産側が Acquire し、描画スレッドが Recycle する。両者の順序は RenderThread の完了通知が保証する。
class CommandStoragePool final {
public:
    /// @brief 大きな命令を置くブロックの置き場。命令の寿命が尽きるまで、この置き場を壊さない。
    CommandBlockPool& Blocks() { return m_blocks; }
    CommandList Acquire()
    {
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
    std::array<CommandList, 3> m_recycled; ///< 再利用する空のコマンド列。容量の大きい順に貸し出す。
};

} // namespace fbzz::renderer
