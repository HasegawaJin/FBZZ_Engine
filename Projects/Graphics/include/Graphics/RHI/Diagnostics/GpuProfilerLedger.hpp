/// @file    GpuProfilerLedger.hpp
/// @brief   GPU 提出フェンスに結び付けた計測領域の純粋な台帳。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once

#include "GpuProfiler.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

namespace fbzz::renderer {

/// @note フェンス完了の観測だけを入力とし、GPU の待機・同期読み戻しを行わない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
class GpuProfilerLedger {
public:
    /// @note Scene/Game の約 60 区間に余裕を持たせ、超過は引き続き partial として公開する。
    static constexpr uint32_t MAX_PASSES = 128;
    /// @note 1 フレームに提出する描画コマンドリストの上限。非同期コンピュートとの合流でリストを割るたびに 1 本増える。
    static constexpr uint32_t MAX_COMMAND_LISTS = 32;

    /// @brief 全スロットのパス用とコマンドリスト用を合わせた timestamp の個数。クエリヒープの大きさに使う。
    /// @param[in] slotCount 台帳のスロット数。
    [[nodiscard]] static constexpr uint32_t TimestampCount(uint32_t slotCount)
    {
        return slotCount * (MAX_PASSES + MAX_COMMAND_LISTS) * 2;
    }

    explicit GpuProfilerLedger(uint32_t slotCount = 2) : m_frames(slotCount) {}

    void Reset(uint64_t deviceEpoch, bool supported)
    {
        for (auto& frame : m_frames) {
            frame = {};
        }
        m_activeSlot = INVALID_SLOT;
        m_lastBegunSerial = 0;
        m_deviceEpoch = deviceEpoch;
        m_supported = supported;
        m_snapshot = {};
        m_snapshot.supported = supported;
        m_snapshot.deviceEpoch = deviceEpoch;
    }

    /// @return 未回収の領域・重複 serial・別 device 世代では false。既存領域を変更しない。
    bool BeginFrame(uint32_t slot, uint64_t physicalFrameSerial, uint64_t deviceEpoch)
    {
        if (!m_supported || slot >= m_frames.size() || m_activeSlot != INVALID_SLOT
            || m_frames[slot].state != State::EMPTY || deviceEpoch != m_deviceEpoch
            || physicalFrameSerial == 0 || physicalFrameSerial <= m_lastBegunSerial) {
            return false;
        }
        auto& frame = m_frames[slot];
        frame = {};
        frame.state = State::RECORDING;
        frame.serial = physicalFrameSerial;
        frame.complete = true;
        m_activeSlot = slot;
        m_lastBegunSerial = physicalFrameSerial;
        return true;
    }

    bool BeginView(const GpuProfilerViewMetadata& metadata)
    {
        auto* frame = RecordingFrame();
        if (!frame) {
            return false;
        }
        if (frame->viewOpen || frame->passOpen || metadata.width == 0 || metadata.height == 0) {
            frame->complete = false;
            return false;
        }
        frame->metadata = metadata;
        frame->viewOpen = true;
        return true;
    }

    void EndView()
    {
        auto* frame = RecordingFrame();
        if (!frame) {
            return;
        }
        if (!frame->viewOpen) {
            frame->complete = false;
        }
        DiscardOpenPass(*frame);
        frame->viewOpen = false;
    }

    /// @return 記録可能なときだけ true。outIndex は全領域の timestamp 配列内の添字。
    bool BeginPass(std::string_view name, uint32_t& outIndex)
    {
        outIndex = INVALID_SLOT;
        auto* frame = RecordingFrame();
        if (!frame) {
            return false;
        }
        if (!frame->viewOpen || frame->passOpen || frame->count == MAX_PASSES) {
            frame->complete = false;
            IncrementDropped(*frame);
            return false;
        }
        frame->names[frame->count] = name;
        frame->views[frame->count] = frame->metadata;
        frame->passOpen = true;
        outIndex = (m_activeSlot * MAX_PASSES + frame->count) * 2;
        return true;
    }

