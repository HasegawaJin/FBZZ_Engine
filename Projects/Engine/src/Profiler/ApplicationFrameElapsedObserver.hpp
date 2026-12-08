/// @file    ApplicationFrameElapsedObserver.hpp
/// @brief   メインスレッド専用の受動的なフレーム境界の記録と決定的な時間の集計。
/// @author  Hasegawa Jin
/// @date    2026-10-13
#pragma once
#include <Engine/Api.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace fbzz::profiler::detail {

/// @brief フレーム計測が確定した理由。
enum class ApplicationFrameElapsedBoundary : uint8_t { NORMAL, WINDOW_CLOSE, REPLACED_BEGIN, INVALID_CLOCK };

/// @brief 計測の開始時と終了時に観測した記録モード。モードが途中で変わったかの判定に使う。
struct ApplicationFrameElapsedModeWitness {
    bool nativeRecording = false; ///< ネイティブの記録が有効か。
    bool nativeRecordingRequested = false; ///< ネイティブの記録開始が要求済みで、まだ有効になっていないか。
    bool scriptRecording = false; ///< スクリプト側の記録が有効か。
    uint64_t nativeSession = 0; ///< ネイティブ記録のセッション番号。
    uint64_t scriptSession = 0; ///< スクリプト記録のセッション番号。
    uint64_t runtimeEpoch = 0; ///< ランタイムの世代番号。
    uint64_t dllGeneration = 0; ///< ゲーム DLL のロード世代番号。
    /// @brief 全フィールドが等しいか。
    bool operator==(const ApplicationFrameElapsedModeWitness&) const = default;
    /// @brief どの記録も有効でも要求済みでもないか。
    [[nodiscard]] bool IsOff() const { return !nativeRecording && !nativeRecordingRequested && !scriptRecording; }
};

/// @brief 1 フレーム分の計測結果。DLL 境界を越えるため trivially copyable かつ標準レイアウトに保つ。
struct ApplicationFrameElapsedSnapshot {
    uint64_t observerSessionId = 0; ///< 観測セッションの ID。Arm() が返した値。
    uint64_t applicationFrameSerial = 0; ///< 計測したアプリケーションフレームの通し番号。
    uint64_t publicationOrdinal = 0; ///< 確定した順に増える公開番号。1 から始まる。
    ApplicationFrameElapsedModeWitness beginMode; ///< フレーム開始時の記録モード。
    ApplicationFrameElapsedModeWitness endMode; ///< フレーム終了時の記録モード。endModeAvailable が true のときだけ有効。
    ApplicationFrameElapsedBoundary boundary = ApplicationFrameElapsedBoundary::NORMAL; ///< 確定の理由。NORMAL 以外は complete にならない。
    double cpuFrameElapsedMs = 0.0; ///< フレーム開始から終了までの CPU 経過時間 [ms]。cpuFrameElapsedAvailable が true のときだけ有効。
    double wallFrameIntervalMs = 0.0; ///< 直前のフレーム開始からこのフレーム開始までの実時間 [ms]。wallFrameIntervalAvailable が true のときだけ有効。
    bool available = false; ///< 結果が 1 度でも公開されたか。
    bool complete = false; ///< 正常終了し、経過時間と終了時のモードが揃っているか。
    bool endModeAvailable = false; ///< endMode が記録されたか。
    bool cpuFrameElapsedAvailable = false; ///< cpuFrameElapsedMs が有効か。
    bool wallFrameIntervalAvailable = false; ///< wallFrameIntervalMs が有効か。
};
static_assert(std::is_trivially_copyable_v<ApplicationFrameElapsedSnapshot>);
static_assert(std::is_standard_layout_v<ApplicationFrameElapsedSnapshot>);

