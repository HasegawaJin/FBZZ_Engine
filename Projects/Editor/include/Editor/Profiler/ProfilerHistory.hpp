/// @file    ProfilerHistory.hpp
/// @brief   所有 snapshot の履歴、画面選択とスクリプト集計。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#pragma once
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Profiler/ScriptProfiler.hpp>
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
#include <Core/Memory/Diagnostics/MemoryTracker.hpp>
#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>
namespace fbzz::editor {
struct EditorContext;
class PassiveFrameElapsedCapture;
struct PassiveFrameElapsedState;
struct PassiveFrameElapsedConditions;
struct PassiveFrameElapsedReport;
struct PerformanceCapture : profiler::PerformanceSnapshot {
    renderer::RenderDebugOverlay::Snapshot rendering; ///< 同フレームの描画デバッグ統計。
};
template<class Snapshot> struct ProfilerCaptureHistory {
    std::deque<std::shared_ptr<const Snapshot>> frames; ///< 保持中の snapshot。古い順で先頭が最古。
    std::shared_ptr<const Snapshot> selected; ///< 画面で選択中の snapshot。未選択なら null。
    std::shared_ptr<const Snapshot> spike; ///< スパイクとして固定された snapshot。なければ null。
    uint64_t lastSession = 0; ///< 最後に採取した capture session ID。
    uint64_t lastSerial = 0; ///< 最後に採取した snapshot の通し番号。重複採取を避ける。
    uint64_t historyEvictedFrameCount = 0; ///< バイト予算超過で追い出した snapshot の累計数。
    bool frozen = false; ///< true の間は新しい snapshot を履歴へ追加しない。
    bool budgetBlocked = false; ///< 履歴バイト予算のため追加できなかったとき true。
};
using PerformanceHistory = ProfilerCaptureHistory<PerformanceCapture>;
using ScriptHistory = ProfilerCaptureHistory<scene::ScriptProfileSnapshot>;
struct MemoryProfileTag {
    std::string name; ///< メモリタグ名。
    core::MemoryStats stats; ///< タグごとの使用量統計。
};
struct MemoryProfileSnapshot : profiler::ProfileSnapshot {
    std::vector<MemoryProfileTag> tags; ///< タグ別のメモリ統計。
    core::MemoryStats frameAllocator; ///< フレームアロケーターの使用量統計。
};
using MemoryHistory = ProfilerCaptureHistory<MemoryProfileSnapshot>;
enum class PerformanceBenchmarkState { IDLE, WARMUP, SAMPLING, COMPLETE, FAILED, CANCELLED };
enum class PerformanceBenchmarkFailure { NONE, SESSION_CHANGED, FRAME_ORDER_CHANGED, RECORDING_STOPPED };
enum class PhysicsBenchmarkScope : uint8_t {
    WORLD_STEP, SYSTEM, SYNC_RIGID_BODIES, SYNC_COLLIDERS, SUBMIT_SCENE_STATE,
    DISPATCH_COLLISION_EVENTS, WRITE_BACK_TRANSFORMS, COUNT
};
constexpr size_t PHYSICS_BENCHMARK_SCOPE_COUNT = static_cast<size_t>(PhysicsBenchmarkScope::COUNT);
const char* PhysicsBenchmarkScopeName(PhysicsBenchmarkScope scope);
struct PhysicsBenchmarkScopeSample {
    uint32_t calls = 0; ///< スコープの呼び出し回数。
    double totalMs = 0.0; ///< スコープの合計経過時間 [ms]。
};
struct PhysicsBenchmarkRow {
    std::array<PhysicsBenchmarkScopeSample, PHYSICS_BENCHMARK_SCOPE_COUNT> scopes{};
    uint32_t stepCount = 0; ///< フレーム内の物理 step 数。
    uint32_t faultedScopeCount = 0; ///< 例外などで失敗したスコープ数。
    uint32_t abortedScopeCount = 0; ///< 途中で中断されたスコープ数。
    uint32_t invalidScopeCount = 0; ///< 計測値が不正だったスコープ数。
    bool complete = true; ///< 欠落や不正がなく完全な frame なら true。
};
struct PerformanceBenchmarkConditions {
    std::string scenario; ///< 測定したシナリオ名。
    std::string camera; ///< 測定時のカメラ条件。
    /// @note 呼出元が固定した dt/seed/quality/pacing/build 等を宣言する。Profiler は実行条件を変更しない。
    std::string configuration;
    bool operator==(const PerformanceBenchmarkConditions&) const = default;
};
struct PerformanceBenchmarkRow {
    uint64_t captureSessionId = 0; ///< 採取元の capture session ID。
    uint64_t applicationFrameSerial = 0; ///< アプリケーションのフレーム通し番号。
    uint32_t droppedSampleCount = 0; ///< バッファ溢れで捨てた sample 数。
    uint32_t filteredSampleCount = 0; ///< 採取フィルターで除外した sample 数。
    uint32_t recordedSampleCount = 0; ///< 記録できた sample 数。
    uint32_t sampleCapacity = 8192; ///< sample バッファの容量。
    double cpuFrameElapsedMs = 0.0; ///< CPU フレーム経過時間 [ms]。cpuFrameElapsedAvailable が false なら無効。
    double wallFrameIntervalMs = 0.0; ///< 前フレームとの壁時計間隔 [ms]。wallFrameIntervalAvailable が false なら無効。
    int drawCalls = 0; ///< フレームの描画コール数。
    int triangleCount = 0; ///< フレームの三角形数。
    bool complete = true; ///< 欠落のない完全な frame なら true。
    bool cpuFrameElapsedAvailable = false; ///< cpuFrameElapsedMs が有効なら true。
    bool wallFrameIntervalAvailable = false; ///< wallFrameIntervalMs が有効なら true。
    bool renderingAvailable = false; ///< drawCalls と triangleCount が有効なら true。
    PhysicsBenchmarkRow physics; ///< 物理スコープ別の計測行。
};
struct PerformanceBenchmarkDistribution {
    size_t count = 0; ///< 分布に使った標本数。
    double p50Ms = 0.0; ///< 中央値 [ms]。nearest-rank。
    double p95Ms = 0.0; ///< 95 パーセンタイル [ms]。nearest-rank。
    double p99Ms = 0.0; ///< 99 パーセンタイル [ms]。nearest-rank。
    double maxMs = 0.0; ///< 最大値 [ms]。
};
struct PhysicsBenchmarkScopeSummary {
    PerformanceBenchmarkDistribution frameMs; ///< frame あたりのスコープ合計時間の分布。
    /// @note step がある frame の totalMs / stepCount の分布であり、個別 step の分布ではない。
    PerformanceBenchmarkDistribution msPerStep; ///< step あたりの時間の分布。
    uint64_t calls = 0; ///< スコープの合計呼び出し回数。
    double totalMs = 0.0; ///< スコープの合計時間 [ms]。
};
struct PhysicsBenchmarkSummary {
    std::array<PhysicsBenchmarkScopeSummary, PHYSICS_BENCHMARK_SCOPE_COUNT> scopes{};
    uint64_t observedStepCount = 0; ///< 観測した物理 step の総数。
    uint64_t stepCount = 0; ///< 集計に使った物理 step の総数。
    uint64_t validFrames = 0; ///< 集計に使った完全な frame 数。
    uint64_t excludedFrames = 0; ///< 不完全なため集計から除いた frame 数。
    uint64_t zeroStepFrames = 0; ///< 物理 step が 0 回だった frame 数。frameMs のみに含める。
    uint64_t multiStepFrames = 0; ///< 物理 step が 2 回以上だった frame 数。
    uint64_t faultedScopeCount = 0; ///< 失敗したスコープの累計数。
    uint64_t abortedScopeCount = 0; ///< 中断されたスコープの累計数。
    uint64_t invalidScopeCount = 0; ///< 計測値が不正だったスコープの累計数。
};
struct PerformanceBenchmarkStatus {
    PerformanceBenchmarkState state = PerformanceBenchmarkState::IDLE; ///< benchmark の進行状態。
    PerformanceBenchmarkFailure failure = PerformanceBenchmarkFailure::NONE; ///< FAILED のときの理由。それ以外は NONE。
    size_t warmupFrames = 0; ///< 捨てるウォームアップ frame 数。
    size_t warmedFrames = 0; ///< 消化済みのウォームアップ frame 数。
    size_t sampleFrames = 0; ///< 採取する目標 frame 数。
    size_t capturedFrames = 0; ///< 採取済みの frame 数。
    size_t incompleteFrames = 0; ///< 不完全だった frame 数。
    uint64_t droppedSampleCount = 0; ///< 捨てた sample の累計数。
    uint64_t missingFrameCount = 0; ///< 欠落した frame の累計数。
    uint64_t captureSessionId = 0; ///< 採取中の capture session ID。
};
struct PerformanceBenchmarkReport {
    std::string label; ///< benchmark の表示名。
    PerformanceBenchmarkConditions conditions; ///< 呼出元が宣言した実行条件。
    profiler::PerformanceCaptureFilter captureFilter; ///< 採取に使った sample フィルター。
    PerformanceBenchmarkStatus status; ///< 採取の進行状態。
    PerformanceBenchmarkDistribution cpu; ///< CPU frame 経過時間の分布。
    PerformanceBenchmarkDistribution wall; ///< 壁時計 frame 間隔の分布。
    uint32_t width = 0; ///< 描画解像度の幅 [px]。
    uint32_t height = 0; ///< 描画解像度の高さ [px]。
    uint64_t sceneGeneration = 0; ///< 採取時のシーン世代。
    bool renderingMetadataAvailable = false; ///< 解像度などの描画条件を取得できたなら true。
    bool renderingConditionsChanged = false; ///< 採取中に描画条件が変わったなら true。
};
struct PerformanceBenchmarkComparison {
    bool comparable = false; ///< 差分を公開できるなら true。false なら warnings に理由がある。
    double cpuP50DeltaMs = 0.0; ///< CPU 中央値の差 (candidate - reference) [ms]。
    double cpuP95DeltaMs = 0.0; ///< CPU 95 パーセンタイルの差 (candidate - reference) [ms]。
    std::vector<std::string> warnings; ///< 比較できない理由の一覧。
};
/// @note 欠落・未完了・条件未宣言・異なる収集範囲を警告し、その場合は差分を公開しない。
PerformanceBenchmarkComparison ComparePerformanceBenchmarks(const PerformanceBenchmarkReport& reference,
    const PerformanceBenchmarkReport& candidate);
/// @note main thread の完成済み frame 境界を採る。C# callback の測定区間との一致は呼出元が調整する。
/// @note Start で scalar 領域を予約し、Feed は sample/descriptor をコピーせず追加確保もしない。
class PerformanceBenchmarkCapture {
public:
    bool Start(std::string label, size_t warmupFrames, size_t sampleFrames, const profiler::PerformanceSnapshot& baseline,
        PerformanceBenchmarkConditions conditions = {});
    /// @brief 現在までの採取結果を report として返す。
    /// @return 採取中でも途中経過を返す。
    [[nodiscard]] PerformanceBenchmarkReport Report() const;
    void Feed(const profiler::PerformanceSnapshot& snapshot, const renderer::RenderDebugOverlay::Snapshot& rendering,
        bool recordingRequested = true);
    /// @brief 採取を中止して状態を CANCELLED にする。
    /// @return 採取中だった場合のみ true。
    bool Cancel();
    /// @brief ウォームアップまたは採取中かを返す。
    [[nodiscard]] bool IsActive() const;
    [[nodiscard]] const std::string& Label() const { return m_label; }
    [[nodiscard]] const PerformanceBenchmarkStatus& Status() const { return m_status; }
    [[nodiscard]] const std::vector<PerformanceBenchmarkRow>& Rows() const { return m_rows; }
    /// @note nearest-rank percentile は有限かつ非負の available 値だけで計算する。標本欠落は Status と各 row に残す。
    [[nodiscard]] const PerformanceBenchmarkDistribution& CpuSummary() const { return m_cpuSummary; }
    [[nodiscard]] const PerformanceBenchmarkDistribution& WallSummary() const { return m_wallSummary; }
    /// @note Physics は完全な frame だけ集計し、零 step の frame は frameMs のみに含める。
    [[nodiscard]] const PhysicsBenchmarkSummary& PhysicsSummary() const { return m_physicsSummary; }
private:
    std::string m_label; ///< benchmark の表示名。
    PerformanceBenchmarkConditions m_conditions; ///< 呼出元が宣言した実行条件。
    profiler::PerformanceCaptureFilter m_captureFilter; ///< 採取に使う sample フィルター。
    uint32_t m_width = 0; ///< 基準 frame の描画幅 [px]。
    uint32_t m_height = 0; ///< 基準 frame の描画高さ [px]。
    uint64_t m_sceneGeneration = 0; ///< 基準 frame のシーン世代。
    bool m_renderingMetadataAvailable = false; ///< 描画条件を取得できたなら true。
    bool m_renderingConditionsChanged = false; ///< 採取中に描画条件が変わったなら true。
    PerformanceBenchmarkStatus m_status; ///< 採取の進行状態。
    std::vector<PerformanceBenchmarkRow> m_rows; ///< 採取した frame ごとの行。
    std::vector<double> m_cpuTimings; ///< CPU frame 経過時間の標本 [ms]。Start で領域を予約する。
    std::vector<double> m_wallTimings; ///< 壁時計 frame 間隔の標本 [ms]。Start で領域を予約する。
    PerformanceBenchmarkDistribution m_cpuSummary; ///< CPU 標本の分布。
    PerformanceBenchmarkDistribution m_wallSummary; ///< 壁時計標本の分布。
    std::array<std::vector<double>, PHYSICS_BENCHMARK_SCOPE_COUNT> m_physicsFrameTimings; ///< 物理スコープ別の frame あたり時間の標本 [ms]。
    std::array<std::vector<double>, PHYSICS_BENCHMARK_SCOPE_COUNT> m_physicsPerStepTimings; ///< 物理スコープ別の step あたり時間の標本 [ms]。
    PhysicsBenchmarkSummary m_physicsSummary; ///< 物理スコープ別の集計結果。
    uint64_t m_lastSession = 0; ///< 最後に受け取った capture session ID。
    uint64_t m_lastSerial = 0; ///< 最後に受け取ったフレーム通し番号。順序の検証に使う。
    bool m_hasBaseline = false; ///< Start で基準 snapshot を受け取っていれば true。
    bool m_hasAcceptedFrame = false; ///< Feed で frame を 1 つ以上受理していれば true。
};
enum class ScriptProfileGroup { TYPE, CALLBACK_KIND, INSTANCE };
struct ScriptProfileFilter {
    std::string name; ///< スクリプト名による絞り込み。空なら無条件。
    std::string type; ///< スクリプト型名による絞り込み。空なら無条件。
    std::string instance; ///< インスタンス名による絞り込み。空なら無条件。
    std::string callback; ///< コールバック名による絞り込み。空なら無条件。
    std::string mode; ///< 実行モードによる絞り込み。空なら無条件。
    uint64_t sceneGeneration = 0; ///< シーン世代による絞り込み。0 なら無条件。
};
struct ScriptProfileRow {
    scene::ScriptProfileDescriptor descriptor; ///< 行の識別情報。
    scene::ScriptProfileContext context; ///< 行の実行コンテキスト。
    uint64_t calls = 0; ///< 呼び出し回数。
    uint64_t faults = 0; ///< 失敗した呼び出し回数。
    uint64_t completedCalls = 0; ///< 完了した呼び出し回数。
    uint64_t validFrames = 0; ///< 集計に使った frame 数。
    uint64_t excludedFrames = 0; ///< 集計から除いた frame 数。
    double inclusiveMs = 0.0; ///< 子の呼び出しを含む合計時間 [ms]。
    double selfMs = 0.0; ///< 子の呼び出しを除く合計時間 [ms]。selfAvailable が false なら無効。
    double maxCallMs = 0.0; ///< 1 回の呼び出しの最大時間 [ms]。
    double peakFrameMs = 0.0; ///< 1 frame あたりの最大合計時間 [ms]。
    double faultElapsedMs = 0.0; ///< 失敗した呼び出しの経過時間 [ms]。
    double avgPerCallMs = 0.0; ///< 呼び出し 1 回あたりの平均時間 [ms]。
    double avgPerFrameMs = 0.0; ///< frame 1 つあたりの平均時間 [ms]。
    double share = 0.0; ///< 全体に占める割合。shareAvailable が false なら無効。
    bool selfAvailable = true; ///< selfMs が有効なら true。
    bool shareAvailable = true; ///< share が有効なら true。
};
/// @brief Performance / Script / Memory の履歴と benchmark 採取を持つ。EditorApp が所有し EditorContext::profilerHistory へ渡す。
/// @note 履歴バイト予算はこのオブジェクト内で 3 履歴が共有する。Reset で全採取と履歴を初期状態へ戻す。
class ProfilerHistoryStore {
public:
    ProfilerHistoryStore();
    /// @brief 履歴と benchmark 採取を破棄する。
    ~ProfilerHistoryStore();
    ProfilerHistoryStore(const ProfilerHistoryStore&) = delete;
    ProfilerHistoryStore& operator=(const ProfilerHistoryStore&) = delete;

