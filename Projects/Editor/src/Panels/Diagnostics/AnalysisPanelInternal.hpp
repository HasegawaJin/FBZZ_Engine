/// @file    AnalysisPanelInternal.hpp
/// @brief   Profiler 診断パネルの翻訳単位 (State / Cpu / Memory / Rendering / Widgets / Operators) が共有する表示状態と部品の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 表示状態 ProfilerViewState の定義と、複数ファイルから呼ぶ内部関数だけを置く。src 配下で閉じ、公開ヘッダーには出さない。
#pragma once

#include <Editor/Profiler/ProfilerWidgets.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Diagnostics/Performance/MemoryLeakDiff.hpp>
#include <Profiler/AnalysisProfilerCpu.hpp>
#include <Profiler/AnalysisProfilerGpu.hpp>
#include <Profiler/ProfilerDisplayRows.hpp>

#include <imgui.h>
#include <implot.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::analysisview {

/// @brief Unity Profiler に近い粒度で処理を読むための表示カテゴリ。
/// @note スコープ名ごとのランダム色は細かすぎるため、Rendering/Scripts/Physics 等の大枠へまとめる。
using detail::ProfilerCategory;
using detail::DerivedHistoryCursor;
using detail::AnalysisProfNode;
using detail::AnalysisProfFlatRow;
using detail::AnalysisProfTree;
using detail::AnalysisProfHistory;
using detail::BuildRecordedProfTree;
using detail::ProjectSelectedHistory;

/// @note 表示範囲とスパイク判定の cursor のみ保持し、計測値は所有履歴から読む。
struct ProfilerDisplayState {
    uint64_t lastObservedSession = 0; ///< 最後に観測した capture session ID。
    uint64_t lastObservedSerial = 0; ///< 最後に観測したフレーム通し番号。
    int historyFrameLimit = 60; ///< 保持する履歴のフレーム数。

    /// @note Freeze や表示更新とは独立して確定フレームのスパイクを検出する。
    bool     catchSpikes = true; ///< true ならしきい値を超えたフレームをスパイクとして固定する。
    float    spikeThresholdMs = 20.0f; ///< スパイクとみなすフレーム時間 [ms]。
};

struct ProfilerFilterState {
    char        nameFilter[128] = {}; ///< 名前による絞り込み文字列。
    int         categoryFilterIndex = 0; ///< カテゴリー絞り込みの選択添字。0 は絞り込みなし。
    float       minMsFilter = 0.0f; ///< この時間 [ms] 未満の行を隠すしきい値。
    bool        flatView = false; ///< true なら階層を畳んで平らな一覧にする。
    std::string selectedKey; ///< 選択中の行のキー。
    std::string selectedLabel; ///< 選択中の行の表示名。
};

inline constexpr const char* k_profilerCategoryNames[] = {
    "All", "Rendering", "Scripts", "Physics", "Animation",
    "UI", "Editor", "Input", "Memory", "Scene", "Audio", "Others"
};

inline constexpr int k_profilerCategoryCount = 12;

struct MemoryFilterState {
    char tagFilter[64] = {}; ///< メモリタグの絞り込み文字列。
};

struct RenderingFilterState {
    char passFilter[64] = {}; ///< パス名の絞り込み文字列。
};

struct MemoryHistoryState {
    static constexpr std::size_t kMaxFrames = 128; ///< 保持するフレーム数の上限。
    std::unordered_map<std::string, std::deque<float>> tagUsedMB; ///< タグごとの使用量 [MB] の履歴。
    std::string selectedTag; ///< グラフで選択中のタグ。
    DerivedHistoryCursor cursor; ///< 履歴の読み取り位置。
    bool autoFit = true; ///< true ならグラフの範囲を自動調整する。
    std::optional<ImPlotRect> limits; ///< 手動で設定したグラフの範囲。
    bool applyLimits = false; ///< 次フレームで limits をグラフへ適用するなら true。
};

