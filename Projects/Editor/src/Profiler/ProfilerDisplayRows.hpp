/// @file    ProfilerDisplayRows.hpp
/// @brief   記録した標本を変えずに行う、表示用の保持数の上限と、間引いた並べ替え。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::detail {

/// @note Row は文字列を自分で持ち、安定したキーを持ち、文字列の動的な確保量を DynamicBytes() で返す。
/// @note 保持期間は選択したアプリケーションフレームで数えるので、一時停止や固定では保持期間が進まず、観測も捏造しない。
template<class Row>
class ProfilerDisplayRows {
public:
    static constexpr uint64_t RETAIN_FRAMES = 120; ///< 行を保持するフレーム数。最後に見えてからこの数を超えて見えない行を捨てる。
    struct Entry {
        Row value; ///< 保持している行の値。
        uint64_t lastSeenFrame = 0; ///< 最後に入力に含まれていたフレームの通し番号。
        bool present = false; ///< 今回の入力に含まれているか。
    };

    /// @brief 保持する上限を決めて作る。
    /// @param[in] maxRows 保持する行数の上限。
    /// @param[in] maxBytes 保持するバイト数の上限。
    explicit ProfilerDisplayRows(size_t maxRows = 2048, size_t maxBytes = 2 * 1024 * 1024)
        : m_maxRows(maxRows), m_maxBytes(maxBytes) {}

    /// @brief 保持した行と文脈を全て捨てる。ウィジェットの同一性も失うので世代を進める。
    void Clear()
    {
        m_rows.clear();
        m_session = 0;
        m_serial = 0;
        m_context.clear();
        m_initialized = false;
        m_limited = false;
        ++m_generation;
    }

    /// @brief 入力の行を取り込み、キーで同一性を保ったまま値を更新する。
    /// @param[in] session 採取セッションの ID。変わると保持した行を全て捨てる。
    /// @param[in] serial 選択したフレームの通し番号。
    /// @param[in] context 文脈を表す文字列。変わると保持した行を全て捨てる。
    /// @param[in] frozen 固定中か。
    /// @param[in] incoming このフレームの行。
    /// @note 文脈やセッションが変わると同一性を捨てる。シークや固定の切り替えでは値を捨てるが、ウィジェットの同一性は保つ。
    void Update(uint64_t session, uint64_t serial, const std::string& context, bool frozen,
        const std::vector<Row>& incoming)
    {
        if (!m_initialized || m_session != session || m_context != context) {
            Clear();
            m_initialized = true;
            m_session = session;
            m_context = context;
        } else if (serial < m_serial || frozen != m_frozen || (frozen && serial != m_serial)) {
            m_rows.clear();
        } else if (serial == m_serial) {
            return;
        }
        m_serial = serial;
        m_frozen = frozen;
        m_limited = false;
        m_rows.erase(std::remove_if(m_rows.begin(), m_rows.end(), [&](const Entry& entry) {
            return serial > entry.lastSeenFrame && serial - entry.lastSeenFrame > RETAIN_FRAMES;
        }), m_rows.end());
        if (m_rows.capacity() < m_maxRows) {
            m_rows.reserve(m_maxRows);
        }
        size_t bytes = m_rows.capacity() * sizeof(Entry) + m_context.capacity() + 1;
        // 一時的な検索表のノードとバケットは、保持する 1 行あたり 128 バイトとして多めに見積もる。
        bytes += m_maxRows * 128;
        std::unordered_map<std::string_view, size_t> indices;
        indices.reserve(m_maxRows);
        for (size_t i = 0; i < m_rows.size(); ++i) {
            auto& entry = m_rows[i];
            entry.present = false;
            bytes += entry.value.DynamicBytes();
            indices.emplace(entry.value.key, i);
        }
        for (const auto& row : incoming) {
            const auto found = indices.find(row.key);
            const size_t previous = found == indices.end() ? 0 : m_rows[found->second].value.DynamicBytes();
            // コピーによる増加は確保の前に見積もる。大きすぎる行は、明示して省く。
            const size_t candidate = row.DynamicBytes() * 2 + 128;
            if (bytes - previous > m_maxBytes || candidate > m_maxBytes - (std::min)(bytes - previous, m_maxBytes) ||
                (found == indices.end() && m_rows.size() == m_maxRows)) {
                m_limited = true;
                continue;
            }
            if (found == indices.end()) {
                m_rows.push_back({row, serial, true});
                indices.emplace(m_rows.back().value.key, m_rows.size() - 1);
                bytes += m_rows.back().value.DynamicBytes();
            } else {
                auto& entry = m_rows[found->second];
                // 代入の前に消す。小さい文字列は保存領域が動き、検索表の string_view を無効にしうるため。
                const size_t index = found->second;
                indices.erase(found);
                entry.value = row;
                entry.lastSeenFrame = serial;
                entry.present = true;
                indices.emplace(entry.value.key, index);
                bytes = bytes - previous + entry.value.DynamicBytes();
            }
        }
    }

