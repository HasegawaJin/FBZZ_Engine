/// @file    ProfilerViewInternal.hpp
/// @brief   Profiler の各タブ (ProfilerView_*.cpp) が共有する表示状態と描画部品の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 表示状態 ProfilerViewState の定義と、複数ファイルから呼ぶ内部関数だけを置く。src 配下で閉じ、公開ヘッダーには出さない。
#pragma once

#include <Editor/Diagnostics/Performance/MemoryLeakDiff.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Profiler/ProfilerWidgets.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Profiler/AnalysisProfilerCpu.hpp>
#include <Profiler/AnalysisProfilerGpu.hpp>
#include <Profiler/ProfilerDisplayRows.hpp>
#include <Profiler/ProfilerFrameSelection.hpp>
#include <Profiler/ProfilerFrameSummary.hpp>

#include <imgui.h>
#include <implot.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::profilerview {

using detail::AnalysisProfFlatRow;
using detail::AnalysisProfHistory;
using detail::AnalysisProfNode;
using detail::AnalysisProfTree;
using detail::DerivedHistoryCursor;
using detail::ProfilerCategory;
using detail::ProfilerCategoryId;
using detail::ProfilerGroupId;

/// @brief CPU タブの見せ方。
enum class CpuViewMode {
    RANKED,    ///< 同名の処理をまとめ、自身の時間が長い順に並べる。
    HIERARCHY, ///< 呼び出しの親子で並べる。
    TIMELINE,  ///< メインスレッドの時間軸に並べる。
};

/// @note 倍率を出す意味がある時間 [ms]。これより短い時間は揺れが大きく、普段との比を求める手間にも見合わない。
inline constexpr double COMPARABLE_MS = 0.05;
inline constexpr const char* CPU_VIEW_MODE_IDS[] = {"ranked", "hierarchy", "timeline"}; ///< 操作の引数に使う CpuViewMode の名前。

struct ProfilerDisplayState {
    uint64_t lastObservedSession = 0; ///< 最後に観測した capture session ID。
    uint64_t lastObservedSerial = 0; ///< 最後に観測したフレーム通し番号。
    int historyFrameLimit = 120; ///< «普段» の計算に使う直近のフレーム数。
    bool catchSpikes = true; ///< true なら最も重かったフレームを、履歴から流れた後も残す。
    bool automaticSpikeThreshold = true; ///< true なら重いフレームの基準を目標フレーム時間から決める。
    float spikeThresholdMs = 25.0f; ///< automaticSpikeThreshold が false のときに使う、重いとみなす時間 [ms]。
    double worstFrameMs = 0.0; ///< 残してある最も重いフレームの所要時間 [ms]。
};

struct ProfilerFilterState {
    char nameFilter[128] = {}; ///< 名前による絞り込み文字列。
    std::optional<ProfilerCategoryId> category; ///< 表示する分類。空なら全て。
    std::optional<ProfilerGroupId> group; ///< category の中で表示する区分。空なら全て。
    CpuViewMode mode = CpuViewMode::HIERARCHY; ///< CPU タブの見せ方。
    std::string selectedKey; ///< 選択中の行のキー。
    std::string selectedLabel; ///< 選択中の行の表示名。
    std::string revealKey; ///< 次に描くときに見える位置まで送る行のキー。階層の表だけが使う。

    /// @brief 名前か分類で絞り込んでいるか。
    [[nodiscard]] bool IsActive() const { return nameFilter[0] != '\0' || category.has_value(); }
    /// @brief 分類を選び直す。前の分類の区分は意味を持たなくなるので外す。
    /// @param[in] id 表示する分類。空なら全て。
    void SelectCategory(std::optional<ProfilerCategoryId> id)
    {
        category = id;
        group.reset();
    }
    /// @brief 絞り込みに合う計測区間か。
    /// @param[in] name 区間名。
    /// @param[in] categoryId 区間の分類。
    [[nodiscard]] bool Matches(const char* name, ProfilerCategoryId categoryId) const;
};

struct MemoryHistoryState {
    static constexpr std::size_t MAX_FRAMES = 128; ///< 保持するフレーム数の上限。
    std::unordered_map<std::string, std::deque<float>> tagUsedMB; ///< タグごとの使用量 [MB] の履歴。
    std::string selectedTag; ///< グラフで選択中のタグ。
    DerivedHistoryCursor cursor; ///< 履歴の読み取り位置。
    bool autoFit = true; ///< true ならグラフの範囲を自動調整する。
    std::optional<ImPlotRect> limits; ///< 手動で設定したグラフの範囲。
    bool applyLimits = false; ///< 次フレームで limits をグラフへ適用するなら true。
};