    [[nodiscard]] PerformanceHistory& Performance() { return m_performance; }
    [[nodiscard]] ScriptHistory& Script() { return m_script; }
    [[nodiscard]] MemoryHistory& Memory() { return m_memory; }
    [[nodiscard]] const PerformanceHistory& Performance() const { return m_performance; }
    [[nodiscard]] const ScriptHistory& Script() const { return m_script; }
    [[nodiscard]] const MemoryHistory& Memory() const { return m_memory; }

    [[nodiscard]] bool IsMemoryRecording() const { return m_memoryRecording; }
    /// @brief Memory 履歴の採取を開始・停止する。
    /// @param[in] recording true なら採取する。
    void SetMemoryRecording(bool recording);
    /// @brief Memory 履歴を空にする。
    void ClearMemory();
    /// @brief Performance 履歴を空にする。
    void ClearPerformance();
    /// @brief Script 履歴を空にする。
    void ClearScript();

    /// @note 各 session/serial を一度だけ採る。選択中の値と DLL 内文字列を共有しない。
    void Tick(EditorContext& ctx);
    /// @brief 採取と履歴をすべて初期状態へ戻す。
    void Reset();

    [[nodiscard]] PerformanceBenchmarkCapture& Benchmark() { return m_benchmark; }
    [[nodiscard]] const PerformanceBenchmarkCapture& Benchmark() const { return m_benchmark; }
    /// @note recording が停止中なら測定の間だけ有効化し、終了時に元の停止状態へ戻す。
    bool StartBenchmark(std::string label, size_t warmupFrames, size_t sampleFrames,
        PerformanceBenchmarkConditions conditions = {});
    bool SetBenchmarkReference();
    [[nodiscard]] const PerformanceBenchmarkReport* BenchmarkReference() const;
    bool CancelBenchmark();

