/// @file    ProfilerFrameSelection.hpp
/// @brief   収集側の履歴から、画面が見るフレームを選ぶ計算。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Editor/Profiler/ProfilerHistory.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace fbzz::editor::detail {

/// @brief 収集側の履歴を、画面用の履歴へ写す。
/// @tparam Snapshot 1 フレームのスナップショットの型。
/// @param[in] live 収集側の履歴。固定中も新しいフレームが増え続ける。
/// @param[in,out] view 画面用の履歴。固定中は、固定した時点のフレームの列を保つ。
/// @note 固定中に列が流れると、選んだフレームの前後を見比べられない。固定した時点の列を画面側で持ち続ける。
/// @note 複製するのは所有ポインターだけで、スナップショットの中身は共有する。
template<class Snapshot>
void CopyHistoryForView(const ProfilerCaptureHistory<Snapshot>& live, ProfilerCaptureHistory<Snapshot>& view)
{
    const auto holds = [&live](const auto& frames) {
        return std::find(frames.begin(), frames.end(), live.selected) != frames.end();
    };
    // 固定した後に届いたフレームが選ばれたときだけ、それを含む新しい列へ取り直す。
    const bool selectedAfterFreeze = !holds(view.frames) && holds(live.frames);
    if (!live.frozen || !view.frozen || selectedAfterFreeze) {
        view.frames = live.frames;
    }
    view.selected = live.selected;
    view.spike = live.spike;
    view.lastSession = live.lastSession;
    view.lastSerial = live.lastSerial;
    view.historyEvictedFrameCount = live.historyEvictedFrameCount;
    view.frozen = live.frozen;
    view.budgetBlocked = live.budgetBlocked;
}

/// @brief 指定した番号のフレームを返す。無ければ、それより前で最も新しいフレームを返す。
/// @tparam Snapshot 1 フレームのスナップショットの型。
/// @param[in] history 探す履歴。
/// @param[in] serial アプリケーションフレームの通し番号。
/// @return 見つかったフレーム。該当するものが無ければ nullptr。
template<class Snapshot>
[[nodiscard]] std::shared_ptr<const Snapshot> FrameAtOrBefore(const ProfilerCaptureHistory<Snapshot>& history, uint64_t serial)
{
    std::shared_ptr<const Snapshot> result;
    for (const auto& frame : history.frames) {
        const bool newer = !result || frame->applicationFrameSerial > result->applicationFrameSerial;
        if (frame->applicationFrameSerial <= serial && newer) {
            result = frame;
        }
    }
    return result;
}

/// @brief フレームの開始から次のフレームの開始までの時間 [ms] を求める。
/// @param[in] frame 対象のフレーム。
/// @param[in] next 履歴で次に並ぶフレーム。
/// @return 所要時間。続いたフレームでない、または計測できていなければ空。
/// @note wallFrameIntervalMs は «直前のフレームの開始から» の間隔なので、あるフレームの所要時間は次のフレームが持つ。
[[nodiscard]] std::optional<double> FrameDurationMs(const profiler::PerformanceSnapshot& frame, const profiler::PerformanceSnapshot& next);

/// @brief 履歴の各フレームの所要時間 [ms] を、frames と同じ並びで返す。
/// @param[in] history CPU と描画の履歴。
/// @return 所要時間。次のフレームが無く確定していないものは、メインスレッドの経過時間で代える。
[[nodiscard]] std::vector<float> FrameDurationsMs(const PerformanceHistory& history);

/// @brief 選んだフレームに対応する GPU 計測。
struct FrameGpu {
    std::shared_ptr<const PerformanceCapture> owner; ///< snapshot の寿命を保つキャプチャ。
    const renderer::GpuProfilerSnapshot* snapshot = nullptr; ///< GPU 計測。無ければ nullptr。
    uint64_t age = 0; ///< 選んだフレームより何フレーム前の計測か。0 は同じフレーム。
};

/// @brief 選んだフレームの GPU 計測を探す。GPU の結果は数フレーム遅れて届くため、後のキャプチャも見る。
/// @param[in] history CPU と描画の履歴。
/// @return 同じフレームの計測。まだ届いていなければ、選んだフレームの時点で最新の計測。
[[nodiscard]] FrameGpu ResolveFrameGpu(const PerformanceHistory& history);

} // namespace fbzz::editor::detail
