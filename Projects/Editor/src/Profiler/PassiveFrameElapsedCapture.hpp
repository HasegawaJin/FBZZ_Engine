/// @file    PassiveFrameElapsedCapture.hpp
/// @brief   プロファイラーを両方止めた状態で、アプリケーションのフレーム境界ごとの経過時間だけを採取する。
/// @author  Hasegawa Jin
/// @date    2026-10-13
#pragma once
#include <ApplicationFrameElapsedObserver.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::editor {

inline constexpr const char* PASSIVE_FRAME_ELAPSED_MODE = "application-frame-elapsed/passive-v1";
enum class PassiveFrameElapsedFailure { NONE, MODE_CHANGED, SESSION_CHANGED, FRAME_ORDER_CHANGED, PLAY_CHANGED };
struct PassiveFrameElapsedConditions {
    std::string scenario, camera, configuration, runtimeHash, scenarioHash; ///< シナリオ名、カメラ、構成、実行時ハッシュ、シナリオハッシュ。比較可能かの判定に使う。
    bool operator==(const PassiveFrameElapsedConditions&) const = default; ///< 全条件の等値比較。
};
struct PassiveFrameElapsedStatus {
    PerformanceBenchmarkState state = PerformanceBenchmarkState::IDLE; ///< 採取の状態。
    PassiveFrameElapsedFailure failure = PassiveFrameElapsedFailure::NONE; ///< 失敗の理由。成功中は NONE。
    uint64_t observerSessionId = 0, missingFrameCount = 0, missingPublicationCount = 0; ///< 観測セッションの ID、欠落したフレーム数、欠落した公開の数。
    size_t warmupFrames = 0, warmedFrames = 0, sampleFrames = 0, capturedFrames = 0; ///< ウォームアップのフレーム数、消化済みウォームアップ数、採取フレーム数、採取済みフレーム数。
    size_t incompleteFrames = 0, missingRenderingMetadataFrames = 0; ///< 不完全だったフレーム数と、描画メタデータが欠けたフレーム数。
    size_t missingWarmupRenderingMetadataFrames = 0; ///< 描画メタデータが欠けたウォームアップのフレーム数。
};
struct PassiveFrameElapsedRow {
    profiler::detail::ApplicationFrameElapsedSnapshot elapsed; ///< フレームごとの経過時間の計測値。
    renderer::GpuProfilerViewMetadata rendering; ///< フレームの描画メタデータ。
    int drawCalls = 0, triangleCount = 0; ///< 描画の呼び出し数と三角形数。
    bool renderingAvailable = false; ///< 描画メタデータが有効か。
};
/// @note 有効かどうかは passive 報告の契約に属し、個数とは別に確認する。
struct PassiveFrameElapsedDistribution : PerformanceBenchmarkDistribution {
    bool available = false; ///< 分布が有効か。個数とは別に確認する。
};
struct PassiveFrameElapsedReport {
    std::string label; ///< 報告の表示名。
    PassiveFrameElapsedConditions conditions; ///< 採取条件。
    PassiveFrameElapsedStatus status; ///< 採取の状態。
    PassiveFrameElapsedDistribution cpu, wall; ///< CPU 時間の分布と実時間 (壁時計) の分布。
    renderer::GpuProfilerViewMetadata rendering; ///< 採取時の描画メタデータ。
    bool renderingMetadataAvailable = false, renderingConditionsChanged = false; ///< 描画メタデータが有効か、採取中に描画条件が変わったか。
    bool failureFrameAvailable = false; ///< 失敗したフレームを記録しているか。
    profiler::detail::ApplicationFrameElapsedModeWitness baselineMode; ///< 採取開始時の計測モードの証跡。
    profiler::detail::ApplicationFrameElapsedSnapshot failureFrame; ///< 失敗したフレームの計測値。
};

