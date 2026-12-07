/// @file    DX12PixEventStack.hpp
/// @brief   コマンドリストの Reset に成功したときに再開できる PIX スコープのスタック。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

/// @note 記録関数へ開始か終了か、色、名前を渡す。失効したトークンで新しい記録を閉じることはできない。
/// @note Suspend はコマンドリストの GPU イベントと、SDK が暗黙に開いた CPU イベントを対応する順序で閉じる。
/// @see https://devblogs.microsoft.com/pix/winpixeventruntime/ CPU events implicit in GPU event overloads.
class DX12PixEventStack final {
public:
    template<class Emit>
    void Resume(Emit&& emit)
    {
        if (m_recording) {
            return;
        }
        m_recording = true;
        for (const auto& event : m_events) {
            emit(true, event.color, event.name);
        }
    }

    template<class Emit>
    void Suspend(Emit&& emit)
    {
        if (!m_recording) {
            return;
        }
        for (auto i = m_events.size(); i != 0; --i) {
            emit(false, m_events[i - 1].color, m_events[i - 1].name);
        }
        m_recording = false;
    }

    template<class Emit>
    void Discard(Emit&& emit)
    {
        Suspend(emit);
        m_events.clear();
    }

    template<class Emit>
    [[nodiscard]] uint64_t Begin(std::string_view name, uint64_t color, Emit&& emit)
    {
        if (!m_recording || m_nextToken == 0) {
            return 0;
        }
        const uint64_t token = m_nextToken++;
        m_events.push_back({std::string(name), color, token});
        emit(true, color, m_events.back().name);
        return token;
    }

    /// @return 順序違い、退役済み、または存在しないトークンでは false。残りのスタックは変更しない。
    template<class Emit>
    bool End(uint64_t token, Emit&& emit)
    {
        if (token == 0 || m_events.empty() || m_events.back().token != token) {
            return false;
        }
        if (m_recording) {
            emit(false, m_events.back().color, m_events.back().name);
        }
        m_events.pop_back();
        return true;
    }

    [[nodiscard]] bool IsRecording() const { return m_recording; }
    [[nodiscard]] std::size_t GetDepth() const { return m_events.size(); }

private:
    struct Event {
        std::string name; ///< リスト分割後の再記録にも使う PIX イベント名。
        uint64_t color = 0; ///< PIX へ渡すイベント色。
        uint64_t token = 0; ///< 終了要求がスタック先頭のイベントを参照するか確認する識別子。
    };
    std::vector<Event> m_events; ///< 論理的に開始中のイベント。末尾が最も内側。
    uint64_t m_nextToken = 1; ///< 次の開始要求に割り当てる識別子。0 まで周回したら新規割り当てを停止する。
    bool m_recording = false; ///< リストを記録中で、GPU イベントを実際に開閉できるかどうか。
};

} // namespace fbzz::renderer