    bool EndPass(std::string_view name, uint32_t& outIndex)
    {
        outIndex = INVALID_SLOT;
        auto* frame = RecordingFrame();
        if (!frame) {
            return false;
        }
        if (!frame->passOpen) {
            frame->complete = false;
            return false;
        }
        if (frame->names[frame->count] != name) {
            DiscardOpenPass(*frame);
            return false;
        }
        outIndex = (m_activeSlot * MAX_PASSES + frame->count) * 2 + 1;
        frame->passOpen = false;
        ++frame->count;
        return true;
    }

    /// @note command-list 境界を跨ぐ等、比較できない区間だけを破棄して完成済み区間は保持する。
    bool CancelOpenPass()
    {
        auto* frame = RecordingFrame();
        if (!frame || !frame->passOpen) {
            return false;
        }
        DiscardOpenPass(*frame);
        return true;
    }

    /// @brief 描画コマンドリスト 1 本の計測を始める。リストの最初の命令として timestamp を記録すること。
    /// @param[out] outIndex 全領域の timestamp 配列内の添字。false のときは無効値。
    /// @return 記録可能なときだけ true。閉じ忘れと上限超過では、このフレームの合計時間を未計測にする。
    /// @note 別リストの timestamp 同士は比較できないため、区間は必ず 1 本のリストの中で閉じる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing Timing
    bool BeginCommandList(uint32_t& outIndex)
    {
        outIndex = INVALID_SLOT;
        auto* frame = RecordingFrame();
        if (!frame) {
            return false;
        }
        if (frame->listOpen || frame->listCount == MAX_COMMAND_LISTS) {
            frame->listsComplete = false;
            return false;
        }
        frame->listOpen = true;
        outIndex = FirstCommandListTimestamp(m_activeSlot) + frame->listCount * 2;
        return true;
    }

    /// @brief BeginCommandList で始めた計測を閉じる。リストを Close する直前に timestamp を記録すること。
    /// @param[out] outIndex 全領域の timestamp 配列内の添字。false のときは無効値。
    /// @return 開いている区間があるときだけ true。
    bool EndCommandList(uint32_t& outIndex)
    {
        outIndex = INVALID_SLOT;
        auto* frame = RecordingFrame();
        if (!frame || !frame->listOpen) {
            return false;
        }
        outIndex = FirstCommandListTimestamp(m_activeSlot) + frame->listCount * 2 + 1;
        frame->listOpen = false;
        ++frame->listCount;
        return true;
    }

    /// @brief slot のコマンドリスト用 timestamp の先頭。パス用の領域の後ろに全スロットぶんをまとめて置く。
    /// @param[in] slot フレームスロットの番号。
    [[nodiscard]] uint32_t FirstCommandListTimestamp(uint32_t slot) const
    {
        return (static_cast<uint32_t>(m_frames.size()) * MAX_PASSES + slot * MAX_COMMAND_LISTS) * 2;
    }

    /// @brief slot で計測し終えたコマンドリストの本数。Resolve する範囲に使う。
    /// @param[in] slot フレームスロットの番号。
    /// @return 計測し終えた本数。範囲外の slot では 0。
    [[nodiscard]] uint32_t CommandListCount(uint32_t slot) const
    {
        return slot < m_frames.size() ? m_frames[slot].listCount : 0;
    }

    /// @note Begin/End が揃った範囲だけを Resolve する。未終了 query を読み戻さない。
    uint32_t FinishFrame()
    {
        auto* frame = RecordingFrame();
        if (!frame) {
            return 0;
        }
        if (frame->viewOpen) {
            frame->complete = false;
        }
        DiscardOpenPass(*frame);
        frame->viewOpen = false;
        if (frame->listOpen) {
            // 終了時刻の無いリストを残したまま合計すると実際より短く見えるため、合計ごと未計測にする。
            frame->listOpen = false;
            frame->listsComplete = false;
        }
        frame->state = State::FINISHED;
        const uint32_t count = frame->count;
        m_activeSlot = INVALID_SLOT;
        return count;
    }