    [[nodiscard]] const std::vector<Entry>& Rows() const { return m_rows; }
    [[nodiscard]] bool Limited() const { return m_limited; }
    [[nodiscard]] uint64_t Generation() const { return m_generation; }
    [[nodiscard]] uint64_t Serial() const { return m_serial; }

private:
    std::vector<Entry> m_rows; ///< 保持している行。キーで同一性を保つ。
    size_t m_maxRows; ///< 保持する行数の上限。
    size_t m_maxBytes; ///< 保持するバイト数の上限。
    uint64_t m_session = 0; ///< 最後に反映したキャプチャセッションの ID。
    uint64_t m_serial = 0; ///< 最後に反映したフレームの通し番号。
    uint64_t m_generation = 0; ///< 内容を作り直すたびに増える世代。
    std::string m_context; ///< 最後に反映した文脈の文字列。
    bool m_initialized = false; ///< 初期化済みか。
    bool m_frozen = false; ///< 固定中か。
    bool m_limited = false; ///< 行数またはバイト数の上限で行を省略したか。
};

/// @note 値は瞬時値のまま扱い、表示順位の変更だけを 10 Hz に制限する。ヘッダーの操作は即座に反映する。
class ProfilerDisplayOrder {
public:
    /// @brief 並びの記憶と更新時刻を捨てる。
    void Clear()
    {
        m_keys.clear();
        m_nextRefreshMs = 0.0;
        m_signature = -1;
    }

    /// @brief 前回の並びを保ち、更新時刻が来たときだけ並べ替える。
    /// @tparam Row 行の型。
    /// @tparam Key 行から安定したキー文字列を取り出す関数の型。
    /// @tparam Less 行の並べ替えの比較関数の型。
    /// @param[in,out] rows 並べる行。
    /// @param[in] key 行から安定したキーを取り出す関数。
    /// @param[in] less 並べ替えの比較関数。
    /// @param[in] signature 並べ替えの設定の署名。前回から変わったら待たずに並べ替える。
    /// @param[in] nowMs 現在時刻 [ms]。次の更新は 100 ms 後。
    /// @param[in] changed true なら更新時刻を待たずに並べ替える。
    template<class Row, class Key, class Less>
    void Apply(std::vector<Row>& rows, Key key, Less less, int signature, double nowMs, bool changed = false)
    {
        std::unordered_map<std::string_view, size_t> ranks;
        ranks.reserve(m_keys.size());
        for (size_t i = 0; i < m_keys.size(); ++i) {
            ranks.emplace(m_keys[i], i);
        }
        const auto rank = [&](const Row& row) {
            const auto found = ranks.find(key(row));
            return found == ranks.end() ? m_keys.size() : found->second;
        };
        std::stable_sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) { return rank(a) < rank(b); });
        if (changed || signature != m_signature || nowMs >= m_nextRefreshMs) {
            std::stable_sort(rows.begin(), rows.end(), less);
            m_nextRefreshMs = nowMs + 100.0;
            m_signature = signature;
        }
        m_keys.clear();
        m_keys.reserve(rows.size());
        for (const auto& row : rows) {
            m_keys.emplace_back(key(row));
        }
    }

private:
    std::vector<std::string> m_keys; ///< 前回の並びを保つためのキーの列。
    double m_nextRefreshMs = 0.0; ///< 次に並びを更新してよい時刻 [ms]。
    int m_signature = -1; ///< 前回の並びを決めた設定の署名。
};

} // namespace fbzz::editor::detail
