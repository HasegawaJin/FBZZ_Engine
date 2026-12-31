/// @file    FrameTimeline.cpp
/// @brief   QPC のイベント収集、フレーム境界、停止後の出力制御。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Util/EnvironmentVariable.hpp>
#include "FrameTimelineCapture.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <realtimeapiset.h>
#endif

namespace fbzz::profiler::frame_timeline {
namespace {

using detail::Capture;
using detail::CpuCounters;
using detail::Edge;
using detail::EventRow;
using detail::FrameRow;
using detail::INVALID_INDEX;
using detail::CAPTURE_ANCHOR_COUNT;
using detail::DEFERRED_SLOT_BITS;
using detail::MAX_PENDING_FINE_SPANS;
using detail::FineThresholdTicks;
using detail::IsFineSpan;

/// このファイルの全体像: フレームやパケットの開始・終了を、固定容量の表 (配列) へ時刻つきで書き込む計測機能。
/// 書き込むのは複数のスレッド (メインスレッド・描画ワーカーなど) で、ロックは使わない。
/// 代わりに「atomic のカウンターを fetch_add して、自分専用の行の番号を受け取る」方式にする。受け取った番号の行は自分だけが書くので、書き込みが衝突しない。
/// 用語: データ競合は、複数のスレッドが同期なしに同じメモリを触り、1 つ以上が書くこと。メモリオーダーは、atomic 操作の前後の読み書きが他のスレッドからどの順に見えるかの約束 (relaxed は順序なし、acquire / release は対で使う)。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
constexpr size_t MAX_FRAMES = 60000;
constexpr size_t MIN_EVENTS = 1024;
constexpr size_t DEFAULT_EVENTS = 2000000;
constexpr size_t MAX_EVENTS = 4000000;
/// 保留中の区間のチケットを、通常のチケット (イベント行の番号 + 1) と見分けるための最上位ビット。
constexpr uint64_t DEFERRED_TICKET_BIT = uint64_t{1} << 63;
/// @brief プロセス全体で共有するタイムラインの収集設定と記録先。
struct TimelineState {
    std::mutex coldMutex;                  ///< 環境設定の読み取りと収集開始を直列化するロック。
    std::unique_ptr<Capture> capture;      ///< プロセスで一度だけ開始できる収集データの所有先。
    std::string output;                    ///< 環境変数で指定された CSV の出力先。空なら収集しない。
    std::atomic<bool> enabled{false};      ///< 初期化済みの収集データを各スレッドから参照できるとき true。
    size_t eventCapacity = DEFAULT_EVENTS; ///< 収集開始時に予約するイベント行数の上限。
    bool initialized = false;              ///< プロセスの環境設定を読み取り済みなら true。
};
TimelineState& State()
{
    // 関数内 static: 初回の呼び出しスレッドが初期化し、同時に呼んだ他のスレッドはその完了を待つ (C++11 以降の保証)。
    static TimelineState state;
    return state;
}
/// このスレッドが今処理しているフレームの識別情報。スレッドごとに別の実体 (thread_local) なので、他のスレッドと共有せず、ロックも要らない。
thread_local Context s_context{};
/// メインスレッドのフレーム区間のチケットと、フレーム表の行番号。BeginApplicationFrame / EndApplicationFrame を呼ぶスレッド (メイン) だけが使う。
thread_local uint64_t s_mainFrameTicket = 0;
thread_local uint64_t s_mainFrameIndex = INVALID_INDEX;
/// @brief 区間の長さが判明するまでスレッド内に保留する開始イベント。
/// 短い区間は、終わるまでは表へ書かず、このスレッドの固定枠に開始時刻だけ置く。終わった時に短ければ捨て、長ければ初めて表へ書く。短い区間を大量に書いて表が埋まるのを避ける。
struct PendingFineSpan {
    Capture* capture = nullptr;      ///< この区間を開始した収集データへの非所有ポインタ。
    Context context{};               ///< 開始時にコピーしたフレーム・投入元の識別情報。
    uint64_t ticket = 0;              ///< 保留枠を識別するチケット。0 は空き枠。
    uint64_t qpc = 0;                 ///< この区間の開始時刻（QPC ティック）。
    uint64_t value = 0;               ///< 区間を記録する場合に開始行へ渡すイベント固有の値。
    Event event = Event::MAIN_FRAME; ///< 短い区間を省略したときの集計に使うイベント種別。
};
/// このスレッド専用の保留枠。thread_local なので他のスレッドからは見えず、同期は不要。ただし区間は開始したスレッドで終えること (別のスレッドで End すると枠が見つからず、不正な境界として数える)。
thread_local std::array<PendingFineSpan, MAX_PENDING_FINE_SPANS> s_pendingFineSpans{};

uint32_t OsThreadId()
{
    // どのスレッドが書いたかを行に残す。区間の開始と終了が同じスレッドかの照合にも使う。
#if defined(_WIN32)
    return GetCurrentThreadId();
#else
    return 0;
#endif
}

/// @note QPC の生の値と周波数を残し、フレーム境界で記録した既存プロファイラの時刻（ミリ秒）と対応付ける。
/// @see https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps QueryPerformanceCounter による高分解能の時刻取得。
uint64_t ReadQpc(Capture& capture)
{
    // QPC (高分解能のカウンター) を読む。呼ばれるスレッド: 任意。
    // 読み取り回数は統計用の atomic に数える。他のデータとの順序は要らないので relaxed。
    capture.wallQueries.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
    LARGE_INTEGER value{};
    if (QueryPerformanceCounter(&value)) {
        return static_cast<uint64_t>(value.QuadPart);
    }
#endif
    capture.invalidBoundaries.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

/// @note FILETIME のスレッド実行時間は 100 ナノ秒単位で表す。実際の分解能はフレーム単位の比較を制約する。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadtimes GetThreadTimes が返すカーネル時間とユーザー時間。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-querythreadcycletime QueryThreadCycleTime のサイクル数を経過時間へ換算できない理由。
uint64_t RecordThreadCpuCounters(Capture& capture)
{
    // 呼んだスレッド自身の CPU 時間 (カーネル / ユーザー / サイクル) を表へ記録する。呼ばれるスレッド: 任意だが、必ず測りたいスレッド本人 (GetCurrentThread は呼んだスレッドの値を返す)。
    // 行の予約は ReserveBounded が返す自分専用の番号で行うので、他のスレッドと同じ行を書くことはない。
    const uint64_t index = detail::ReserveBounded(capture.cpuCount, capture.cpuCapacity, capture.droppedCpu);
    if (index == INVALID_INDEX) {
        return INVALID_INDEX;
    }
    capture.cpuQueries.fetch_add(1, std::memory_order_relaxed);
    auto& row = capture.cpu[index];
#if defined(_WIN32)
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) {
        row.kernel = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
        row.user = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
        row.cpuAvailable = true;
    }
    ULONG64 cycles = 0;
    if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) {
        row.cycles = cycles;
        row.cyclesAvailable = true;
    }
#endif
    return index;
}

bool IsInCaptureWindow(const Capture& capture, const Context& context)
{
    // フレーム番号が、計測対象の範囲 (ウォームアップの最終フレームから、サンプル数ぶん) に入っているか。範囲外のフレームは記録しない。
    const uint64_t first = capture.warmup == 0 ? 1 : capture.warmup;
    return context.captureFrameOrdinal >= first && context.captureFrameOrdinal <= capture.warmup + capture.samples;
}

/// 「いま書き込み中のスレッドがいる」ことを数える入退場の印 (RAII)。停止側 (WriteAfterStop) は、この数が 0 になって初めて表を読み出せる。
/// 書く側: 入るときに activeWriters を増やし、そのあと closing を見る。停止側: 先に closing を立て、そのあと activeWriters を見る。
/// どちらも「自分の印を立ててから相手の印を見る」順序にして、書き込み中の表を停止側が読み始める事故を防ぐ握手になっている。
/// 握手の順序指定 (seq_cst) の理由は、入場の処理 (コンストラクター) に書いた。
/// 退場は release: 表への書き込みが、activeWriters の減少より先に見えることを保証する (停止側の acquire と対)。
class CaptureWriter final {
public:
    explicit CaptureWriter(Capture& capture) : m_capture(capture)
    {
        // 握手は、入場の「activeWriters の増加 → closing の読み取り」と、停止側の「closing の書き込み → activeWriters の読み取り」が、別々の変数への操作の組になっている。
        // acquire / release だけでは、別々の変数への操作の順序は保証されない。ARM などでは、書き込み側が closing の古い値 (false) を見て、同時に停止側が activeWriters の古い値 (0) を見て、双方とも「相手はまだ来ていない」と判断しうる。
        // すると停止側が表を読み出している最中に書き込み側が表を書き、データ競合になる。
        // そこで 4 つの操作 (入場の増加と読み取り、停止側の書き込みと読み取り) をすべて seq_cst にする。seq_cst はすべてのスレッドから見て同じ 1 本の全順序を持つので、どちらか一方は必ず相手の印を見る。
        // 費用は入場ごとの全バリア 1 回 (x86 では fetch_add が元から全バリアなので変わらない)。
        // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order (Sequentially-consistent ordering)
        // 先に印 (activeWriters) を立ててから closing を見る。
        m_capture.activeWriters.fetch_add(1, std::memory_order_seq_cst);
        m_valid = !m_capture.closing.load(std::memory_order_seq_cst);
    }
    ~CaptureWriter() { m_capture.activeWriters.fetch_sub(1, std::memory_order_release); }
    [[nodiscard]] bool Valid() const { return m_valid; }

private:
    Capture& m_capture; ///< この書き込みを受け付けるプロセスの収集領域。
    bool m_valid = false; ///< 収集停止前に書き込みを開始できた場合に true。
};

uint64_t AppendEvent(Capture& capture, Event event, Edge edge, Context context, uint64_t scope,
    uint64_t value, bool threadCpu, uint64_t qpc)
{
    // イベントを 1 行、表へ追加する。呼ばれるスレッド: 任意 (全スレッドが同時に呼ぶ)。
    // eventCount の fetch_add が各スレッドへ別の番号を渡すので、返された行は自分だけが書ける。ロックは使わない。
    // 戻り値は行番号 + 1 (0 は「記録できなかった」を表すので、番号をずらしてチケットにする)。
    // 行の予約。容量を超えた要求は、表の外へ書かないよう INVALID を受け取り、欠落数として数える。
    const uint64_t index = detail::ReserveBounded(capture.eventCount, capture.eventCapacity, capture.droppedEvents);
    if (index == INVALID_INDEX) {
        return 0;
    }
    // ここで書く行は、予約した自分だけのもの。他のスレッドは別の行を書くので、同じメモリへの同時書き込み (データ競合) にならない。
    auto& row = capture.events[index];
    row.context = context;
    row.qpc = qpc;
    row.scope = scope;
    row.value = value;
    row.osThreadId = OsThreadId();
    row.event = event;
    row.edge = edge;
    row.threadCpu = threadCpu;
    if (threadCpu) {
        row.cpu = RecordThreadCpuCounters(capture);
    }
    return index + 1;
}

uint64_t BeginAt(Capture& capture, Event event, Context context, uint64_t value, bool threadCpu, uint64_t qpc)
{
    // 区間の開始行を書き、チケットを返す。呼ばれるスレッド: 区間を開始するスレッド。
    // チケットは終了時に同じ行を探す手がかりになる。activeScopes は「終了を待つ区間の数」で、停止側が全区間の終了を確認するのに使う。
    const uint64_t ticket = AppendEvent(capture, event, Edge::BEGIN, context, 0, value, threadCpu, qpc);
    if (ticket != 0) {
        capture.events[ticket - 1].scope = ticket;
        capture.activeScopes.fetch_add(1, std::memory_order_relaxed);
    }
    return ticket;
}

void EndAt(Capture& capture, uint64_t ticket, uint64_t value, uint64_t qpc)
{
    // 区間の終了行を書く。呼ばれるスレッド: 区間を開始したスレッド (別のスレッドでの終了は不正として数える)。
    if (ticket == 0 || ticket > capture.eventCapacity) {
        return;
    }

    // 発行元のスレッドと開始行を照合してから、終了済みの印を一度だけ付ける。
    auto& begin = capture.events[ticket - 1];
    if (begin.edge != Edge::BEGIN) {
        capture.invalidBoundaries.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (begin.osThreadId != OsThreadId()) {
        // 開始したのとは別のスレッドで終了された (不正な使い方)。終了行は書かず、不正な境界として数える。
        // ただし開いている区間の数 (activeScopes) は、ここで 1 度だけ戻す。戻さないと、この区間は誰にも閉じられず、停止側 (WriteAfterStop) が「まだ開いている区間がある」と見て永遠に出力できなくなる。
        // 「1 度だけ」は ended の exchange で保証する。先に立てた 1 回だけが減らすので、後から開始側が正しく End しても (ended が立っているので) 二重に減らない。
        capture.invalidBoundaries.fetch_add(1, std::memory_order_relaxed);
        if (!begin.ended.exchange(true)) {
            capture.activeScopes.fetch_sub(1, std::memory_order_relaxed);
        }
        return;
    }
    // 終了済みの印 (ended) は atomic の exchange で立てる。二重に終了しようとしても、先に立てた 1 回だけが成功するので、終了行が二重に書かれない。
    if (begin.ended.exchange(true)) {
        capture.invalidBoundaries.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // 対応する終了行の枠が尽きても、開始済み区間の終了は記録する。
    // 終了行の書き込みに失敗 (表が満杯) しても、activeScopes は必ず減らす。減らさないと停止側が「まだ区間が開いている」と見て永遠に出力できなくなる。
    (void)AppendEvent(capture, begin.event, Edge::END, begin.context, ticket, value, begin.threadCpu, qpc);
    capture.activeScopes.fetch_sub(1, std::memory_order_relaxed);
}

/// @note 短い区間の開始時刻はスレッドごとの固定枠に保留し、しきい値未満なら開始行も終了行も作らない。枠が埋まれば通常どおり記録する。
uint64_t DeferFineSpan(Capture& capture, Event event, Context context, uint64_t value, uint64_t qpc)
{
    // 短い区間かもしれない区間を、表へ書かずに保留する。呼ばれるスレッド: 区間を開始するスレッド。
    // 保留枠は thread_local で本人しか触らないので、ロックも atomic も要らない (連番の fineTicketSequence だけは全スレッド共通の atomic)。
    for (size_t index = 0; index < s_pendingFineSpans.size(); ++index) {
        auto& pending = s_pendingFineSpans[index];
        if (pending.ticket != 0) {
            continue;
        }
        // 連番をチケットに混ぜるのは、再利用された枠を、前に同じ枠を使った古いチケットと区別するため。これが無いと、古いチケットで End したときに、別の区間の枠を誤って閉じてしまう (ABA 問題: 値が A → B → A と戻ると、変化に気付けず同じものと誤認すること)。順序は不要で一意性だけなので relaxed。
        const uint64_t sequence = (capture.fineTicketSequence.fetch_add(1, std::memory_order_relaxed) + 1)
            & ((DEFERRED_TICKET_BIT - 1) >> DEFERRED_SLOT_BITS);
        const uint64_t ticket = DEFERRED_TICKET_BIT | (sequence << DEFERRED_SLOT_BITS) | index;
        pending = {&capture, context, ticket, qpc, value, event};
        capture.activeScopes.fetch_add(1, std::memory_order_relaxed);
        return ticket;
    }
    // 枠が全部埋まっているときは、保留せず通常どおり表へ書く。
    capture.fineSpanFallbacks.fetch_add(1, std::memory_order_relaxed);
    return BeginAt(capture, event, context, value, false, qpc);
}

/// @note 残す区間は元の QPC 時刻を使い、開始行、終了行の順に追加する。他のイベントを含む行の順序は時刻順とは限らない。
void EndFineSpan(Capture& capture, uint64_t ticket, uint64_t value, uint64_t qpc)
{
    // 保留していた区間を終える。長さがしきい値未満なら表へ何も書かず、種別ごとの集計だけを増やす。しきい値以上なら、保留していた元の開始時刻で開始行・終了行を表へ書く。呼ばれるスレッド: 区間を開始したスレッド。
    auto& slot = s_pendingFineSpans[ticket & (MAX_PENDING_FINE_SPANS - 1)];
    if (slot.ticket != ticket || slot.capture != &capture) {
        // この枠は開始したスレッドの thread_local にあり、別のスレッドからは触れない。ここへ来るのは、別のスレッドで End された場合 (または二重の End)。
        // 開始側の枠には保留が残ったままで、activeScopes も戻らない。そこで「見捨てられた区間」として別に数え、WriteAfterStop が差し引いて判定する。
        // 二重の End でも数えてしまうが、その場合は出力が早まるだけ (開いている区間は表へ書かれず、出力を止めるのは書き込み中のスレッドの数が担う) で、表が壊れることはない。
        capture.invalidBoundaries.fetch_add(1, std::memory_order_relaxed);
        capture.abandonedScopes.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto pending = slot;
    slot.ticket = 0;
    if (qpc >= pending.qpc && qpc - pending.qpc < FineThresholdTicks(capture)) {
        const auto index = static_cast<size_t>(pending.event);
        capture.filteredFineScopes[index].fetch_add(1, std::memory_order_relaxed);
        capture.filteredFineTicks[index].fetch_add(qpc - pending.qpc, std::memory_order_relaxed);
    } else {
        const uint64_t published = BeginAt(capture, pending.event, pending.context, pending.value, false, pending.qpc);
        EndAt(capture, published, value, qpc);
    }
    capture.activeScopes.fetch_sub(1, std::memory_order_relaxed);
}

size_t EventLimitFromEnvironment()
{
    // 環境変数からイベント数の上限を読む。範囲外・数字以外の入力は、既定値へ戻す (巨大な確保を防ぐ)。呼ばれるスレッド: InitializeFromEnvironment を呼ぶスレッド (coldMutex の中)。
    const char* text = util::ReadEnvironmentVariable("FBZZ_FRAME_TIMELINE_MAX_EVENTS");
    if (!text || !*text) {
        return DEFAULT_EVENTS;
    }

    // 10 進表記だけを受け付け、値を積み上げる前後で記録領域の上限を確かめる。
    size_t value = 0;
    for (const char* digit = text; *digit; ++digit) {
        const bool isDecimalDigit = *digit >= '0' && *digit <= '9';
        if (!isDecimalDigit || value > MAX_EVENTS / 10) {
            return DEFAULT_EVENTS;
        }
        value = value * 10 + static_cast<size_t>(*digit - '0');
        if (value > MAX_EVENTS) {
            return DEFAULT_EVENTS;
        }
    }
    return value >= MIN_EVENTS ? value : DEFAULT_EVENTS;
}

} // namespace

void InitializeFromEnvironment()
{
    // 環境変数の設定を 1 回だけ読む。呼ばれるスレッド: 任意 (起動時にメインスレッド)。
    // coldMutex は「initialized と output・eventCapacity の読み書き」を守る。取らないと、2 つのスレッドが同時に初期化して、output の文字列を同時に書き換え、壊す。
    // ホットパス (イベントの書き込み) ではこのロックを取らない。取るのは起動時などの 1 回限りの経路だけ。
    auto& state = State();
    std::lock_guard lock(state.coldMutex);
    if (state.initialized) {
        return;
    }
    state.initialized = true;
    const char* output = util::ReadEnvironmentVariable("FBZZ_FRAME_TIMELINE_OUTPUT");
    if (output && *output) {
        state.output = output;
    }
    state.eventCapacity = EventLimitFromEnvironment();
}

bool IsEnabled()
{
    // 収集が有効かを返す。ホットパスで全スレッドが毎回呼ぶので、ロックではなく atomic の load にしている。
    // acquire: ArmFromEnvironment の release store と対になり、true を見たスレッドは、capture の中身 (表やサイズ) の初期化が済んだ状態を見られる。
    return State().enabled.load(std::memory_order_acquire);
}

bool ArmFromEnvironment(uint64_t observerSession, size_t warmupFrames, size_t sampleFrames)
{
    // 収集を準備して有効にする。呼ばれるスレッド: メインスレッド (計測の開始時に 1 回)。
    // coldMutex を取って、二重の準備 (capture が既にある) を防ぐ。ほかのスレッドが capture を読み始めるのは enabled が true になった後だけなので、準備の途中を他のスレッドが見ることはない。
    InitializeFromEnvironment();
    auto& state = State();
    std::lock_guard lock(state.coldMutex);
    if (state.output.empty() || state.capture) {
        return false;
    }
    if (observerSession == 0) {
        return false;
    }
    const bool sampleCountInRange = sampleFrames != 0 && sampleFrames <= MAX_FRAMES;
    if (!sampleCountInRange || warmupFrames > MAX_FRAMES) {
        return false;
    }

    // 記録領域と時刻の換算に必要な周波数をそろえてから、他のスレッドに公開する。
    // capture はまだローカルの所有者 (unique_ptr) の中にあり、他のスレッドには見えない。周波数を設定するのは公開前に限る。
    auto capture = std::make_unique<Capture>(observerSession, warmupFrames, sampleFrames, state.eventCapacity);
#if defined(_WIN32)
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        return false;
    }
    capture->frequency = static_cast<uint64_t>(frequency.QuadPart);
#else
    return false;
#endif
    state.capture = std::move(capture);
    // 公開: capture の初期化がすべて済んでから enabled を true にする。release なので、これより前の書き込みは、enabled を acquire で読んだスレッドに見える (IsEnabled と対)。
    state.enabled.store(true, std::memory_order_release);
    return true;
}

void CancelCapture(uint64_t observerSession)
{
    // 収集の中止を要求する。呼ばれるスレッド: 任意。cancelled を release で立て、書き込む側が acquire で読んで新規の記録を止める。
    if (!IsEnabled()) {
        return;
    }
    auto& capture = *State().capture;
    if (capture.observerSession == observerSession) {
        capture.cancelled.store(true, std::memory_order_release);
    }
}

/// このスレッドの現在のフレームの識別情報を返す (収集が無効なら空)。
Context CurrentContext() { return IsEnabled() ? s_context : Context{}; }

ContextScope::ContextScope(Context context)
{
    // スコープの間だけ、このスレッドの識別情報を差し替える。thread_local なので他のスレッドには影響しない。
    if (!IsEnabled()) {
        return;
    }

    m_previous = s_context;
    s_context = context;
    m_active = true;
}

ContextScope::~ContextScope()
{
    if (m_active) {
        s_context = m_previous;
    }
}

uint64_t Begin(Event event, Context context, uint64_t value, bool threadCpu)
{
    // 区間の開始を記録する。呼ばれるスレッド: 任意。
    // capture を読む前に IsEnabled (acquire) を確かめる。CaptureWriter で「書き込み中」を宣言してから表へ書き、停止側が書き込み中に表を読まないようにする。
    // 短い区間になりうるもの (CPU 時間を測らない、細かい種別) は、まず保留する。
    if (!IsEnabled()) {
        return 0;
    }
    auto& capture = *State().capture;
    if (context.captureFrameOrdinal == 0) {
        context = s_context;
    }
    if (!IsInCaptureWindow(capture, context) || capture.cancelled.load(std::memory_order_acquire)) {
        return 0;
    }
    // ここから書き込み中の宣言。スコープを抜けると自動で取り消される。
    const CaptureWriter writer(capture);
    if (!writer.Valid()) {
        return 0;
    }
    const uint64_t now = ReadQpc(capture);
    return !threadCpu && IsFineSpan(event) ? DeferFineSpan(capture, event, context, value, now)
        : BeginAt(capture, event, context, value, threadCpu, now);
}

void End(uint64_t ticket, uint64_t value)
{
    // 区間の終了を記録する。呼ばれるスレッド: 区間を開始したスレッド。保留中の区間 (チケットの最上位ビット) と通常の区間で処理を分ける。
    if (ticket == 0 || !IsEnabled()) {
        return;
    }
    auto& capture = *State().capture;
    const CaptureWriter writer(capture);
    if (!writer.Valid()) {
        return;
    }

    const uint64_t now = ReadQpc(capture);
    if ((ticket & DEFERRED_TICKET_BIT) != 0) {
        EndFineSpan(capture, ticket, value, now);
    } else {
        EndAt(capture, ticket, value, now);
    }
}

void Mark(Event event, Context context, uint64_t value)
{
    // 瞬間 (継続時間のない) イベントを 1 行書く。呼ばれるスレッド: 任意。
    if (!IsEnabled()) {
        return;
    }
    auto& capture = *State().capture;
    if (context.captureFrameOrdinal == 0) {
        context = s_context;
    }
    if (!IsInCaptureWindow(capture, context) || capture.cancelled.load(std::memory_order_acquire)) {
        return;
    }
    const CaptureWriter writer(capture);
    if (writer.Valid()) {
        (void)AppendEvent(capture, event, Edge::INSTANT, context, 0, value, false, ReadQpc(capture));
    }
}

Scope::Scope(Event event, Context context, uint64_t value, bool threadCpu) : m_ticket(Begin(event, context, value, threadCpu)) {}
Scope::~Scope()
{
    End(m_ticket);
}

void BeginApplicationFrame(uint64_t applicationFrameSerial, uint64_t resourceFrameSerial, double profileStartMs)
{
    // アプリケーションのフレームの開始を記録する。呼ばれるスレッド: メインスレッドだけ (フレームの先頭で 1 回)。
    // フレーム表 (capture.frames, frameCount) と window は、このスレッドだけが書くので atomic ではない。表を読み出す WriteAfterStop も、メインスレッドから呼ぶ前提 (別スレッドから呼ぶとデータ競合になる)。
    if (!IsEnabled()) {
        return;
    }
    auto& capture = *State().capture;
    if (capture.cancelled.load(std::memory_order_acquire)) {
        return;
    }

    // 選択外のフレームも通過順に数え、スレッド内のイベントを正しいフレーム番号と関連付ける。
    // フレームの役割 (ウォームアップ・計測対象・終端など) を、通過した順に決める。選ばれないフレームも数えて、イベントのフレーム番号を正しくする。
    const auto role = capture.window.Next();
    s_context = {capture.window.Seen(), applicationFrameSerial, resourceFrameSerial};
    if (role == detail::FrameRole::UNSELECTED || role == detail::FrameRole::FINISHED) {
        s_mainFrameIndex = INVALID_INDEX;
        return;
    }

    const uint64_t now = ReadQpc(capture);
    // 前のフレームの終了を取り逃して区間が開いたままなら、ここで閉じて不正な境界として数える。
    if (s_mainFrameTicket != 0) {
        EndAt(capture, s_mainFrameTicket, 0, now);
        s_mainFrameTicket = 0;
        capture.invalidBoundaries.fetch_add(1);
    }

    // 前フレームの終了を取り逃しても、この開始時刻で開始から開始までの間隔を確定できる。
    if (capture.frameCount > 0) {
        auto& previous = capture.frames[capture.frameCount - 1];
        previous.times.nextBegin = now;
        previous.times.closed = true;
        const uint64_t previousSerial = previous.context.resourceFrameSerial;
        if (previousSerial == UINT64_MAX || resourceFrameSerial != previousSerial + 1) {
            capture.invalidBoundaries.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // 記録行に両方のフレーム番号と時刻を持たせ、プロファイラーや描画側の結果と照合できるようにする。
    if (capture.frameCount >= capture.samples + CAPTURE_ANCHOR_COUNT) {
        capture.invalidBoundaries.fetch_add(1);
        s_mainFrameIndex = INVALID_INDEX;
        return;
    }

    // フレーム表の次の行を使う。メインスレッドだけが書くので、番号の確保に atomic は要らない。
    s_mainFrameIndex = capture.frameCount++;
    auto& row = capture.frames[s_mainFrameIndex];
    row.context = s_context;
    row.times.begin = now;
    row.profileBeginMs = profileStartMs;
    row.osThreadId = OsThreadId();
    row.role = role;
    if (!std::isfinite(profileStartMs)) {
        capture.invalidBoundaries.fetch_add(1);
    }

    // 終端フレームは前の区間を閉じるために使い、自身の CPU 計測区間は開かない。
    if (role == detail::FrameRole::CLOSING_ANCHOR) {
        capture.closingAnchor = true;
        return;
    }
    if (role == detail::FrameRole::SAMPLE) {
        ++capture.sampleCount;
    }
    s_mainFrameTicket = BeginAt(capture, Event::MAIN_FRAME, s_context, 0, true, now);
}

void EndApplicationFrame(double profileEndMs)
{
    // アプリケーションのフレームの終了を記録する。呼ばれるスレッド: メインスレッド (BeginApplicationFrame と同じスレッド)。
    if (!IsEnabled() || s_mainFrameIndex == INVALID_INDEX || s_mainFrameTicket == 0) {
        return;
    }

    auto& capture = *State().capture;
    const uint64_t now = ReadQpc(capture);
    auto& row = capture.frames[s_mainFrameIndex];
    row.times.end = now;
    row.times.ended = true;
    row.profileEndMs = profileEndMs;
    if (!std::isfinite(profileEndMs) || profileEndMs < row.profileBeginMs) {
        capture.invalidBoundaries.fetch_add(1);
    }

    EndAt(capture, s_mainFrameTicket, 0, now);
    s_mainFrameTicket = 0;
}

bool WriteAfterStop()
{
    // 収集を止めてファイルへ書き出す。呼ばれるスレッド: メインスレッド (計測の終了時に 1 回)。
    // 手順: (1) closing を立てて、新しい書き込みの受付を止める、(2) 書き込み中のスレッドと開いている区間が 0 になったことを確かめる、(3) 表を読み出して出力する。
    // (2) が成り立たない (まだ書いている途中) ときは、closing を戻して false を返し、後でやり直せるようにする。
    if (!IsEnabled()) {
        return false;
    }
    auto& state = State();
    auto& capture = *state.capture;
    // 出力処理を一つに絞り、受付を閉じてから進行中の書き込みと区間を確認する。
    if (capture.exported) {
        return false;
    }
    // exchange で closing を立てる。すでに立っていれば、別の呼び出しが出力中なので何もしない。acq_rel は、書き込み側 (CaptureWriter) の読み取りと握手するため。
    // seq_cst にする理由は CaptureWriter の説明を参照 (書き込み側の「activeWriters の増加 → closing の読み取り」と、ここの「closing の書き込み → activeWriters の読み取り」を、全スレッドから同じ順に見せるため)。
    if (capture.closing.exchange(true, std::memory_order_seq_cst)) {
        return false;
    }
    // activeWriters の減少 (release) と対の acquire (seq_cst は acquire を含む)。0 を見たなら、そのスレッドたちの表への書き込みはここから見える。表を読むのはこの後に限る。
    // activeScopes は、別のスレッドで End されて閉じられなくなった保留区間 (abandonedScopes) を引いて見る。書き込み中のスレッドが 0 になった後なので、abandonedScopes の更新はもう済んでいる。
    if (capture.activeWriters.load(std::memory_order_seq_cst) != 0) {
        capture.closing.store(false, std::memory_order_release);
        return false;
    }
    const uint64_t openScopes = capture.activeScopes.load(std::memory_order_acquire);
    const uint64_t abandonedScopes = capture.abandonedScopes.load(std::memory_order_acquire);
    if (openScopes > abandonedScopes) {
        capture.closing.store(false, std::memory_order_release);
        return false;
    }

    // すべての区間を確認した後に記録領域を読み出し、出力成功時に収集を無効にする。
    // ここから表を読み出す。書き込みは止まっている (closing) ので、ロックなしで読んでよい。
    if (!detail::PublishCaptureFiles(capture, state.output)) {
        return false;
    }

    capture.exported = true;
    state.enabled.store(false, std::memory_order_release);
    return true;
}

} // namespace fbzz::profiler::frame_timeline