using RenderingSample = detail::GpuHistoryDisplaySample;
struct RenderingHistoryState {
    static constexpr std::size_t kMaxFrames = 128; ///< 保持するフレーム数の上限。
    std::unordered_map<std::string, std::vector<RenderingSample>> passGpuMs; ///< パスごとの GPU 時間の履歴。
    std::deque<uint64_t> observedFrames; ///< 観測したフレームの通し番号。
    uint64_t lastGpuPhysicalSerial = 0; ///< 最後に取り込んだ GPU 計測の通し番号。
    uint64_t lastGpuDeviceEpoch = 0; ///< 最後に取り込んだ GPU 計測のデバイス世代。
    bool hasGpuSource = false; ///< GPU 計測の取得元があるなら true。
    bool budgetLimited = false; ///< 履歴の予算のため取り込みを制限しているなら true。
    DerivedHistoryCursor cursor; ///< 履歴の読み取り位置。
    std::string selectedPass; ///< グラフで選択中のパスのキー。
    std::string selectedPassLabel; ///< グラフで選択中のパスの表示名。
    bool autoFit = true; ///< true ならグラフの範囲を自動調整する。
};

struct CpuDisplayRow {
    std::string key, name, category, parentKey; ///< 行の識別キー。
    uint32_t color = 0; ///< 行の表示色。
    double totalMs = 0.0, selfMs = 0.0; ///< 合計時間 [ms]。
    int calls = 0, depth = 0; ///< 呼び出し回数。
    bool totalAvailable = false, selfAvailable = false, flat = false; ///< totalMs が有効なら true。
    [[nodiscard]] size_t DynamicBytes() const { return key.capacity() + name.capacity() + category.capacity() + parentKey.capacity() + 4; }
};

/// @note 生存リソースの集計は台帳を全走査するため、表示用に保持して毎フレームは回さない。
struct LiveResourceState {
    std::vector<MemoryLeakGroup> groups; ///< リソースの種別ごとの集計。
    float       elapsed   = 0.0f; ///< 最後の収集からの経過時間 [秒]。
    bool        collected = false; ///< 収集済みなら true。
    std::size_t liveCount = 0; ///< 生存しているリソースの数。
    std::size_t liveBytes = 0; ///< 生存しているリソースの合計バイト数。
};

/// @note リーク差分の比較は台帳を全走査するため、表示用に保持して毎フレームは回さない。
struct LeakDiffState {
    MemoryLeakReport live; ///< 現在生存しているリソースの報告。
    MemoryLeakReport session; ///< セッション開始時との差分の報告。
    float            elapsed        = 0.0f; ///< 最後の更新からの経過時間 [秒]。
    float            refreshInterval = 0.5f; ///< 自動更新の間隔 [秒]。
    bool             autoRefresh    = true; ///< true なら一定間隔で自動更新する。
    bool             showPinned     = true; ///< ピン留めした項目を表示するなら true。
};

} // namespace fbzz::editor::analysisview