/// @brief フレーム単位の経過時間を集計する受動的な観測器。メインスレッドからのみ呼ぶ。
/// @note 本番の集計処理が受け取るのはタイムスタンプ値だけ。この型は時計も動的な作業領域も所有しない。
class ApplicationFrameElapsedObserver {
public:
    /// @brief 次のフレーム開始から観測するセッションを予約する。
    /// @return 次のフレーム境界用に予約したセッション ID。使い切った場合は 0。
    uint64_t Arm()
    {
        if (m_nextSession == (std::numeric_limits<uint64_t>::max)()) {
            return 0;
        }
        m_pendingSession = ++m_nextSession;
        m_stopPending = false;
        return m_pendingSession;
    }
    /// @brief 観測の停止を要求する。次の Begin() で停止が反映される。
    void RequestStop()
    {
        m_pendingSession = 0;
        m_stopPending = true;
    }
    /// @brief 次の Begin() で観測が行われるか。
    [[nodiscard]] bool WillObserveNextBegin() const { return m_pendingSession != 0 || (m_active && !m_stopPending); }
    /// @brief フレームが開いていて、終了時刻の取得が必要か。
    [[nodiscard]] bool NeedsEndClock() const { return m_open; }
    /// @brief 最後に公開した計測結果を返す。
    [[nodiscard]] ApplicationFrameElapsedSnapshot Read() const { return m_latest; }
    /// @brief フレームの開始を記録する。
    /// @param[in] serial アプリケーションフレームの通し番号。
    /// @param[in] startMs フレーム開始の時刻 [ms]。有限値でなければ INVALID_CLOCK として扱う。
    /// @param[in] mode 開始時の記録モード。
    void Begin(uint64_t serial, double startMs, ApplicationFrameElapsedModeWitness mode)
    {
        if (m_stopPending) {
            m_active = false;
            m_open = false;
            m_havePrevious = false;
            m_stopPending = false;
        }
        if (m_pendingSession != 0) {
            m_session = m_pendingSession;
            m_pendingSession = 0;
            m_active = true;
            m_open = false;
            m_havePrevious = false;
            m_ordinal = 0;
            m_latest = {};
        }
        if (!m_active) {
            return;
        }
        if (m_open) {
            m_current.boundary = ApplicationFrameElapsedBoundary::REPLACED_BEGIN;
            Publish();
            m_havePrevious = false;
        }
        m_current = {};
        m_current.observerSessionId = m_session;
        m_current.applicationFrameSerial = serial;
        m_current.beginMode = mode;
        m_startMs = startMs;
        if (!std::isfinite(startMs)) {
            m_current.boundary = ApplicationFrameElapsedBoundary::INVALID_CLOCK;
        }
        if (m_havePrevious && serial > m_previousSerial) {
            const double interval = startMs - m_previousStartMs;
            m_current.wallFrameIntervalAvailable = std::isfinite(interval) && interval >= 0.0;
            if (m_current.wallFrameIntervalAvailable) {
                m_current.wallFrameIntervalMs = interval;
            }
            else {
                m_current.boundary = ApplicationFrameElapsedBoundary::INVALID_CLOCK;
            }
        }
        m_havePrevious = std::isfinite(startMs);
        m_previousStartMs = startMs;
        m_previousSerial = serial;
        m_open = true;
    }
    /// @brief 開いているフレームの確定理由を WINDOW_CLOSE にする。開いていなければ何もしない。
    void MarkAborted() { if (m_open) m_current.boundary = ApplicationFrameElapsedBoundary::WINDOW_CLOSE; }
    /// @brief フレームの終了を記録して結果を公開する。開いていなければ何もしない。
    /// @param[in] endMs フレーム終了の時刻 [ms]。
    /// @param[in] mode 終了時の記録モード。
    void End(double endMs, ApplicationFrameElapsedModeWitness mode)
    {
        if (!m_open) {
            return;
        }
        m_current.endMode = mode;
        m_current.endModeAvailable = true;
        const double elapsed = endMs - m_startMs;
        m_current.cpuFrameElapsedAvailable = std::isfinite(m_startMs) && std::isfinite(endMs)
            && std::isfinite(elapsed) && elapsed >= 0.0;
        if (m_current.cpuFrameElapsedAvailable) {
            m_current.cpuFrameElapsedMs = elapsed;
        }
        else if (m_current.boundary == ApplicationFrameElapsedBoundary::NORMAL)
            m_current.boundary = ApplicationFrameElapsedBoundary::INVALID_CLOCK;
        Publish();
        if (!m_latest.complete) {
            m_havePrevious = false;
        }
    }
private:
    /// @brief 現在のフレームを確定して m_latest へ公開し、フレームを閉じる。
    void Publish()
    {
        m_current.available = true;
        m_current.complete = m_current.boundary == ApplicationFrameElapsedBoundary::NORMAL
            && m_current.cpuFrameElapsedAvailable && m_current.endModeAvailable;
        m_current.publicationOrdinal = ++m_ordinal;
        m_latest = m_current;
        m_open = false;
    }
    ApplicationFrameElapsedSnapshot m_current; ///< 現在計測中のフレーム。
    ApplicationFrameElapsedSnapshot m_latest; ///< 最後に公開したフレーム。
    uint64_t m_nextSession = 0, m_pendingSession = 0, m_session = 0, m_ordinal = 0, m_previousSerial = 0; ///< セッション ID の払い出しカウンター、予約中、現在のセッション、公開番号、直前の通し番号。
    double m_startMs = 0.0, m_previousStartMs = 0.0; ///< 現在と直前のフレーム開始時刻 [ms]。
    bool m_active = false, m_open = false, m_stopPending = false, m_havePrevious = false; ///< 観測中か、フレームが開いているか、停止要求があるか、直前フレームが比較に使えるか。
};

/// @brief 次のフレーム開始から観測するセッションを予約する。
/// @return 予約したセッション ID。使い切った場合は 0。
/// @pre ブリッジの呼び出しはアプリケーションのメインスレッドに限る。状態は FBZZEngine.dll 内に保持する。
[[nodiscard]] FBZZ_ENGINE_API uint64_t ArmApplicationFrameElapsedObserver();
/// @brief 観測の停止を要求する。
FBZZ_ENGINE_API void RequestStopApplicationFrameElapsedObserver();
/// @brief 最後に公開した計測結果を返す。
[[nodiscard]] FBZZ_ENGINE_API ApplicationFrameElapsedSnapshot ReadApplicationFrameElapsedObserver();
/// @brief 開いているフレームの確定理由を WINDOW_CLOSE にする。
FBZZ_ENGINE_API void MarkApplicationFrameElapsedAborted();

} // namespace fbzz::profiler::detail