using RenderingSample = detail::GpuHistoryDisplaySample;

struct RenderingHistoryState {
    static constexpr std::size_t MAX_FRAMES = 128; ///< 保持するフレーム数の上限。
    std::unordered_map<std::string, std::vector<RenderingSample>> passGpuMs; ///< パスごとの GPU 時間の履歴。
    std::deque<uint64_t> observedFrames; ///< 観測したフレームの通し番号。
    uint64_t lastGpuPhysicalSerial = 0; ///< 最後に取り込んだ GPU 計測の通し番号。
    uint64_t lastGpuDeviceEpoch = 0; ///< 最後に取り込んだ GPU 計測のデバイス世代。
    bool hasGpuSource = false; ///< GPU 計測の取得元があるなら true。
    bool budgetLimited = false; ///< 履歴の予算のため取り込みを制限しているなら true。
    DerivedHistoryCursor cursor; ///< 履歴の読み取り位置。
    std::string selectedPass; ///< 選択中のパスのキー。
    std::string selectedPassLabel; ///< 選択中のパスの表示名。
};

struct CpuDisplayRow {
    std::string key; ///< 行の識別キー。
    std::string name; ///< 計測区間の名前。
    std::string parentKey; ///< 親の行のキー。最上位と、まとめた一覧の行では空。
    ProfilerCategory category; ///< 表示する分類。
    double totalMs = 0.0; ///< 子を含む時間 [ms]。
    double selfMs = 0.0; ///< 子を除く時間 [ms]。
    int calls = 0; ///< 呼び出し回数。
    int depth = 0; ///< 木の深さ。
    bool totalAvailable = false; ///< totalMs が有効なら true。
    bool selfAvailable = false; ///< selfMs が有効なら true。
    bool external = false; ///< ワーカーなど外部で測った時間なら true。
    bool flat = false; ///< 同名をまとめた一覧の行なら true。
    [[nodiscard]] size_t DynamicBytes() const { return key.capacity() + name.capacity() + parentKey.capacity() + 3; }
};

/// @brief メモリタブの一覧で見る対象。
enum class LeakView {
    LAST_PLAY,     ///< 直前の Play を始めてから止めるまでの増減。
    SINCE_PLAY,    ///< 最初の Play からの累計。
    SINCE_MARK,    ///< 利用者が付けた基準、または最後の Play の開始からの増減。
    ALL_RESOURCES, ///< 今あるもの全て。
};

/// @brief リソース台帳の集計。台帳を全走査するので、間隔を空けて更新する。
struct ResourceLedgerState {
    LeakView view = LeakView::LAST_PLAY; ///< 一覧で見る対象。
    std::vector<MemoryLeakGroup> groups; ///< 今あるリソースの、発生位置ごとの集計。
    MemoryLeakReport sinceMark; ///< 基準からの増減。
    MemoryLeakReport sinceFirstPlay; ///< 最初の Play からの増減。
    std::size_t liveCount = 0; ///< 今あるリソースの数。
    std::size_t liveBytes = 0; ///< 今あるリソースの合計 [byte]。
    double nextRefreshMs = 0.0; ///< 次に集計し直してよい時刻 [ms]。
};

/// @brief スクリプトタブの絞り込みと並び。
struct ScriptViewState {
    int group = 0; ///< 行のまとめ方。0 = 型、1 = コールバック、2 = 実体。
    int mode = 0; ///< 実行モードの絞り込み。0 = 全て、1 = 編集、2 = Play。
    int range = 60; ///< 集計する直近のフレーム数。
    bool callTree = false; ///< 呼び出しの親子で並べるなら true。
    char name[128] = {}; ///< 名前による絞り込み文字列。
    char type[128] = {}; ///< 型名による絞り込み文字列。
    char instance[128] = {}; ///< 実体の ID による絞り込み文字列。
    char callback[128] = {}; ///< コールバック名による絞り込み文字列。
    char scene[32] = {}; ///< シーン世代による絞り込み文字列。
};

/// @brief 時間軸表示の見えている範囲。
struct TimelineViewState {
    double beginMs = 0.0; ///< 左端の時刻 [ms]。フレームの開始からの経過時間。
    double spanMs = 0.0; ///< 見えている幅 [ms]。0 ならフレーム全体を収める。
};

/// @brief 「普段」の代わりに比べる、利用者が選んだ 1 フレーム。
struct ReferenceFrameState {
    uint64_t serial = 0; ///< 基準にしたフレームの通し番号。0 なら未設定。
    std::unordered_map<std::string, double> rowMs; ///< 行のキーごとの時間 [ms]。
    detail::MainThreadBreakdown breakdown; ///< 分類ごとの内訳。
};

