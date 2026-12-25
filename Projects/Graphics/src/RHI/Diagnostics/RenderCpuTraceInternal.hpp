/// @file    RenderCpuTraceInternal.hpp
/// @brief   RenderCpuTrace の内部状態 (記録の表・文脈) と、時計・領域・段階の操作。状態・CSV・スコープの各 .cpp が共有する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace fbzz::renderer::cpu_trace::trace_detail {

/// このファイルは、描画の CPU 側の処理時間を、一部のフレームだけ抜き出して記録し、CSV へ書き出す計測ツール (環境変数で有効化する)。
/// 「どの待ち (同期・排出など) に、どれだけ時間を使ったか」を、スレッド・ビュー・段階ごとに集計する。
constexpr uint32_t INVALID_ROW = UINT32_MAX, DOMAIN_TABLE_SIZE = MAX_DOMAINS * 2;
constexpr size_t COUNTER_COUNT = static_cast<size_t>(Counter::COUNT);
using Context = detail::Context;
using Stamp = detail::Stamp;

/// 描画スレッドへ渡して、まだ記録が終わっていないパケット。番号と、記録する行。
struct PendingPacket {
    uint64_t serial = 0;
    uint32_t row = INVALID_ROW;
};
/// 計測対象のスレッドの記録。何フレーム見たか、いま受け取り待ちのパケットはどれか、など。未完了のパケットは、実行中の 1 個とその続きの 1 個まで。
struct ThreadEntry {
    const void* address = nullptr;
    uint64_t id = 0, framesSeen = 0;
    std::array<PendingPacket, 2> pending{};
    bool stopped = false;
};
/// 時間の区間 1 つ分。壁時計の時間 (wall)・カーネル時間・ユーザー時間・CPU サイクル数。取得できなかった項目は available の旗が false。
struct Interval {
    uint64_t wall = 0, kernel = 0, user = 0, cycles = 0;
    bool cpu = false, cyclesAvailable = false;
};
/// 段階 (準備・グラフ実行など) ごとの区間の行。
struct PhaseRow {
    Context context{};
    Interval interval{};
    bool complete = false;
};
/// 同じ文脈 (スレッド・ビュー・段階・待ちの種類など) ごとの集計の行。待ちの回数・時間・カウンターを持つ。
struct DomainRow {
    Context context{};
    std::array<uint64_t, COUNTER_COUNT> counters{};
    uint64_t calls = 0, notReady = 0, inclusive = 0, leaf = 0, pumpCalls = 0, pump = 0;
    uint64_t executionAcquire = 0, threadAcquire = 0;
    uint64_t maxWaitDepth = 0, reentrantWaits = 0;
    bool leafAvailable = true;
};
/// 描画スレッドが受け取ったパケット 1 つの記録。実行にかかった時間と、破棄にかかった時間。
struct PacketRow {
    Context context{};
    uint64_t serial = 0, commands = 0;
    Interval execute{}, destroy{};
    bool accepted = false, started = false, executeFinished = false, destroyFinished = false, complete = false;
};
/// 計測全体の状態。warmup (最初に捨てるフレーム数)・stride (何フレームおきに計測するか)・samples (計測するフレーム数) と、集計の表を持つ。
/// 表はすべて固定サイズの配列で、足りなくなったら Drop で「不完全」の印を付ける (計測のために動的にメモリを確保して、計測対象を乱さないため)。
struct Capture {
    uint32_t warmup = 210, stride = 15, samples = 12, packetLimit = MAX_PACKETS;
    std::string output;
    std::array<ThreadEntry, MAX_THREADS> threads{};
    std::array<PhaseRow, MAX_PHASES> phases{};
    std::array<DomainRow, MAX_DOMAINS> domains{};
    std::array<uint32_t, DOMAIN_TABLE_SIZE> domainTable{};
    std::array<PacketRow, MAX_PACKETS> packets{};
    std::array<std::array<char, MAX_API_ORIGIN_BYTES>, MAX_API_ORIGINS> apis{};
    uint32_t frames = 0, views = 0, phaseCount = 0, domainCount = 0, packetCount = 0, apiCount = 1;
    uint64_t dropped = 0, activeScopes = 0, activeWorkers = 0;
    bool incomplete = false, exported = false, exporting = false, timeMutex = false;
};
/// 計測のグローバルな状態。ミューテックスで守り、有効かどうかの旗は、軽く読めるよう atomic にする。
struct Global {
    std::mutex mutex;
    std::unique_ptr<Capture> capture;
    std::atomic<bool> enabled{false};
    std::atomic<uint64_t> lifetimeId{0}, cpuQueries{0}, wallQueries{0}, cycleQueries{0};
    bool environmentInitialized = false;
};

/// @brief 計測の状態の唯一のインスタンスを返す。
Global& State();

/// @brief いま実行中のスレッドの文脈 (どのフレーム・ビュー・段階の中か)。スレッドごとに別の値を持つ。
extern thread_local Context s_context;

/// @note 収集用のミューテックスの中では、RHI を呼ばず、描画・実行用のミューテックスを取らず、描画スレッドを待たない (デッドロックを避けるため)。
/// @note 共有された行の読み書きはすべてこのミューテックスで守る。パケットの完了は、既存の描画スレッドへの通知より前に公開する。
/// 記録しきれなかった (表が満杯など) ことを記録する。出力に「不完全」の印が付く。
void Drop(Capture& capture);

/// 値に足す。あふれる場合は最大値で止め、不完全の印を付ける。
void Add(Capture& capture, uint64_t& value, uint64_t amount);

/// いまの壁時計の時間 (ナノ秒)。単調に進む時計 (steady_clock) を使い、呼んだ回数も数える。
uint64_t WallNow();

/// 時刻の記録 (壁時計・スレッドの CPU 時間・サイクル数) をまとめて読む。Windows の GetThreadTimes と QueryThreadCycleTime を使う。
Stamp ReadStamp();

/// 2 つの記録の差を区間にする。別のスレッドで読んだ、または値が戻っていた場合は、CPU 時間・サイクルを「使えない」とする。
Interval Difference(const Stamp& before, const Stamp& after);

/// スレッドの記録を、識別用のアドレスから探す。
ThreadEntry* FindThread(Capture& capture, const void* address);

/// スレッドを登録する。登録済みならそれを返し、空きがなければ記録を諦めて nullptr。
ThreadEntry* Register(Capture& capture, const void* address);

/// API の名前 (文字列) を表に登録して、番号で扱えるようにする。同じ名前なら同じ番号。長すぎる・表が満杯なら 0。
uint16_t InternApi(Capture& capture, const char* api);

/// 文脈に対応する集計の行を探し、なければ作る。ハッシュ表 (オープンアドレス法: 衝突したら次の空きを順に探す) で引く。満杯なら INVALID_ROW。
uint32_t Domain(Capture& capture, const Context& context);

/// いまの文脈に対応する集計の行を、ロックして取得する。
uint32_t CurrentDomain();

/// 新しい段階の行を作る。
uint32_t NewPhase(Capture& capture, Phase phase);

/// 段階の行に、終了時刻との差を書き込んで、完了とする。
void EndPhase(uint32_t row, const Stamp& start, const Stamp& end);

/// @brief 環境変数を読む。無ければ空文字列。
std::string Environment(const char* name);

/// 環境変数から、範囲 [minimum, maximum] の整数設定を読む。数字以外・範囲外・未設定なら fallback。
uint32_t BoundedSetting(const char* name, uint32_t fallback, uint32_t minimum, uint32_t maximum);

} // namespace fbzz::renderer::cpu_trace::trace_detail