    /// @note actualFence は query Resolve を含む最後の command list を提出した後の Signal 値。
    /// @param[in] barriers このフレームに出したバリアの数。GPU が終えたときに、パスの時間と一緒に公開する。
    /// @return fence 0 / UINT64_MAX は提出失敗として領域を破棄し false。以前の公開結果は維持する。
    bool SubmitFrame(uint32_t slot, uint64_t actualFence, const GpuBarrierStats& barriers = {})
    {
        if (slot >= m_frames.size() || m_frames[slot].state != State::FINISHED) {
            return false;
        }
        auto& frame = m_frames[slot];
        if (actualFence == 0 || actualFence == std::numeric_limits<uint64_t>::max()) {
            frame = {};
            return false;
        }
        frame.fence = actualFence;
        frame.barriers = barriers;
        frame.state = State::SUBMITTED;
        return true;
    }

    /// @note 完了した領域を一度だけ回収し、serial が最大の一件だけを公開する。
    /// @note timestamp 0 自体は合法。逆順、欠落、frequency 0 は unavailable とする。
    /// @note completedFence の UINT64_MAX は device removal。Reset まで公開・記録を無効化する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing Timing
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue ID3D12Fence::GetCompletedValue
    void Collect(uint64_t completedFence, std::span<const uint64_t> timestamps, uint64_t frequency)
    {
        if (completedFence == std::numeric_limits<uint64_t>::max()) {
            Reset(m_deviceEpoch, false);
            return;
        }
        for (uint32_t slot = 0; slot < m_frames.size(); ++slot) {
            auto& frame = m_frames[slot];
            if (frame.state != State::SUBMITTED || frame.fence > completedFence) {
                continue;
            }
            if (frame.serial > m_snapshot.physicalFrameSerial) {
                GpuProfilerSnapshot candidate;
                candidate.supported = m_supported;
                candidate.complete = frame.complete && frame.count != 0;
                candidate.physicalFrameSerial = frame.serial;
                candidate.deviceEpoch = m_deviceEpoch;
                candidate.recordedPassCount = frame.count;
                candidate.droppedPassCount = frame.dropped;
                candidate.barriers = frame.barriers;
                candidate.passes.reserve(frame.count);
                for (uint32_t pass = 0; pass < frame.count; ++pass) {
                    GpuPassProfile profile;
                    profile.name = frame.names[pass];
                    profile.metadata = frame.views[pass];
                    profile.physicalFrameSerial = frame.serial;
                    profile.deviceEpoch = m_deviceEpoch;
                    const size_t beginIndex = (static_cast<size_t>(slot) * MAX_PASSES + pass) * 2;
                    if (frequency != 0 && beginIndex + 1 < timestamps.size()
                        && timestamps[beginIndex + 1] >= timestamps[beginIndex]) {
                        const double ms = static_cast<double>(timestamps[beginIndex + 1] - timestamps[beginIndex])
                            * 1000.0 / static_cast<double>(frequency);
                        if (std::isfinite(ms) && ms >= 0.0) {
                            profile.gpuMs = ms;
                            profile.available = true;
                            candidate.available = true;
                        }
                    }
                    candidate.complete = candidate.complete && profile.available;
                    candidate.passes.push_back(std::move(profile));
                }
                candidate.totalGpuTimeAvailable = SumCommandLists(
                    frame, FirstCommandListTimestamp(slot), timestamps, frequency, candidate.totalGpuMs);
                m_snapshot = std::move(candidate);
            }
            frame = {};
        }
    }