/// @brief 同一条件ベンチマークの開始フォームの入力値。
struct BenchmarkFormState {
    char label[257] = "capture"; ///< キャプチャ名。
    char scenario[257] = {}; ///< シーンとワークロードの説明。
    char camera[257] = {}; ///< 固定カメラの説明。
    char configuration[1025] = {}; ///< dt・seed・品質などの固定条件。
    int warmupFrames = 120; ///< 計測前のウォームアップフレーム数。
    int sampleFrames = 600; ///< 計測フレーム数。
};

/// @brief CPU の収集範囲の入力欄。
struct CollectionFormState {
    char category[129] = {}; ///< 収集する category の入力バッファ。
    char scope[257] = {}; ///< 収集する scope 部分文字列の入力バッファ。
    profiler::PerformanceCaptureFilter observed; ///< 入力欄へ最後に反映した要求済みフィルター。
};

} // namespace fbzz::editor::profilerview

namespace fbzz::editor {

/// @brief Profiler の UI 状態と表示用の派生データ。EditorApp が所有し、EditorContext 経由でパネル・Operator・Tick が共有する。
/// @note 履歴本体 (所有履歴) は ProfilerHistoryStore が持つ。ここは表示範囲・絞り込み・派生行だけを保持する。
struct ProfilerViewState {
    PerformanceHistory performance; ///< 画面が読む CPU と描画の履歴。固定中は、固定した時点の列を保つ。
    ScriptHistory script; ///< 画面が読むスクリプトの履歴。
    MemoryHistory memory; ///< 画面が読むメモリの履歴。
    double nextLiveUpdateMs = 0.0; ///< 固定していない間、次に表示フレームを替えてよい時刻 [ms]。
    bool holdLiveFrames = false; ///< true なら、次の更新で画面用の履歴を進めない。帯を指している間、流れて押せなくなるのを防ぐ。
    bool drawnSinceTick = false; ///< 直前の TickProfilerWidgets の後に、画面を描いたか。描いていなければ、画面用の写しと系列を手放す。
    std::optional<ProfilerTab> requestedTab; ///< 次の描画で開くタブ。無ければ今のタブのまま。
    profilerview::ProfilerDisplayState display; ///< 表示範囲と重いフレームの基準。
    profilerview::ProfilerFilterState filter; ///< CPU タブの絞り込みと選択。
    char tagFilter[64] = {}; ///< メモリタグの絞り込み文字列。
    char passFilter[64] = {}; ///< GPU パス名の絞り込み文字列。
    std::optional<profilerview::ProfilerGroupId> passGroup; ///< GPU の表に出す区分。空なら全て。
    profilerview::MemoryHistoryState memHistory; ///< メモリ履歴の派生表示。
    profilerview::RenderingHistoryState renderHistory; ///< GPU 履歴の派生表示。
    profilerview::ScriptViewState scripts; ///< スクリプトタブの絞り込みと並び。
    profilerview::TimelineViewState timeline; ///< 時間軸表示の範囲。
    profilerview::ReferenceFrameState reference; ///< 比較の基準にしたフレーム。
    profilerview::BenchmarkFormState benchmark; ///< 比較計測の入力値。
    profilerview::CollectionFormState collection; ///< CPU の収集範囲の入力値。
    detail::ProfilerDisplayRows<profilerview::CpuDisplayRow> cpuRows{2048, 2 * 1024 * 1024}; ///< CPU 表の表示行。
    detail::ProfilerDisplayRows<detail::GpuDisplayRow> gpuRows{512, 1024 * 1024}; ///< GPU 表の表示行。
    profilerview::AnalysisProfTree profTree; ///< 選択フレームの CPU ツリー。
    profilerview::AnalysisProfTree visibleProfTree; ///< 直前まで見えていた行も残した、表示用の CPU ツリー。
    detail::ProfilerDisplayOrder cpuTreeOrder; ///< 階層表示の並び。
    detail::ProfilerDisplayOrder cpuFlatOrder; ///< 重い順表示の並び。
    detail::ProfilerDisplayOrder gpuOrder; ///< GPU 表の並び。
    std::unordered_map<std::string, size_t> cpuTreeRanks; ///< 階層表示のキーごとの並び順位。
    std::unordered_map<std::string, bool> cpuExpanded; ///< 階層表示のキーごとの展開状態。
    ImGuiStorage cpuTreeStorage; ///< 階層表示の ImGui 開閉状態。
    std::unordered_map<std::string, std::optional<double>> cpuBaselines; ///< CPU の行のキーごとの «普段» の時間 [ms]。
    std::unordered_map<std::string, std::optional<double>> gpuBaselines; ///< GPU のパスごとの «普段» の時間 [ms]。
    double baselineRefreshMs = 0.0; ///< 次に «普段» を計算し直してよい時刻 [ms]。
    std::weak_ptr<const PerformanceCapture> displaySource; ///< 表示行の元になったキャプチャ。
    bool displayFrozen = false; ///< 表示行がフレームを固定中か。
    profilerview::AnalysisProfHistory profHistory; ///< CPU 履歴の派生表示。
    std::weak_ptr<const PerformanceCapture> treeSource; ///< profTree の元になったキャプチャ。
    profilerview::ResourceLedgerState ledger; ///< リソース台帳の集計。
    std::string renderPlanText; ///< InputTextMultiline は可変バッファを要求するので持つ、構成テキストの写し。
};

namespace profilerview {

/// @name 表示状態の更新 (ProfilerView_State.cpp)
/// @{
/// @brief 表示行・派生ツリー・順序を捨てて、次の更新で作り直させる。
void ClearDisplayRows(ProfilerViewState& st);
/// @brief 収集側の履歴を画面用へ写し、CPU・GPU・メモリの表示用データを更新する。
void SyncProfilerViews(ProfilerViewState& st, const ProfilerHistoryStore& store);
/// @brief 画面を描く直前に呼ぶ。描いている印を付けて、表示用データを更新する。
void SyncDrawnProfilerViews(ProfilerViewState& st, const ProfilerHistoryStore& store);
/// @brief 画面用の履歴の写しと、そこから作った系列を手放す。次に描くとき、保持している履歴から作り直す。
/// @pre 収集側の履歴がどれも固定中でないこと。固定した時点の列は、写しにしか残っていない場合がある。
void ReleaseHiddenProfilerViews(ProfilerViewState& st);
/// @brief 全ての履歴と、そこから作った表示を消す。
void ClearProfilerViews(ProfilerViewState& st, ProfilerHistoryStore& store);

/// @brief フレームを選んで固定する。スクリプトとメモリも同じフレームへ揃える。
/// @param[in,out] st 表示状態。
/// @param[in,out] store 収集側の履歴。
/// @param[in] frame 選ぶフレーム。nullptr なら何もしない。
void SelectProfilerFrame(ProfilerViewState& st, ProfilerHistoryStore& store, std::shared_ptr<const PerformanceCapture> frame);
/// @brief 今のフレームから前後へ移る。端では止まる。
/// @param[in,out] st 表示状態。
/// @param[in,out] store 収集側の履歴。
/// @param[in] delta 移るフレーム数。負なら過去へ。
void StepProfilerFrame(ProfilerViewState& st, ProfilerHistoryStore& store, int delta);
/// @brief 固定を解いて、最新のフレームを追う。
void FollowLatestFrame(ProfilerViewState& st, ProfilerHistoryStore& store);
/// @brief 画面の履歴の各フレームの所要時間 [ms] を返す。
[[nodiscard]] std::vector<float> ViewFrameDurations(const ProfilerViewState& st);

/// @brief 行の «普段» の時間 [ms] を返す。基準フレームを設定していれば、その時間を返す。
/// @param[in,out] st 計算結果を保持する表示状態。
/// @param[in] key CPU の行のキー。
/// @return 比べる時間。履歴が足りない、またはその行が無ければ空。
[[nodiscard]] std::optional<double> CpuBaselineMs(ProfilerViewState& st, const std::string& key);
/// @brief GPU パスの «普段» の時間 [ms] を返す。
/// @param[in,out] st 計算結果を保持する表示状態。
/// @param[in] seriesKey パスの系列キー。
[[nodiscard]] std::optional<double> GpuBaselineMs(ProfilerViewState& st, const std::string& seriesKey);
/// @brief 選択中のフレームを比較の基準にする。
void SetReferenceFrame(ProfilerViewState& st, const PerformanceCapture& frame);
/// @brief 目標フレーム時間 [ms]。プロジェクトの目標 fps から求め、未設定なら 60 fps とする。
[[nodiscard]] double FrameBudgetMs(const EditorContext& ctx);
/// @brief 重いフレームとみなす時間 [ms]。
[[nodiscard]] double SpikeThresholdMs(const EditorContext& ctx, const ProfilerDisplayState& display);
/// @}

/// @brief 表示設定を読み書きする操作を登録する (ProfilerView_Operators.cpp)。
void RegisterViewOperators(OperatorRegistry& registry);

/// @name 共通の描画部品 (ProfilerView_Widgets.cpp)
/// @{
/// @brief 右揃えでテキストを出す。color が 0 なら既定色。
void TextRight(const char* text, ImU32 color = 0);
/// @brief 表セルへ時間 [ms] を右揃えで出す。ほぼ 0 の値は薄くする。
void CellMs(double ms, bool available = true);
/// @brief セル幅いっぱいに、目標フレーム時間に対する割合の棒と百分率を出す。
void BudgetBar(double ms, double budgetMs, ImU32 color);
/// @brief 普段の何倍かを、増え方に応じた色で出す。どちらも小さい値なら揺れとして `-` を出す。
void CellRatio(double currentMs, std::optional<double> baselineMs);
/// @brief 直前の項目の右側に、薄い文字の見出しと右揃えの値を 1 行で出す。
void KeyValueRow(const char* label, const char* value, ImU32 valueColor = 0);
/// @brief 選んだ系列の履歴を折れ線で出す。ホバーで値を読める。
/// @param[in] id ImGui の ID。
/// @param[in] values 古い順の値 [ms]。NaN は未計測として線を切る。
/// @param[in] height 高さ [px]。
void Sparkline(const char* id, const std::vector<float>& values, float height);
/// @brief 横に並べた択一の切り替えを出す。
/// @param[in] labels 原文 (英語) の表示名。
/// @param[in] count labels の個数。
/// @param[in,out] current 選択中の添字。
/// @return 選択が変わったら true。
bool SegmentedControl(const char* const* labels, int count, int& current);
/// @brief 色と時間の付いた、押すと絞り込む小さなボタン。続けて呼ぶと横に並び、幅が足りなければ折り返す。
/// @param[in] id ImGui の ID。
/// @param[in] name 表示名 (翻訳済み)。
/// @param[in] ms 横に出す時間 [ms]。
/// @param[in] color 色見本の色。
/// @param[in] active 今これに絞り込んでいるか。
/// @param[in] filtering 並びのどれかに絞り込んでいるか。true なら、選んでいないものを薄くする。
/// @param[in,out] first 並びの先頭なら true。呼んだ後は false になる。
/// @return 押されたら true。
bool FilterChip(int id, const char* name, double ms, ImU32 color, bool active, bool filtering, bool& first);
/// @brief 表の幅が足りないときに、列を隠す指定を返す。名前の列が潰れて読めなくなるのを防ぐ。
/// @param[in] tableWidth 表の幅 [px]。
/// @param[in] minimumEm この列を出すのに必要な表の幅。文字の大きさを 1 とする。
/// @note 利用者が見出しのメニューで選んだ列の表示とは別に効く。幅が戻れば、選んだとおりに戻る。
[[nodiscard]] ImGuiTableColumnFlags HideWhenNarrow(float tableWidth, float minimumEm);
/// @brief メモリの履歴を、拡大・移動できるグラフで出す。
void MemoryHistoryPlot(const char* plotId, const char* seriesLabel, const std::vector<float>& values,
    const ImVec2& size, MemoryHistoryState& memory);
/// @brief 表と、選んだ行の詳細を並べる。幅が足りなければ詳細を下へ置く。
/// @param[in] drawTable 表を描く関数。引数は使える大きさ。
/// @param[in] drawDetails 詳細を描く関数。
void MasterDetail(const std::function<void(const ImVec2&)>& drawTable, const std::function<void()>& drawDetails);
/// @}

/// @brief 描画ビューの番号から表示名 (英語の原文) を返す。
[[nodiscard]] const char* RenderViewName(std::uint64_t viewId);
/// @brief Game View の描画か。
[[nodiscard]] bool IsGameRenderView(std::uint64_t viewId);

/// @name 画面の各部
/// @{
void DrawProfilerToolbar(EditorContext& ctx);
void DrawProfilerFrameStrip(EditorContext& ctx);
void DrawProfilerVerdict(EditorContext& ctx);
void DrawProfilerCpuTab(EditorContext& ctx);
void DrawProfilerTimeline(ProfilerViewState& st, const PerformanceCapture& frame, const ImVec2& size, double budgetMs);
void DrawProfilerGpuTab(EditorContext& ctx);
void DrawProfilerScriptTab(EditorContext& ctx);
void DrawProfilerMemoryTab(EditorContext& ctx);
void DrawProfilerRenderStatsTab(EditorContext& ctx);
/// @}

} // namespace profilerview

} // namespace fbzz::editor