/// @note Start は上限付きのスカラー値の領域だけを確保し、Feed はスコープ・記述子・配列のスナップショットを複製しない。
class PassiveFrameElapsedCapture {
public:
    /// @brief 採取を開始できる条件を満たすか。
    /// @param[in] label 報告の表示名。空でなく 256 文字以内。
    /// @param[in] warmup ウォームアップのフレーム数。60000 以下。
    /// @param[in] samples 採取するフレーム数。1 以上 60000 以下。
    /// @param[in] conditions 採取条件。各文字列は長さの上限内で、ハッシュは空か 64 桁の 16 進数。
    /// @return 採取中でなく、全ての条件が範囲内なら true。
    [[nodiscard]] bool CanStart(const std::string& label, size_t warmup, size_t samples,
        const PassiveFrameElapsedConditions& conditions) const;
    /// @brief 採取を開始する。以前の報告と行は捨てる。
    /// @param[in] label 報告の表示名。
    /// @param[in] warmup ウォームアップのフレーム数。
    /// @param[in] samples 採取するフレーム数。
    /// @param[in] observerSession 観測セッションの ID。0 は不可。
    /// @param[in] baseline 開始時の計測モードの証跡。全て停止中であること。
    /// @param[in] conditions 採取条件。
    /// @return 開始できたら true。条件を満たさない、セッションが 0、計測モードが停止中でなければ false。
    bool Start(std::string label, size_t warmup, size_t samples, uint64_t observerSession,
        profiler::detail::ApplicationFrameElapsedModeWitness baseline, PassiveFrameElapsedConditions conditions = {});
    /// @brief 1 フレームぶんの経過時間を受け取り、ウォームアップの消化か採取を進める。
    /// @param[in] elapsed アプリケーションのフレーム境界で測った経過時間。
    /// @param[in] rendering 同じフレームの描画デバッグ情報。
    /// @param[in] playing Play 中か。false なら PLAY_CHANGED で失敗する。
    /// @note 計測モードの変化、セッションの変化、フレーム順序の乱れを検出すると FAILED になる。採取中でなければ何もしない。
    void Feed(const profiler::detail::ApplicationFrameElapsedSnapshot& elapsed,
        const renderer::RenderDebugOverlay::Snapshot& rendering, bool playing = true);
    /// @brief 採取を中止する。
    /// @return 採取中だったら true。
    bool Cancel();
    /// @return ウォームアップ中または採取中なら true。
    [[nodiscard]] bool IsActive() const;
    [[nodiscard]] const PassiveFrameElapsedReport& Report() const { return m_report; }
    [[nodiscard]] const PassiveFrameElapsedStatus& Status() const { return m_report.status; }
    [[nodiscard]] const std::vector<PassiveFrameElapsedRow>& Rows() const { return m_rows; }
private:
    /// @brief 採取を失敗として終え、失敗したフレームの計測値を報告へ残す。
    /// @param[in] failure 失敗の理由。
    /// @param[in] frame 失敗したフレームの計測値。
    void Fail(PassiveFrameElapsedFailure failure, const profiler::detail::ApplicationFrameElapsedSnapshot& frame);
    PassiveFrameElapsedReport m_report; ///< 採取中の報告。
    profiler::detail::ApplicationFrameElapsedModeWitness m_baseline; ///< 採取開始時の計測モードの証跡。
    std::vector<PassiveFrameElapsedRow> m_rows; ///< 採取したフレームごとの行。
    std::vector<double> m_cpuTimings, m_wallTimings; ///< CPU 時間と実時間の計測値の列 [ms]。
    uint64_t m_lastSerial = 0, m_lastOrdinal = 0; ///< 最後に受け取ったフレームの通し番号と順序番号。
    bool m_hasFrame = false; ///< フレームを 1 件以上受け取ったか。
};
/// @brief ProfilerHistoryStore が持つ passive 採取と基準 report。
struct PassiveFrameElapsedState {
    PassiveFrameElapsedCapture capture; ///< 採取器。
    std::optional<PassiveFrameElapsedReport> reference; ///< 基準とする報告。無ければ空。
};
/// @brief passive 報告が比較の対象にできる状態か。
/// @param[in] report 調べる報告。
/// @return 計測モードが停止中で、失敗・欠落・不完全なフレーム・描画メタデータの欠落が無く、全ての採取条件と両方の分布が揃って完了していれば true。
/// @note 強い型の passive 報告は、ネイティブのベンチマーク報告の代わりにはならない。
[[nodiscard]] bool IsPassiveFrameElapsedEligible(const PassiveFrameElapsedReport& report);
/// @brief 2 つの passive 報告を比較できるか。
/// @param[in] reference 基準の報告。
/// @param[in] candidate 比べる報告。
/// @return 両方が比較の対象にできて、シナリオ・カメラ・構成・シナリオのハッシュ・描画条件・フレーム数が一致すれば true。
[[nodiscard]] bool ArePassiveFrameElapsedComparable(const PassiveFrameElapsedReport& reference,
    const PassiveFrameElapsedReport& candidate);

} // namespace fbzz::editor
