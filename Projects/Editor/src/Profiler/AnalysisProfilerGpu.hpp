/// @file    AnalysisProfilerGpu.hpp
/// @brief   共有する GPU 表示の要約と、同名の区間を明示して集計する処理。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once

#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace fbzz::editor::detail {

struct GpuDisplaySummary {
    bool passSumAvailable = false; ///< パス別の合計 GPU 時間を求められたか。
    bool totalAvailable = false; ///< フレーム全体の GPU 時間を求められたか。
    bool partial = false; ///< 一部の区間が測定できていないか。
    bool ageAvailable = false; ///< 測定結果の経過フレーム数が有効か。
    double passSumMs = 0.0; ///< パス別の GPU 時間の合計 [ms]。
    double totalMs = 0.0; ///< フレーム全体の GPU 時間 [ms]。
    size_t measuredIntervals = 0; ///< 測定できた区間の数。
    size_t unavailableIntervals = 0; ///< 測定できなかった区間の数。
    uint64_t youngestAge = 0; ///< 最も新しい測定結果の経過フレーム数。
    uint64_t oldestAge = 0; ///< 最も古い測定結果の経過フレーム数。
};

/// @note グループは、名前とソースのメタデータが完全に同じ観測区間の合計であり、GPU フレーム全体の合計ではない。
/// @note source は呼び出し側が所有するスナップショットを指す。グループを使う間はスナップショットを保持すること。
struct GpuPassGroup {
    const renderer::GpuPassProfile* source = nullptr; ///< 代表パスのプロファイル。呼び出し側のスナップショットを参照する。
    size_t intervalCount = 0; ///< グループに含まれる区間の数。
    size_t measuredIntervals = 0; ///< そのうち測定できた区間の数。
    double gpuMs = 0.0; ///< グループの GPU 時間の合計 [ms]。
    bool available = false; ///< グループの GPU 時間が有効か。
    bool partial = false; ///< 一部の区間が測定できていないか。
};

/// @brief パスの GPU 時間が、スナップショットと同じ物理フレームで測定済みか。
/// @param[in] snapshot GPU プロファイルのスナップショット。
/// @param[in] pass 調べるパス。
/// @return 対応環境で測定でき、値が有限で非負、物理フレームとデバイス世代がスナップショットと一致すれば true。
[[nodiscard]] bool IsGpuPassMeasured(const renderer::GpuProfilerSnapshot& snapshot, const renderer::GpuPassProfile& pass);
/// @brief スナップショットの合計時間・パス別の合計・経過フレーム数を表示用にまとめる。
/// @param[in] snapshot GPU プロファイルのスナップショット。
/// @param[in] applicationSerial 表示するアプリケーションフレームの通し番号。測定結果の経過フレーム数の基準。
/// @return 表示用の集計。測れなかった値は対応する有効フラグが false。
[[nodiscard]] GpuDisplaySummary SummarizeGpuDisplay(const renderer::GpuProfilerSnapshot& snapshot, uint64_t applicationSerial);
/// @brief 同名で同じメタデータのパスを 1 つのグループに集計する。
/// @param[in] snapshot GPU プロファイルのスナップショット。呼び出し側がグループより長く保持する。
/// @return グループの一覧。最初に現れた順。
[[nodiscard]] std::vector<GpuPassGroup> BuildGpuPassGroups(const renderer::GpuProfilerSnapshot& snapshot);
/// @brief パスの履歴を同一視するための系列キーを作る。
/// @param[in] pass 対象のパス。
/// @return 名前、デバイス世代、ビュー、出力の寸法などを含む文字列。
/// @note 履歴の系列の同一性にはソースのフレーム通し番号を含めない。
[[nodiscard]] std::string GpuPassSeriesKey(const renderer::GpuPassProfile& pass);

/// @note 表示キーは、意味の同じ系列の中で安定したソースのスロット番号を使う。
struct GpuDisplayRow {
    std::string key; ///< 表示行を識別するキー。
    std::string seriesKey; ///< 履歴の系列を識別するキー。
    renderer::GpuPassProfile source; ///< パスのプロファイル。
    size_t intervalCount = 0; ///< 行に含まれる区間の数。
    size_t measuredIntervals = 0; ///< そのうち測定できた区間の数。
    double gpuMs = 0.0; ///< GPU 時間 [ms]。
    bool available = false; ///< GPU 時間が有効か。
    bool partial = false; ///< 一部の区間が測定できていないか。
    [[nodiscard]] size_t DynamicBytes() const { return key.capacity() + seriesKey.capacity() + source.name.capacity() + 3; }
};
/// @brief スナップショットを表示行へ変換する。新しいアプリケーションフレームのグループから順に並べる。
/// @param[in] snapshot GPU プロファイルのスナップショット。
/// @return 表示行の一覧。非対応または利用不可なら空。
[[nodiscard]] std::vector<GpuDisplayRow> BuildGpuDisplayRows(const renderer::GpuProfilerSnapshot& snapshot);

struct GpuHistoryDisplaySample {
    uint64_t observedSerial = 0; ///< 観測したフレームの通し番号。
    uint64_t applicationSerial = 0; ///< 対応するアプリケーションフレームの通し番号。
    uint64_t physicalSerial = 0; ///< 実際に測定したフレームの通し番号。
    float ms = 0.0f; ///< GPU 時間 [ms]。
    size_t intervalCount = 0; ///< 区間の数。
    size_t measuredIntervals = 0; ///< 測定できた区間の数。
    bool partial = false; ///< 一部の区間が測定できていないか。
};
/// @brief 観測したフレームごとの GPU 時間の点列を作る。
/// @param[in] samples 測定済みの標本。
/// @param[in] observedFrames 観測したフレームの通し番号。
/// @return 観測順の点列。
/// @note 新しく測定したソースが無い観測は NaN の欠損点にする。非同期に繰り返し届く同じ結果は測り直さない。
[[nodiscard]] std::vector<GpuHistoryDisplaySample> BuildGpuObservationPlot(
    const std::vector<GpuHistoryDisplaySample>& samples, const std::deque<uint64_t>& observedFrames);

} // namespace fbzz::editor::detail