namespace fbzz::editor {

/// Profiler / Memory / Rendering 診断表示の UI 状態と表示用の派生データ。EditorApp が所有し、EditorContext 経由で各パネル・Operator・Tick が共有する。
/// @note 履歴本体 (所有履歴) は ProfilerHistory が持つ。ここは表示範囲・フィルター・派生行だけを保持する。
struct ProfilerViewState {
    analysisview::ProfilerDisplayState profilerDisplay;   ///< 表示範囲とスパイク判定の cursor。
    analysisview::ProfilerFilterState  profilerFilter;    ///< CPU 表のフィルターと選択。
    analysisview::MemoryFilterState    memoryFilter;      ///< Memory 表のタグフィルター。
    analysisview::RenderingFilterState renderingFilter;   ///< Rendering 表のパスフィルター。
    analysisview::MemoryHistoryState   memHistory;        ///< Memory 履歴の派生表示。
    analysisview::RenderingHistoryState renderHistory;    ///< Rendering (GPU) 履歴の派生表示。
    detail::ProfilerDisplayRows<analysisview::CpuDisplayRow> cpuRows;                              ///< CPU 表の表示行。
    detail::ProfilerDisplayRows<analysisview::CpuDisplayRow> cpuPassRows{128, 256 * 1024};         ///< GPU パス表に添える CPU 側の行。
    detail::ProfilerDisplayRows<detail::GpuDisplayRow> gpuRows{512, 1024 * 1024};    ///< GPU 表の表示行。
    analysisview::AnalysisProfTree profTree;              ///< 選択フレームの CPU ツリー。
    analysisview::AnalysisProfTree visibleProfTree;       ///< フィルター適用後の CPU ツリー。
    detail::ProfilerDisplayOrder cpuTreeOrder; ///< CPU ツリー表示順。
    detail::ProfilerDisplayOrder cpuFlatOrder; ///< CPU フラット表示順。
    detail::ProfilerDisplayOrder gpuOrder;     ///< GPU 表示順。
    std::unordered_map<std::string, size_t> cpuTreeRanks; ///< CPU ツリーのキーごとの並び順位。
    std::unordered_map<std::string, bool> cpuExpanded;    ///< CPU ツリーのキーごとの展開状態。
    ImGuiStorage cpuTreeStorage;            ///< CPU ツリーの ImGui 開閉状態。
    std::weak_ptr<const PerformanceCapture> displaySource; ///< 表示行の元になったキャプチャ。
    std::string displayGpuContext;          ///< 表示行の GPU 文脈 (シーン / View / 出力の組)。
    bool displayFrozen = false;             ///< 表示行が Freeze 中か。
    uint64_t displayGpuPhysical = 0;        ///< 表示行が参照した GPU 物理フレーム通し番号。
    uint64_t displayGpuEpoch = 0;           ///< 表示行が参照した GPU デバイス世代。
    bool displayHasGpuSource = false;       ///< 表示行に GPU 元データがあるか。
    analysisview::AnalysisProfHistory profHistory;        ///< CPU 履歴の派生表示。
    std::weak_ptr<const PerformanceCapture> treeSource; ///< profTree の元になったキャプチャ。
    analysisview::LiveResourceState liveResources;        ///< 生存リソース集計の表示キャッシュ。
    analysisview::LeakDiffState leakDiff;                 ///< リーク差分の表示キャッシュ。
    std::string renderPlanText;             ///< InputTextMultiline は可変バッファを要求するので持つ、構成テキストの写し。
};

namespace analysisview {

/// @brief 表示行・派生ツリー・順序を捨てて、次の Sync で再構築させる。
void ClearDisplayRows(ProfilerViewState& st);

/// @brief CPU の所有履歴から選択フレームのツリー・表示行・履歴系列を更新する。
void SyncPerformanceView(ProfilerViewState& st, ProfilerHistoryStore& store);

/// @brief Memory の所有履歴からタグ別の使用量系列を更新する。
void SyncMemoryView(ProfilerViewState& st, ProfilerHistoryStore& store);

/// @brief Rendering の所有履歴から GPU パスの系列と表示行を更新する。
void SyncRenderingView(ProfilerViewState& st, ProfilerHistoryStore& store);

/// @brief 採取済みの履歴を、軸の拡大・移動とサンプル値の確認に対応したグラフで表示する。
void DrawAnalysisHistoryPlot(const char* plotId, const char* seriesLabel, const char* unit,
                             const std::vector<float>& values, const ImVec2& size, bool& autoFit,
                             const std::vector<RenderingSample>* gpuSamples = nullptr,
                             MemoryHistoryState* memory = nullptr);

/// @brief 右揃えでテキストを出す。color が 0 なら既定色。
void AnalysisTextRight(const char* text, ImU32 color = 0);

/// @brief 表セルへ時間 [ms] を右揃えで出す。
void AnalysisCellMs(double ms);

/// @brief セル幅いっぱいに割合の棒を敷き、上に百分率を重ねる。
void AnalysisShareBar(double value, double total, ImU32 color);

} // namespace analysisview

} // namespace fbzz::editor