    const GpuProfilerSnapshot& GetSnapshot() const { return m_snapshot; }

private:
    static constexpr uint32_t INVALID_SLOT = std::numeric_limits<uint32_t>::max();  ///< スロットが無いことを表す値。
    enum class State { EMPTY, RECORDING, FINISHED, SUBMITTED };
    struct Frame {
        std::array<std::string, MAX_PASSES> names;  ///< 記録したパス名。
        std::array<GpuProfilerViewMetadata, MAX_PASSES> views;  ///< パスごとのビュー情報。
        GpuProfilerViewMetadata metadata;  ///< フレーム全体のビュー情報。
        uint64_t serial = 0;  ///< 物理フレームの通し番号。
        uint64_t fence = 0;  ///< 提出後に完了を待つフェンス値。
        uint32_t count = 0;  ///< 記録したパス数。
        uint32_t dropped = 0;  ///< 上限超過で記録できなかったパス数。
        uint32_t listCount = 0;  ///< 計測し終えた描画コマンドリストの本数。
        GpuBarrierStats barriers;  ///< このフレームに出したバリアの数。
        State state = State::EMPTY;  ///< フレームの記録状態。
        bool complete = false;  ///< 全パスの結果が揃ったか。
        bool viewOpen = false;  ///< ビューの区間が開いているか。
        bool passOpen = false;  ///< パスの区間が開いているか。
        bool listOpen = false;  ///< コマンドリストの区間が開いているか。
        bool listsComplete = true;  ///< 全コマンドリストの開始と終了を記録できたか。
    };

    /// @brief コマンドリストごとの実行時間を足し、描画キューがこのフレームに使った時間を求める。
    /// @param[in] frame 回収するフレーム。
    /// @param[in] first frame のコマンドリスト用 timestamp の先頭。
    /// @param[in] timestamps 全領域の timestamp。
    /// @param[in] frequency 1 秒あたりのカウント数。
    /// @param[out] outMs 合計時間 [ms]。false のときは変更しない。
    /// @return 全リストの時刻が揃い、逆順が無ければ true。1 本でも欠ければ、短く見積もらず false。
    /// @note リストの間の待ち時間は含まない。別キューのコンピュートは重なって走るので、ここへ足さない。
    static bool SumCommandLists(const Frame& frame, size_t first, std::span<const uint64_t> timestamps,
        uint64_t frequency, double& outMs)
    {
        if (!frame.listsComplete || frame.listCount == 0 || frequency == 0
            || first + static_cast<size_t>(frame.listCount) * 2 > timestamps.size()) {
            return false;
        }

        uint64_t ticks = 0;
        for (uint32_t list = 0; list < frame.listCount; ++list) {
            const uint64_t begin = timestamps[first + list * 2];
            const uint64_t end = timestamps[first + list * 2 + 1];
            if (end < begin) {
                return false;
            }
            ticks += end - begin;
        }

        outMs = static_cast<double>(ticks) * 1000.0 / static_cast<double>(frequency);
        return true;
    }

    Frame* RecordingFrame()
    {
        return m_activeSlot < m_frames.size() && m_frames[m_activeSlot].state == State::RECORDING
            ? &m_frames[m_activeSlot] : nullptr;
    }

    static void IncrementDropped(Frame& frame)
    {
        if (frame.dropped != std::numeric_limits<uint32_t>::max()) {
            ++frame.dropped;
        }
    }

    static void DiscardOpenPass(Frame& frame)
    {
        if (!frame.passOpen) {
            return;
        }
        frame.complete = false;
        IncrementDropped(frame);
        frame.passOpen = false;
    }

    std::vector<Frame> m_frames;  ///< フレームインフライトごとの記録枠。
    GpuProfilerSnapshot m_snapshot;  ///< 最新の完了済みスナップショット。
    uint64_t m_lastBegunSerial = 0;  ///< 最後に BeginFrame した物理フレームの通し番号。
    uint64_t m_deviceEpoch = 0;  ///< 現在のデバイスの世代。
    uint32_t m_activeSlot = INVALID_SLOT;  ///< 記録中の枠の番号。無ければ INVALID_SLOT。
    bool m_supported = false;  ///< バックエンドが GPU 計測に対応しているか。
};

} // namespace fbzz::renderer
