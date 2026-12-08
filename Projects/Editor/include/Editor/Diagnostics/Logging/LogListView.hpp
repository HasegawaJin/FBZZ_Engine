/// @file    LogListView.hpp
/// @brief   行単位のログを Console と同じ操作感 (複数選択・コピー・検索・重大度フィルタ) で表示する部品。
/// @author  Hasegawa Jin
/// @date    2026-09-11
///
/// @note Build Output の診断/生ログ、Build Settings のパッケージングログは元々 TextUnformatted の
///       一枚貼りで範囲選択もコピーも検索もできなかった。Console で固めた選択操作を行データの
///       出所に依らず使い回せるよう、表示と選択だけをここへ切り出す。
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

struct ImVec2;

namespace fbzz::editor {

enum class LogListSeverity : std::uint8_t { Info, Warning, Error };

struct LogListLine {
    /// 行の同一性。SetLines を跨いで同じ行を指す値を呼び出し側が振る (選択はこの値で持つ)。
    std::uint64_t   id       = 0;
    LogListSeverity severity = LogListSeverity::Info; ///< 行の重大度。
    /// 本文の前に淡色で出す短い位置表記 (例: "Foo.cpp:12")。空なら出さない。
    std::string     location;
    /// 本文の後ろに淡色で出す補足 (例: 診断コード "C2065")。空なら出さない。
    std::string     tag;
    std::string     text; ///< 本文。
    /// クリップボードへ入れる文字列。空なら text を使う。
    std::string     copyText;
    /// ダブルクリック / "Open Source" で開くファイル。空なら開けない行。
    std::string     file;
    int             line = 0; ///< file 内の行番号 (1 始まり)。0 なら指定なし。
};

class LogListView {
public:
    /// @param[in] id ImGui の ID とウィジェット名に使う文字列。
    explicit LogListView(const char* id);

    /// 行を差し替える。まだ存在する id の選択は残し、消えた id の選択は捨てる。
    void SetLines(std::vector<LogListLine> lines);
    /// 伸びていくログ向けの差分更新。全文の差し替えより安い。
    void AppendLine(LogListLine line);
    /// @brief 末尾の行を 1 つ取り除く。
    void PopBackLine();
    /// @brief 先頭から count 行を取り除く。
    /// @param[in] count 取り除く行数。
    void DropFrontLines(std::size_t count);
    /// @brief 全ての行を取り除く。
    void ClearLines();
    [[nodiscard]] const std::vector<LogListLine>& Lines() const { return m_lines; }

    /// 重大度トグル (件数付き) / 検索欄 / Copy ボタン。trailingWidth ぶん右を空けて返るので、
    /// 呼び出し側は SameLine で同じ行へ自分のボタンを続けられる。
    void DrawToolbar(float trailingWidth = 0.0f);
    /// 一覧本体。size は BeginChild と同じ解釈 (0 = 残り全部)。
    void DrawList(const ImVec2& size);

    /// 次の DrawList でその行を単独選択し、見える位置までスクロールする。
    void Reveal(std::uint64_t id);
    /// @brief 選択を全て解除する。
    void ClearSelection();

    void SetEmptyText(const char* text) { m_emptyText = text; }
    /// 診断一覧のように Info 行が出ない出所では、常に 0 のトグルを置かない。
    void SetInfoToggleVisible(bool visible) { m_infoToggle = visible; }

    [[nodiscard]] const char* FilterText() const { return m_filter.data(); }
    /// @brief 検索語を設定する。
    /// @param[in] text 新しい検索語。
    /// @return 設定できたら true。入力欄の容量以上の長さか NUL を含む場合は false で、検索語は変えない。
    [[nodiscard]] bool SetFilterText(const std::string& text);
    [[nodiscard]] bool ShowsSeverity(LogListSeverity severity) const { return m_show[static_cast<size_t>(severity)]; }
    void SetShowSeverity(LogListSeverity severity, bool show) { m_show[static_cast<size_t>(severity)] = show; }

    bool autoScroll = true; ///< true なら末尾の行へ追従してスクロールする。

private:
    struct Row {
        std::size_t lineIndex = 0; ///< m_lines 内の添字。
    };

    /// @brief 重大度と検索語で絞り込み、表示する行 (m_rows) を作り直す。
    void RebuildRows();
    /// @brief 重大度ごとの件数を増減する。
    /// @param[in] line 対象の行。
    /// @param[in] delta 加える件数 (+1 / -1)。
    void CountLine(const LogListLine& line, int delta);
    /// @brief 行 ID から表示行の添字を引く。
    /// @param[in] id 行の ID。
    /// @return 表示されていなければ負。
    [[nodiscard]] int  RowIndexOf(std::uint64_t id) const;
    /// @brief 表示行の範囲を選択する。
    /// @param[in] fromRow 範囲の始点の表示行。
    /// @param[in] toRow 範囲の終点の表示行。
    /// @param[in] additive true なら既存の選択へ足す。
    void SelectRange(int fromRow, int toRow, bool additive);
    /// @brief 行のクリックを、Ctrl / Shift の状態に応じた選択へ反映する。
    /// @param[in] row クリックされた表示行。
    void ApplyRowClick(int row);
    /// @brief 選択中の行をコピー用の文字列にまとめて返す。
    [[nodiscard]] std::string SelectedText() const;
    /// @brief 表示中の全行をコピー用の文字列にまとめて返す。
    [[nodiscard]] std::string VisibleText() const;
    /// @brief 表示行を 1 つ描く。
    /// @param[in] row 表示行の添字。
    void DrawRow(int row);
    /// @brief 重大度の表示切り替えトグルを件数付きで描く。
    /// @param[in] label トグルのラベル。
    /// @param[in] severity 対象の重大度。
    void DrawSeverityToggle(const char* label, LogListSeverity severity);

    std::string                       m_id; ///< ウィジェットを識別する文字列。
    std::vector<LogListLine>          m_lines; ///< 保持している全ての行。
    std::vector<Row>                  m_rows; ///< 絞り込み後に表示する行。
    bool                              m_rowsDirty = true; ///< m_rows を作り直す必要があれば true。

    bool                              m_infoToggle = true; ///< Info のトグルを表示するなら true。
    std::array<bool, 3>               m_show   = { true, true, true }; ///< 重大度ごとの表示可否。
    std::array<int, 3>                m_counts = {}; ///< 重大度ごとの行数。
    std::array<char, 256>             m_filter = {}; ///< 検索欄の入力文字列。
    std::string                       m_cachedFilter; ///< m_rows を作ったときの検索語。
    std::array<bool, 3>               m_cachedShow = { true, true, true }; ///< m_rows を作ったときの重大度ごとの表示可否。

    std::unordered_set<std::uint64_t> m_selection; ///< 選択中の行の ID。
    std::uint64_t                     m_anchorId = 0; ///< Shift 選択の起点にする行の ID。
    bool                              m_hasAnchor = false; ///< m_anchorId が有効なら true。
    std::uint64_t                     m_revealId = 0; ///< 次の描画で見える位置までスクロールする行の ID。
    bool                              m_hasReveal = false; ///< m_revealId が有効なら true。
    bool                              m_linesChanged = false; ///< 行を差し替え・追加・削除したあと、次の DrawList で 1 回だけ参照して下ろす変更印。

    const char*                       m_emptyText = "No output."; ///< 行が無いときに表示する文字列。
};

} // namespace fbzz::editor