    [[nodiscard]] PassiveFrameElapsedCapture& PassiveCapture();
    [[nodiscard]] const PassiveFrameElapsedCapture& PassiveCapture() const;
    bool StartPassive(EditorContext& ctx, std::string label, size_t warmup, size_t samples,
        PassiveFrameElapsedConditions conditions);
    bool CancelPassive();
    bool SetPassiveReference();
    [[nodiscard]] const PassiveFrameElapsedReport* PassiveReference() const;

private:
    template<class Snapshot> bool EvictOne(ProfilerCaptureHistory<Snapshot>& history);
    template<class Snapshot> void Capture(ProfilerCaptureHistory<Snapshot>& history, Snapshot snapshot);
    template<class Snapshot> void ClearHistory(ProfilerCaptureHistory<Snapshot>& history);
    bool EvictOldest();
    void RestoreBenchmarkRecording();

    PerformanceHistory m_performance; ///< CPU / 描画の履歴。
    ScriptHistory m_script; ///< Script の履歴。
    MemoryHistory m_memory; ///< Memory の履歴。
    PerformanceBenchmarkCapture m_benchmark; ///< 同条件 benchmark の採取。
    std::unique_ptr<PassiveFrameElapsedState> m_passive; ///< passive 採取と基準 report。
    std::optional<PerformanceBenchmarkReport> m_benchmarkReference; ///< 比較基準に保持した benchmark report。
    bool m_benchmarkEnabledRecording = false; ///< benchmark が recording を有効化したので終了時に戻す。
    bool m_memoryRecording = true; ///< Memory 履歴を採るか。
    uint64_t m_memorySession = 1; ///< Memory 履歴の採取 session。
    size_t m_historyBytes = 0; ///< 3 履歴が保持する snapshot の合計バイト。
};
std::vector<ScriptProfileRow> AggregateScriptProfiles(
    const std::vector<const scene::ScriptProfileSnapshot*>& frames,
    ScriptProfileGroup group, const ScriptProfileFilter& filter = {});
bool MatchesScriptProfile(const scene::ScriptProfileDescriptor& descriptor,
                          const scene::ScriptProfileContext& context,
                          const ScriptProfileFilter& filter);
const scene::ScriptProfileDescriptor* FindScriptDescriptor(const scene::ScriptProfileSnapshot& snapshot, uint64_t key);
const scene::ScriptProfileContext* FindScriptContext(const scene::ScriptProfileSnapshot& snapshot, uint64_t key);
}
