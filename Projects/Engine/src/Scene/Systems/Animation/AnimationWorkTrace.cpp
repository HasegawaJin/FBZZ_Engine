/// @file    AnimationWorkTrace.cpp
/// @brief   独立した固定長アニメーション計測を記録し、計測区間終了後にシリアライズする。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include "AnimationWorkTrace.hpp"
#include <Core/Util/FileIO.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <atomic>
#include <utility>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <Math/Scalar/MathUtils.hpp>
#include <new>
#include <mutex>
#include <sstream>
#include <string>

namespace fbzz::scene {
namespace {
/// 用語: thread_local は「スレッドごとに 1 つずつ別の実体を持つ変数」。
/// 現在そのスレッドで計測中の CPU 行を指す。AnimationWorkFrame を作ったスレッドだけが値を持ち、ほかのスレッド (ワーカーなど) からは nullptr に見える。
/// スレッドごとに別の実体なのでロックは要らない。裏返すと、別スレッドで走る処理の時間はこの行には足されない (計測は AnimationWorkFrame を作ったスレッドの範囲に限られる)。
thread_local AnimationWorkRow* s_animationWorkRow = nullptr;
std::string ReadAnimationTraceEnv(const char* name)
{
#ifdef _MSC_VER
    char* raw = nullptr;
    size_t length = 0;
    if (_dupenv_s(&raw, &length, name) != 0 || !raw) {
        return {};
    }
    const std::unique_ptr<char, decltype(&std::free)> value(raw, &std::free);
    return value.get();
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}
uint32_t ReadAnimationTraceCount(const char* name, uint32_t fallback, uint32_t maximum)
{
    const auto text = ReadAnimationTraceEnv(name);
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
        return fallback;
    }
    if (text.size() > 9) {
        return fallback;
    }
    const auto value = std::strtoul(text.c_str(), nullptr, 10);
    return value <= maximum ? static_cast<uint32_t>(value) : fallback;
}
struct AnimationGpuWorkRow {
    uint64_t resourceFrame = 0, physicalFrame = 0, deviceEpoch = 0, sourceScene = 0;
    uint64_t sourceResourceEpoch = 0, viewId = 0;
    double milliseconds = 0.0;
    bool complete = false;
    uint32_t dropped = 0;
    uint32_t part = 0;
};
/// @brief CPU / GPU / スキニングの計測行をためる共有の置き場。プロセスに 1 つだけ (Capture() で取る)。
/// @note 書き込むスレッドは複数ある。CPU 行は AnimationWorkFrame を持つ更新スレッド、GPU 行は GPU プロファイラーのスナップショットを渡すレンダースレッド、スキニング行はスキニングを記録するスレッド。
///       配列・カウンター・書き出し済みフラグはすべて mutex で守る。path / warmup / samples などの設定値は初期化後に読み取り専用なので、ロックなしで読んでよい。
struct AnimationWorkCapture {
    static constexpr uint32_t CAPACITY = 3600;
    /// この mutex が守るもの: cpu / gpu / skin / skinningOrdinals の配列と、cpuCount / gpuCount / skinCount / warmed / lastBegin* / *Written などの全カウンター。
    /// 設定値 (path・warmup・samples・shareRate・batchCompatibility) は構築時に環境変数から 1 回読むだけで、以降書き換えないので対象外。
    std::mutex mutex;
    std::string path = ReadAnimationTraceEnv("FBZZ_ANIMATION_TRACE_OUTPUT");
    uint32_t warmup = ReadAnimationTraceCount("FBZZ_ANIMATION_TRACE_WARMUP", 210, 100000);
    uint32_t samples = ReadAnimationTraceCount("FBZZ_ANIMATION_TRACE_SAMPLES", 600, CAPACITY);
    uint32_t shareRate = ReadAnimationTraceCount("FBZZ_BONE_POSE_SHARE_HZ", 0, 1000);
    bool batchCompatibility = ReadAnimationTraceCount("FBZZ_ANIMATION_BATCH_CB", 0, 1) != 0;
    std::array<AnimationWorkRow, CAPACITY> cpu{};
    std::array<AnimationGpuWorkRow, CAPACITY * 3> gpu{};
    /// @note 同じパス・同じ元・同じ区分の GPU 行が取得済みか。
    bool HasGpuRow(const renderer::GpuPassProfile& pass, uint32_t part) const
    {
        const auto& source = pass.metadata;
        for (uint32_t index = 0; index < gpuCount; ++index) {
            const auto& row = gpu[index];
            if (row.physicalFrame == pass.physicalFrameSerial && row.deviceEpoch == pass.deviceEpoch && row.resourceFrame == source.applicationFrameSerial && row.sourceScene == source.sceneGeneration && row.viewId == source.viewId && row.part == part) {
                return true;
            }
        }
        return false;
    }
    std::array<AnimationSkinningCpuRow,CAPACITY * 2> skin{};
    /// @note 取得済みの CPU 行に、同じ元 (フレーム・シーン世代・エポック) で完結した行があるか。
    bool HasCompleteCpuSource(uint64_t resourceFrame, uint64_t sceneGeneration, uint64_t resourceEpoch) const
    {
        for (uint32_t index = 0; index < cpuCount; ++index) {
            if (cpu[index].MatchesCompleteSource(resourceFrame, sceneGeneration, resourceEpoch)) {
                return true;
            }
        }
        return false;
    }
    uint32_t skinCount=0;
    struct SkinningPassOrdinal {
        uint64_t resourceInstanceId=0,resourceEpoch=0,resourceFrame=UINT64_MAX,ordinal=0;
    };
    std::array<SkinningPassOrdinal,64> skinningOrdinals{};
    uint32_t warmed = 0, cpuCount = 0, gpuCount = 0, duplicateCpuFrames = 0;
    uint64_t lastStartedFrame = UINT64_MAX;
    uint64_t lastBeginNs = 0, lastBeginGeneration = 0, lastBeginEpoch = 0;
    bool cpuWritten = false, gpuWritten = false;
    uint32_t vertexGpuFrames = 0;
};
AnimationWorkCapture& Capture()
{
    // 全スレッド共有の唯一の実体。関数内 static は C++11 以降、最初の呼び出しが複数スレッドから同時でも 1 回だけ安全に初期化される (magic statics)。
    // 初期化のときに環境変数を読むので、設定値はこの時点で確定し、以後は変わらない。
    // @see https://en.cppreference.com/w/cpp/language/storage_duration 静的ローカル変数の初期化
    static AnimationWorkCapture capture;
    return capture;
}
void WriteAnimationCpuCapture(AnimationWorkCapture& capture)
{
    std::ostringstream text;
    text << "resourceFrame,sceneGeneration,resourceEpoch,totalNs,previousCbNs,currentCbNs,stateMachineNs,clipSelectionNs,boneHierarchyNs,legacyFkNs,boneApplicationNs,propagationRebuildNs,bakedFkNs,sideEffectsBoundsNs,bakePreparationNs,batchSubmitNs,animators,boneMatrices,cbUpdates,cbApiBytes,legacyPoses,bakedCpuPoses,bakedGpuPoses,poseCacheHits,poseCacheMisses,cbBulkPackets,wallBeginIntervalNs,poseObservationSchema,poseCountersAvailable,legacyBoneWritesAvailable,paletteApiCountersAvailable,sourceIdentityFinalized,sourceIdentityComplete,beginResourceFrame,beginSceneGeneration,beginResourceEpoch,endResourceFrame,endSceneGeneration,endResourceEpoch,posePathActors,poseLodGatePassed,poseReducedIntervalActors,poseRefreshEntered,poseHeld,poseLegacyFkCalls,poseBakedSuccesses,poseBindFallbackActors,poseOtherRefreshActors,legacyEvaluatedBoneWrites,previousPaletteUpdateCalls,previousPaletteApiBytes,currentPaletteUpdateCalls,currentPaletteApiBytes,bindPaletteUpdateCalls,bindPaletteApiBytes,heldCurrentPaletteUpdates,actualGpuPaletteBytesAvailable,actualGpuPaletteBytes,bakedEvaluatedBonesAvailable,bakedEvaluatedBones\n";
    for (uint32_t index = 0; index < capture.cpuCount; ++index) {
        const auto& row = capture.cpu[index];
        text << row.resourceFrame << ',' << row.sceneGeneration << ',' << row.resourceEpoch;
        for (uint64_t elapsed : row.nanoseconds) {
            text << ',' << elapsed;
        }
        text << ',' << row.animators << ',' << row.boneMatrices << ',' << row.cbUpdates << ',' << row.cbApiBytes
             << ',' << row.legacyPoses << ',' << row.bakedCpuPoses << ',' << row.bakedGpuPoses
             << ',' << row.poseCacheHits << ',' << row.poseCacheMisses << ',' << row.cbBulkPackets << ',' << row.wallBeginIntervalNs;
        text << ',' << AnimationWorkRow::POSE_OBSERVATION_SCHEMA << ',' << row.poseCountersAvailable
             << ',' << row.legacyBoneWritesAvailable << ',' << row.paletteApiCountersAvailable
             << ',' << row.sourceIdentityFinalized << ',' << row.HasCompleteSourceIdentity()
             << ',' << row.beginResourceFrame << ',' << row.beginSceneGeneration << ',' << row.beginResourceEpoch;
        for (const uint64_t value : {row.endResourceFrame, row.endSceneGeneration, row.endResourceEpoch}) {
            text << ',';
            if (row.sourceIdentityFinalized) {
                text << value;
            }
        }
        for (const uint64_t value : {row.posePathActors, row.poseLodGatePassed, row.poseReducedIntervalActors,
                row.poseRefreshEntered, row.poseHeld, row.poseLegacyFkCalls, row.poseBakedSuccesses,
                row.poseBindFallbackActors, row.poseOtherRefreshActors}) {
            text << ',';
            if (row.poseCountersAvailable) {
                text << value;
            }
        }
        text << ',';
        if (row.legacyBoneWritesAvailable) {
            text << row.legacyEvaluatedBoneWrites;
        }
        for (const uint64_t value : {row.previousPaletteUpdateCalls, row.previousPaletteApiBytes,
                row.currentPaletteUpdateCalls, row.currentPaletteApiBytes, row.bindPaletteUpdateCalls, row.bindPaletteApiBytes}) {
            text << ',';
            if (row.paletteApiCountersAvailable) {
                text << value;
            }
        }
        text << ',';
        if (row.poseCountersAvailable) {
            text << row.heldCurrentPaletteUpdates;
        }
        // CPU 側の計測であり、GPU 転送バイト数やベイク・キャッシュ再生で評価されたボーン数は含めない。
        text << ",0,,0,\n";
    }
    if (!util::file_io::WriteTextAtomic(capture.path + ".cpu.csv", text.str()))
        FBZZ_LOG_WARN("AnimationWorkTrace: unable to save completed CPU capture");
    std::ostringstream metadata;
    metadata << "samples=" << capture.cpuCount << "\nwarmed=" << capture.warmed
             << "\nduplicateCpuFrames=" << capture.duplicateCpuFrames << "\nposeShareHz=" << capture.shareRate
             << "\nclock=steady_clock_nanoseconds\ncbBytes=ResourceManager_Update_arguments_not_GPU_submitted_bytes\n";
    uint32_t sourceIdentityIncompleteRows = 0;
    for (uint32_t index = 0; index < capture.cpuCount; ++index)
        if (!capture.cpu[index].HasCompleteSourceIdentity()) {
            ++sourceIdentityIncompleteRows;
        }
    metadata << "poseObservationSchema=1\nsourceIdentityIncompleteRows=" << sourceIdentityIncompleteRows
             << "\nposeRefreshEntered=refresh_path_entry_not_successful_clip_evaluation"
                "\nlegacyEvaluatedBoneWrites=valid_direct_legacy_FK_palette_writes_not_loaded_skeleton_count"
                "\nposeBindFallbackActors=refresh_actors_with_observed_bind_palette_call"
                "\npaletteApiBytes=previous_current_bind_update_argument_bytes_not_GPU_submitted_bytes"
                "\nactualGpuPaletteBytesAvailable=0\nbakedEvaluatedBonesAvailable=0"
                "\nnearPromotionAvailable=0\nresetHistoryCountersAvailable=0\ninterpolationWorkAvailable=0"
                "\nsourceIdentityIncompleteRowsExcludedFromCpuGpuAndSkinJoins=1\n";
    metadata << AnimationPhaseDistributionConditions();
    util::file_io::WriteTextAtomic(capture.path + ".conditions.txt", metadata.str());
    capture.cpuWritten = true;
}
void WriteAnimationGpuCapture(AnimationWorkCapture& capture)
{
    std::ostringstream text;
    text.precision(12);
    text << "resourceFrame,physicalFrame,deviceEpoch,sceneGeneration,resourceEpoch,viewId,gpuMs,snapshotComplete,droppedPassCount,part\n";
    for (uint32_t index = 0; index < capture.gpuCount; ++index) {
        const auto& row = capture.gpu[index];
        text << row.resourceFrame << ',' << row.physicalFrame << ',' << row.deviceEpoch << ',' << row.sourceScene
             << ',' << row.sourceResourceEpoch << ',' << row.viewId << ',' << row.milliseconds
             << ',' << row.complete << ',' << row.dropped << ',' << row.part << '\n';
    }
    if (!util::file_io::WriteTextAtomic(capture.path + ".gpu.csv", text.str()))
        FBZZ_LOG_WARN("AnimationWorkTrace: unable to save completed GPU capture");
    capture.gpuWritten = true;
}
}

namespace animation_phase_detail {
struct Ledger::Entry {
    Key key;
    Source source;
    float interval=0,credit=0;
    uint64_t version=0,rejectionEpoch=0;
    bool issued=false;
};
namespace {
/// std::atomic_flag を「待たないロック (try-lock)」として使う小さな RAII。claimed が true のときだけ解放する。
/// 用語: atomic_flag は test_and_set (立てて、前の値を返す) と clear (下ろす) だけを持つ最小の atomic。mutex と違い、取れなければ待たずに即座に失敗を返せる。
/// 取得は acquire、解放は release にして対にしている。解放側の release より前に行った台帳の書き込みが、次に取得に成功したスレッドから必ず見える (happens-before)。
/// acquire / release の理由: 中の台帳データを守る (relaxed では前のスレッドの書き込みが見えない恐れがある) ため。seq_cst ほどの全体順序は要らない。
/// @see https://en.cppreference.com/w/cpp/atomic/atomic_flag std::atomic_flag
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
struct Lease {
    std::atomic_flag& flag;
    bool claimed;
    explicit Lease(std::atomic_flag& f):flag(f),claimed(!f.test_and_set(std::memory_order_acquire)) {}
    ~Lease()
    {
        if (claimed) {
            flag.clear(std::memory_order_release);
        }
    }
};
uint64_t Mix(uint64_t value)
{
    value ^= value >> 30;
    value *= UINT64_C(0xbf58476d1ce4e5b9);
    value ^= value >> 27;
    value *= UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}
bool Next(const Source& previous,const Source& current)
{
    if(previous.resourceFrame==UINT64_MAX || previous.timeFrame==UINT64_MAX
        || previous.resourceFrame+1!=current.resourceFrame || previous.timeFrame+1!=current.timeFrame) {
        return false;
    }
    auto adjusted = previous;
    adjusted.resourceFrame = current.resourceFrame;
    adjusted.timeFrame = current.timeFrame;
    return adjusted==current;
}
}
uint64_t HashKey(const Key& key)
{
    return Mix(key.componentLifetime)^Mix((uint64_t{key.entityGeneration}<<32)|key.entityIndex);
}
float InitialCredit(const Key& key,float interval)
{
    if(key.componentLifetime==0 || !std::isfinite(interval) || interval<=math::EPSILON || interval>1.0f) {
        return 0;
    }
    const float value=interval*(static_cast<float>(HashKey(key)&UINT64_C(65535))/65536.0f);
    return (std::min)(value,std::nextafter(interval,0.0f));
}
bool CreditDue(bool normalDue,float elapsed,float interval,float credit)
{
    return !normalDue && std::isfinite(elapsed) && std::isfinite(interval) && std::isfinite(credit)
        && elapsed>=0 && interval>math::EPSILON && interval<=1.0f && credit>0 && credit<interval
        && elapsed+credit+math::EPSILON>=interval;
}
Ledger::Ledger(uint32_t capacity)
{
    if(!capacity || capacity>CAPACITY) {
        return;
    }
    uint32_t slots = 1;
    while (slots < capacity * 2) {
        slots *= 2;
    }
    auto entries=std::unique_ptr<Entry[]>(new(std::nothrow)Entry[capacity]);
    auto table=std::unique_ptr<uint32_t[]>(new(std::nothrow)uint32_t[slots]{});
    if(!entries || !table) {
        return;
    }
    m_entries = std::move(entries);
    m_slots = std::move(table);
    m_capacity = capacity;
    m_slotCount = slots;
}
Ledger::~Ledger()=default;
uint32_t Ledger::Find(const Key& key) const
{
    if(!m_slotCount || !key.componentLifetime) {
        return NO_ENTRY;
    }
    uint32_t slot=static_cast<uint32_t>(HashKey(key))&(m_slotCount-1);
    for(uint32_t probe=0;probe<m_slotCount;++probe,slot=(slot+1)&(m_slotCount-1)) {
        const uint32_t stored = m_slots[slot];
        if (!stored) {
            return NO_ENTRY;
        }
        if(m_entries[stored-1].key==key) {
            return stored-1;
        }
    }
    return NO_ENTRY;
}
Ticket Ledger::Prepare(const Key& key,const Source& source,float interval,bool eligible)
{
    Ticket ticket;
    ticket.key = key;
    ticket.source = source;
    ticket.interval = interval;
    eligible=eligible && key.componentLifetime!=0 && std::isfinite(interval) && interval>math::EPSILON && interval<=1.0f;
    // 呼ばれるスレッド: アニメーションを更新するスレッド。通常は 1 本だけが入る前提で、台帳 (m_entries / m_slots / m_count) に mutex は付けていない。
    // 万一 2 本が同時に入ったときは、後から来た側が待たずに諦める。待つ (mutex) 代わりに諦めるのは、診断用の台帳が更新スレッドを止めてはいけないため。
    // 諦めた側は m_rejectionEpoch を進める。これは「重なりが起きた」印で、重なりの前に配ったチケットは Complete で版の不一致として弾かれ、履歴もリセットされる。
    // 結果として、重なりが起きても台帳の中身は壊れず、その回の判定が「無かったこと」になるだけで済む。
    Lease lease(m_owned);
    if (!lease.claimed) {
        // 重なりの印を進める。acq_rel (読み書き両方の順序付け) にしているのは、別スレッドが load(acquire) で読んだときに、この加算の前の出来事が見える側に回るため。
        // 値そのものは単調増加するカウンターなので、数が合えばよく、ABA 問題 (A→B→A と戻って変化に気付けないこと) も起きない。
        m_rejectionEpoch.fetch_add(1, std::memory_order_acq_rel);
        return ticket;
    }
    uint32_t index=Find(key);
    if(index==NO_ENTRY) {
        if(!eligible) {
            return ticket;
        }
        if (m_count >= m_capacity) {
            ticket.capacityRejected = true;
            return ticket;
        }
        index = m_count++;
        auto& entry = m_entries[index];
        entry.key = key;
        entry.source = source;
        entry.interval = interval;
        uint32_t slot=static_cast<uint32_t>(HashKey(key))&(m_slotCount-1);
        while (m_slots[slot]) {
            slot = (slot + 1) & (m_slotCount - 1);
        }
        m_slots[slot] = index + 1;
    } else {
        auto& entry=m_entries[index];
        if(!eligible || interval!=entry.interval || !Next(entry.source,source)
            || entry.rejectionEpoch!=m_rejectionEpoch.load(std::memory_order_acquire)) {
            entry.credit=0;
        }
        entry.source = source;
        entry.interval = interval;
    }
    auto& entry=m_entries[index];
    if (entry.version == UINT64_MAX) {
        entry.credit = 0;
        entry.issued = true;
        return ticket;
    }
    ++entry.version;
    // この時点の「重なりの印」をチケットとエントリーに記録する。Complete のときに同じ値か比べ、間に重なりが起きていたかを知る。
    // 台帳の本体はロックを取った (Lease の) 中にあるので、ここは自分のスレッドの読み取りで足りるが、他のスレッドの fetch_add (acq_rel) と対になるよう acquire にしてある。
    entry.rejectionEpoch = m_rejectionEpoch.load(std::memory_order_acquire);
    ticket.index = index;
    ticket.version = entry.version;
    ticket.rejectionEpoch = entry.rejectionEpoch;
    ticket.tracked = true;
    ticket.eligible = eligible;
    ticket.canSeed = eligible && !entry.issued;
    ticket.credit = eligible ? entry.credit : 0;
    return ticket;
}
bool Ledger::Complete(const Ticket& ticket,const RefreshOutcome& outcome,bool coherentEligible,float& seededCredit)
{
    seededCredit = 0;
    if (!ticket.tracked) {
        return false;
    }
    // Prepare で受け取ったチケットを使って結果を台帳へ反映する。呼ばれるスレッドと排他の考え方は Prepare と同じ (取れなければ諦める)。
    // Prepare と Complete の間に別の Lease が割り込んだ場合は、ticket.rejectionEpoch と現在の m_rejectionEpoch が食い違うので、下の比較で結果を捨てる。
    Lease lease(m_owned);
    if (!lease.claimed) {
        m_rejectionEpoch.fetch_add(1, std::memory_order_acq_rel);
        return false;
    }
    if(ticket.index>=m_count) {
        return false;
    }
    auto& entry=m_entries[ticket.index];
    if(!(entry.key==ticket.key) || entry.version!=ticket.version) {
        return false;
    }
    if(!coherentEligible || !ticket.eligible || ticket.rejectionEpoch!=m_rejectionEpoch.load(std::memory_order_acquire)) {
        entry.credit = 0;
        return false;
    }
    if(outcome.refreshEntered) {
        entry.credit=0;
    }
    if(!outcome.refreshEntered || !outcome.successfulLegacy || entry.issued) {
        return false;
    }
    entry.issued = true;
    entry.credit = seededCredit = InitialCredit(entry.key, ticket.interval);
    return true;
}
void Ledger::Cancel(const Key& key)
{
    // 対象のエントリーを無効化する (クレジットを 0、版を進めてチケットを失効させる)。呼ばれるスレッドと排他の考え方は Prepare と同じ。
    // 諦めた場合に何も書き換えないで epoch だけ進めるのは、取り消しを取りこぼしても、重なりの印で以後のチケットが失効するので安全側に倒れるため。
    Lease lease(m_owned);
    if (!lease.claimed) {
        m_rejectionEpoch.fetch_add(1, std::memory_order_acq_rel);
        return;
    }
    const uint32_t index = Find(key);
    if (index == NO_ENTRY) {
        return;
    }
    auto& entry = m_entries[index];
    entry.credit = 0;
    if(entry.version!=UINT64_MAX) {
        ++entry.version;
    } else entry.issued=true;
}
}
namespace {
/// 位相分散 (アニメーションの更新タイミングをずらす) 診断の状態。プロセスに 1 つ。
/// ledger は構築時に 1 回作るだけで、その後ポインターは変わらない。中身の排他は Ledger 自身の Lease が担う。
/// seeds などの数値は、診断として出力するだけの回数。ほかのデータの可視性を担わないので、すべて relaxed の fetch_add / load で足りる (原子的に増えさえすればよい)。
struct PhaseState {
    bool requested=ReadAnimationTraceCount("FBZZ_ANIMATION_PHASE_DISTRIBUTION",0,1)!=0;
    std::unique_ptr<animation_phase_detail::Ledger> ledger=requested
        ?std::unique_ptr<animation_phase_detail::Ledger>(new(std::nothrow)animation_phase_detail::Ledger):nullptr;
    std::atomic_flag modeLogged=ATOMIC_FLAG_INIT,seedLogged=ATOMIC_FLAG_INIT;
    /// modeLogged / seedLogged は「ログを最初の 1 回だけ出す」ための旗。test_and_set は 1 回目だけ false を返すので、複数スレッドが同時に来ても 1 人だけがログを出せる。
    /// 旗の前後で守るデータは無い (ログ出力はこの旗と無関係) ので relaxed でよい。
    std::atomic<uint64_t> seeds{0},creditDues{0},sampledCreditDues{0},capacityRejects{0};
};
PhaseState& Phase()
{
    // 全スレッド共有の唯一の実体 (関数内 static の初期化はスレッドセーフ)。環境変数を読んで requested と ledger が決まる。
    static PhaseState state;
    return state;
}
}
bool BeginAnimationPhaseDistribution(uint64_t resourceFrame,uint64_t timeFrame,uint64_t sceneGeneration)
{
    auto& state=Phase();
    // 呼ばれるスレッド: アニメーション更新の開始点 (1 フレームに 1 回)。最初の 1 回だけモードをログに出す。
    // どのスレッドが最初に来ても同じログなので、誰が出すかは問わない。relaxed の理由は PhaseState の説明を参照。
    if(!state.modeLogged.test_and_set(std::memory_order_relaxed))
        FBZZ_LOG_INFO("AnimationPhaseDistribution mode=%u resourceFrame=%llu timeFrame=%llu sceneGeneration=%llu",
            state.requested?1u:0u,static_cast<unsigned long long>(resourceFrame),static_cast<unsigned long long>(timeFrame),static_cast<unsigned long long>(sceneGeneration));
    return state.requested && state.ledger!=nullptr;
}
bool AnimationPhaseDistributionEnabled()
{
    auto& state = Phase();
    return state.requested && state.ledger != nullptr;
}
animation_phase_detail::Ticket PrepareAnimationPhaseDistribution(const animation_phase_detail::Key& key,
    const animation_phase_detail::Source& source,float interval,bool eligible)
{
    auto& state = Phase();
    if (!state.ledger) {
        return {};
    }
    auto ticket=state.ledger->Prepare(key,source,interval,eligible);
    if (ticket.capacityRejected) {
        state.capacityRejects.fetch_add(1, std::memory_order_relaxed);
    }
    return ticket;
}
void CancelAnimationPhaseDistribution(const animation_phase_detail::Key& key)
{
    auto& state = Phase();
    if (state.ledger) {
        state.ledger->Cancel(key);
    }
}
void CompleteAnimationPhaseDistribution(const animation_phase_detail::Ticket& ticket,
    const animation_phase_detail::RefreshOutcome& outcome,bool coherentEligible)
{
    auto& state = Phase();
    if (!state.ledger) {
        return;
    }
    float credit = 0;
    if(!state.ledger->Complete(ticket,outcome,coherentEligible,credit)) {
        return;
    }
    state.seeds.fetch_add(1,std::memory_order_relaxed);
    if(!state.seedLogged.test_and_set(std::memory_order_relaxed))
        FBZZ_LOG_INFO("AnimationPhaseDistributionSeed applied=1 resourceFrame=%llu timeFrame=%llu sceneGeneration=%llu entityIndex=%u entityGeneration=%u componentLifetime=%llu interval=%.9g credit=%.9g firstCycleOnly=1 source=successfulSafeLegacyPose",
            static_cast<unsigned long long>(ticket.source.resourceFrame),static_cast<unsigned long long>(ticket.source.timeFrame),static_cast<unsigned long long>(ticket.source.sceneGeneration),
            ticket.key.entityIndex,ticket.key.entityGeneration,static_cast<unsigned long long>(ticket.key.componentLifetime),static_cast<double>(ticket.interval),static_cast<double>(credit));
}
void CountAnimationPhaseCreditDue()
{
    auto& state = Phase();
    // 呼ばれるスレッド: アニメーションの更新スレッド。複数のワーカーが並列にアニメーターを更新するなら同時に来うる。
    // 同時に来ても取りこぼさないよう、読んで足して書くのではなく fetch_add (1 つの不可分な操作) で数える。
    // CurrentAnimationWorkRow はこのスレッドの thread_local を見るので、計測フレームを持つスレッドだけが sampledCreditDues を数える。
    state.creditDues.fetch_add(1, std::memory_order_relaxed);
    if(CurrentAnimationWorkRow()) {
        state.sampledCreditDues.fetch_add(1,std::memory_order_relaxed);
    }
}
std::string AnimationPhaseDistributionConditions()
{
    auto& state = Phase();
    std::ostringstream text;
    // 呼ばれるスレッド: 計測の書き出しなど。各カウンターを別々に relaxed で読むので、同時に数えているスレッドがいると、値同士が同じ瞬間のものとは限らない。
    // 診断の出力用で、厳密な整合は要らない。
    text << "phaseDistributionRequested=" << state.requested << "\nphaseSeeds=" << state.seeds.load(std::memory_order_relaxed)
         << "\nphaseCreditDue=" << state.creditDues.load(std::memory_order_relaxed)
         << "\nphaseCreditDueInCpuTraceSamples=" << state.sampledCreditDues.load(std::memory_order_relaxed)
         << "\nphaseCapacityRejects=" << state.capacityRejects.load(std::memory_order_relaxed)
         << "\nphaseLedgerCapacity=8192\nphaseSemantics=one_early_next_refresh_then_original_reset_zero\n";
    return text.str();
}

AnimationWorkRow* CurrentAnimationWorkRow()
{
    return s_animationWorkRow;
}
uint32_t AnimationPoseShareRate()
{
    return Capture().shareRate;
}
bool AnimationCompatibilityBatchRequested()
{
    return Capture().batchCompatibility;
}
bool AnimationGpuTraceRequested()
{
    return !Capture().path.empty();
}
void AssignAnimationSkinningPassOrdinal(AnimationSkinningCpuRow& row)
{
    auto& capture=Capture();
    // 呼ばれるスレッド: スキニングの CPU 行を記録するスレッド。passOrdinal の表 (skinningOrdinals) は、ほかの記録関数と同じ capture.mutex で守る。
    // ロックの範囲は表の探索と更新の全体。読んで・番号を進めて・書く 3 手が途中で割り込まれると、同じ番号を 2 つの行に配ってしまうため、ひとまとめにしている。
    std::lock_guard lock(capture.mutex);
    // 上限付きの診断状態は整数の識別情報だけを保持し、シーン・資源・バッファの寿命を延ばさない。
    for(auto& state:capture.skinningOrdinals) {
        if(state.resourceInstanceId!=0 && state.resourceInstanceId!=row.resourceInstanceId) {
            continue;
        }
        if(state.resourceInstanceId!=row.resourceInstanceId || state.resourceEpoch!=row.resourceEpoch || state.resourceFrame!=row.resourceFrame) {
            state={row.resourceInstanceId,row.resourceEpoch,row.resourceFrame,0};
        }
        row.passOrdinalWithinResourceFrame=++state.ordinal;
        return;
    }
}

namespace {
/// @note スキニング CPU 行の CSV ヘッダー行を書く。列の順序は WriteSkinCpuCsvRow と同じにする。
void WriteSkinCpuCsvHeader(std::ostream& out)
{
    out<<"resourceFrame,sceneGeneration,resourceEpoch,totalNs,profilerBeginViewSyncNs,boneReplayCpuSubmitNs,vertexSkinningCpuSubmitNs"
      ",resourceInstanceId,passOrdinalWithinResourceFrame,renderersVisited,renderersEligible,alreadyCurrentReuse,requestedDispatches,requestedVertexCount"
      ",sourceCacheHits,sourceCacheMisses,sourceCreateAttempts,sourceCreateSuccesses,sourceReleaseCalls,sourceCopyBytes"
      ",outputCreateAttempts,outputCreateSuccesses,outputReleaseCalls,outputCapacityRejects,bonePaletteUploadCalls,bonePaletteUploadBytes"
      ",backendRowPoolCreateAttempts,backendRowPoolCreateSuccesses,backendRowPoolReuses,backendDispatchAttempts,backendDispatchSuccesses,backendDispatchedVertexCount"
      ",signatureVectors,signatureBytes,signatureCapacityBytes,signatureAllocationLowerBound"
      ",signatureBuildNs,signatureGrowthPushNs,signatureCompareNs,signaturePublicationMoveNs,signatureReserveNs"
      ",signatureBuildCalls,signatureGrowthPushCalls,signatureCompareCalls,signaturePublicationMoveCalls,signatureReserveCalls"
      ",signaturePayloadAllocationCalls,signaturePayloadAllocationBytes,signatureGrowthRelocatedLogicalBytes"
      ",signatureClockPairCount,signatureClockProbeNs,unattributedSkinningNs"
      ",signatureAssignNs,signatureAssignCalls,signatureAssignCopyLogicalBytes,signatureClearNs,signatureClearCalls"
      ",signatureDestinationPayloadAllocationCalls,signatureDestinationPayloadAllocationBytes"
      ",signatureScratchAcquireNs,signatureScratchAcquireCalls"
      ",signatureScratchStorageAllocationCalls,signatureScratchStorageAllocationBytes"
      ",signatureScratchPoolPointerAllocationCalls,signatureScratchPoolPointerAllocationBytes"
      ",signatureScratchRetainedPayloadBytes,signatureScratchRetainedStorageBytes,signatureScratchRetainedPointerPayloadBytes,signatureScratchSlotsAtPassEnd"
      ",demandScopeActive,sceneObjectCount,sceneAnimatorComponentCount,sceneSkinnedRendererComponentCount"
      ",activeManagedScriptEntries,activeReflectionProbes,activeReflectionSceneProbes,activeLightProbeVolumes,activeLightProbeBakeConsumers,activeInstancedComponents"
      ",demandObservedRenderers,provisionalColorExcludedRenderers,conservativeNonColorRequiredRenderers,provisionalNoKnownConsumerRenderers"
      ",legacyEnteredRenderers,renderersWithOutputRequests,nativePublishedRenderers";
    for(const char* name:skinning_demand_detail::REASON_NAMES) {
    out<<",demandReason_"<<name;
    }
    out<<",demandClassifierVersion";
    for(const char* name:skinning_demand_detail::INPUT_NAMES) {
    out<<",inputRenderers_"<<name;
    }
    out<<",sourceObservedSlots,sourceBasePathSlots,sourceMorphPathSlots,sourceDiffersFromBaseSlots"
      ",sourceLookupNonNullBasePathSlots,sourceLookupNonNullMorphPathSlots,sourceLookupNullSlots,sourceNativeVersionZeroSlots,boneBakeQueuedReplayRows\n";
}

/// @note スキニング CPU 行を CSV の 1 行として書く。列の順序は WriteSkinCpuCsvHeader と同じにする。
void WriteSkinCpuCsvRow(std::ostream& out, const AnimationSkinningCpuRow& entry)
{
    out<<entry.resourceFrame<<','<<entry.sceneGeneration<<','<<entry.resourceEpoch<<','<<entry.totalNs<<','<<entry.profilerSyncNs<<','<<entry.replaySubmitNs<<','<<entry.vertexSubmitNs
        <<','<<entry.resourceInstanceId<<','<<entry.passOrdinalWithinResourceFrame<<','<<entry.renderersVisited<<','<<entry.renderersEligible<<','<<entry.alreadyCurrentReuse
        <<','<<entry.requestedDispatches<<','<<entry.requestedVertexCount<<','<<entry.sourceCacheHits<<','<<entry.sourceCacheMisses<<','<<entry.sourceCreateAttempts
        <<','<<entry.sourceCreateSuccesses<<','<<entry.sourceReleaseCalls<<','<<entry.sourceCopyBytes<<','<<entry.outputCreateAttempts<<','<<entry.outputCreateSuccesses
        <<','<<entry.outputReleaseCalls<<','<<entry.outputCapacityRejects<<','<<entry.requests.bonePaletteUploadCalls<<','<<entry.requests.bonePaletteUploadBytes
        <<','<<entry.requests.backendRowPoolCreateAttempts<<','<<entry.requests.backendRowPoolCreateSuccesses<<','<<entry.requests.backendRowPoolReuses
        <<','<<entry.requests.backendDispatchAttempts<<','<<entry.requests.backendDispatchSuccesses<<','<<entry.requests.backendDispatchedVertexCount
        <<','<<entry.signatureVectors<<','<<entry.signatureBytes<<','<<entry.signatureCapacityBytes<<','<<entry.signatureAllocationLowerBound
        <<','<<entry.signatureBuildNs<<','<<entry.signatureGrowthPushNs<<','<<entry.signatureCompareNs<<','<<entry.signaturePublicationMoveNs<<','<<entry.signatureReserveNs
        <<','<<entry.signatureBuildCalls<<','<<entry.signatureGrowthPushCalls<<','<<entry.signatureCompareCalls<<','<<entry.signaturePublicationMoveCalls<<','<<entry.signatureReserveCalls
        <<','<<entry.signaturePayloadAllocationCalls<<','<<entry.signaturePayloadAllocationBytes<<','<<entry.signatureGrowthRelocatedLogicalBytes
        <<','<<entry.signatureClockPairCount<<','<<entry.signatureClockProbeNs<<','<<entry.unattributedSkinningNs
        <<','<<entry.signatureAssignNs<<','<<entry.signatureAssignCalls<<','<<entry.signatureAssignCopyLogicalBytes<<','<<entry.signatureClearNs<<','<<entry.signatureClearCalls
        <<','<<entry.signatureDestinationPayloadAllocationCalls<<','<<entry.signatureDestinationPayloadAllocationBytes
        <<','<<entry.signatureScratchAcquireNs<<','<<entry.signatureScratchAcquireCalls
        <<','<<entry.signatureScratchStorageAllocationCalls<<','<<entry.signatureScratchStorageAllocationBytes
        <<','<<entry.signatureScratchPoolPointerAllocationCalls<<','<<entry.signatureScratchPoolPointerAllocationBytes
        <<','<<entry.signatureScratchRetainedPayloadBytes<<','<<entry.signatureScratchRetainedStorageBytes<<','<<entry.signatureScratchRetainedPointerPayloadBytes<<','<<entry.signatureScratchSlotsAtPassEnd
        <<','<<entry.demandScopeActive<<','<<entry.sceneObjectCount<<','<<entry.sceneAnimatorComponentCount<<','<<entry.sceneSkinnedRendererComponentCount
        <<','<<entry.activeManagedScriptEntries<<','<<entry.activeReflectionProbes<<','<<entry.activeReflectionSceneProbes<<','<<entry.activeLightProbeVolumes<<','<<entry.activeLightProbeBakeConsumers<<','<<entry.activeInstancedComponents
        <<','<<entry.demandObservedRenderers<<','<<entry.provisionalColorExcludedRenderers<<','<<entry.conservativeNonColorRequiredRenderers<<','<<entry.provisionalNoKnownConsumerRenderers
        <<','<<entry.legacyEnteredRenderers<<','<<entry.renderersWithOutputRequests<<','<<entry.nativePublishedRenderers;
    for(uint64_t count:entry.outputDemandReasonRenderers) {
        out<<','<<count;
    }
    out<<','<<entry.demandClassifierVersion;
    for(uint64_t count:entry.inputObservedRenderers) {
        out<<','<<count;
    }
    out<<','<<entry.sourceObservedSlots<<','<<entry.sourceBasePathSlots<<','<<entry.sourceMorphPathSlots<<','<<entry.sourceDiffersFromBaseSlots
        <<','<<entry.sourceLookupNonNullBasePathSlots<<','<<entry.sourceLookupNonNullMorphPathSlots<<','<<entry.sourceLookupNullSlots
        <<','<<entry.sourceNativeVersionZeroSlots<<','<<entry.boneBakeQueuedReplayRows<<'\n';
}

}

void CaptureAnimationSkinningCpuWork(const AnimationSkinningCpuRow& row)
{
    // 呼ばれるスレッド: スキニングの記録スレッド (レンダリング側)。CPU 行は更新スレッドが書くので、同じ capture.mutex で突き合わせる。
    // path は構築後に変わらない設定値なので、ロックの前に読んでよい。空なら計測無効で、ロックも取らずに戻る (計測しないときの負担を 0 にするため)。
    // 取得が有効なとき、対応する CPU 側の記録がある行だけを保持する。
    auto& capture = Capture();
    if (capture.path.empty()) {
        return;
    }
    // 以降 skin / skinCount / cpu / cpuCount を読み書きするので、capture.mutex を取る。HasCompleteCpuSource が読む cpu の配列は更新スレッドが同時に書きうるため、ロックの外では読めない。
    // ファイル書き出し (WriteTextAtomic) までロックを持ったままにしているのは、診断で 1 回しか起きず、書き出し中に配列が増えて内容が食い違うのを避けるため。
    std::lock_guard lock(capture.mutex);
    const bool found=capture.HasCompleteCpuSource(row.resourceFrame, row.sceneGeneration, row.resourceEpoch);
    if(!found || capture.skinCount>=capture.skin.size()) {
        return;
    }
    capture.skin[capture.skinCount++]=row;
    if(capture.cpuCount!=capture.samples || row.resourceFrame!=capture.cpu[capture.cpuCount-1].resourceFrame) {
        return;
    }
    // 予定の標本数がそろったら、CSV (ヘッダー行と各行) を組み立てて保存する。
    // 列の順序は、ヘッダーと各行の出力で同じにする。
    std::ostringstream text;
    WriteSkinCpuCsvHeader(text);
    for(uint32_t index=0;index<capture.skinCount;++index) {
        WriteSkinCpuCsvRow(text, capture.skin[index]);
    }
    // 途中の状態が残らないよう、ファイルは原子的に書き込む。
    if (!util::file_io::WriteTextAtomic(capture.path + ".skin-cpu.csv", text.str())) {
        FBZZ_LOG_WARN("AnimationWorkTrace: unable to save skinning CPU capture");
    }
}
namespace animation_actor_detail {
struct ActorFrameRow {
    uint64_t resourceFrame=0,sceneGeneration=0,resourceEpoch=0,resourceInstance=0,timeFrame=0,updateOrdinal=0;
    uint64_t endResourceFrame=0,endSceneGeneration=0,endResourceEpoch=0,endResourceInstance=0;
    uint64_t observedActors=0,pendingActors=0,storedActors=0,actorRowsDropped=0,completeActors=0,missingAfterRun=0,missingAtFrameEnd=0,duplicateActors=0;
    uint64_t animatorEntityPopulation=0;
    std::array<uint64_t,4> excludedActors{};
    uint64_t refreshActors=0,heldActors=0,dueActors=0,forcedRefreshActors=0,sameDesiredAvailable=0,sameDesiredActors=0;
    uint64_t consecutiveHeldAvailable=0,consecutiveHeldActors=0,heldSameDesiredActors=0,compareArgumentBytes=0;
    bool sourceFinalized=false,sourceComplete=false;
};
struct HistoryEntry {
    ActorKey key;
    HeldHistory history;
    uint64_t pendingOrdinal = 0;
    uint32_t pendingIndex = 0;
};
struct ActorCapture {
    static constexpr uint32_t HASH_CAPACITY=HISTORY_CAPACITY*2;
    /// owned: 1 フレーム分の記録を「今どのフレームが握っているか」を示す旗。try-lock として使い (TryClaimCapture / ReleaseCapture)、取れなかったら待たずに諦める。
    /// 取得 acquire・解放 release の対で、前に握っていたスレッドが書いた記録 (下の非 atomic のメンバー) が、次に握ったスレッドから必ず見える。
    std::atomic_flag owned=ATOMIC_FLAG_INIT;
    /// owned を取れず諦めたフレームの数。取れなかった側のスレッドが加算し、記録を握っているスレッドが読むので atomic にしている。
    /// 順序指定を省略している (既定の seq_cst)。診断用で性能が問題になる場所ではなく、最も単純な指定を選んだ。
    std::atomic<uint64_t> rejectedOverlapFrames{0};
    std::string path;
    uint32_t warmup=0,samples=0,warmed=0,sampleCount=0,pendingCount=0,actorCount=0,historyCount=0;
    uint64_t ordinal=0,lastFrame=UINT64_MAX,lastTimeFrame=UINT64_MAX,lastScene=0,lastEpoch=0,lastInstance=0;
    uint64_t duplicateFrames=0,sourceDiscontinuities=0,frameGaps=0,pendingOverflow=0,actorOverflow=0,historyOverflow=0;
    uint64_t sampledObservedActors=0,warmObservedActors=0,incompleteActors=0,incompleteFrames=0;
    uint32_t pendingHighWater=0,historyHighWater=0,actorHighWater=0;
    bool sampled=false,written=false,frameOpen=false;
    uint64_t overlapAtBegin=0;
    ActorFrameRow current;
    std::array<ActorRow,HISTORY_CAPACITY> pending{};
    /// @note 実行時に確保し、巨大なコンパイル時集成体を作らずに行数の上限を固定する。
    std::unique_ptr<ActorRow[]> actors=std::make_unique<ActorRow[]>(ACTOR_CAPACITY);
    std::array<ActorFrameRow,FRAME_CAPACITY> frames{};
    std::array<HistoryEntry,HISTORY_CAPACITY> histories{};
    std::array<uint32_t,HASH_CAPACITY> slots{};
    void CutHistory()
    {
        slots.fill(0);
        historyCount = 0;
    }
    uint32_t FindHistory(ActorRow& row)
    {
        const auto& k=row.key;
        uint64_t hash=k.componentLifetime ^ (uint64_t{k.entityIndex}<<32) ^ k.entityGeneration;
        hash ^= k.sceneGeneration*0x9e3779b97f4a7c15ULL ^ k.resourceInstance ^ k.resourceEpoch;
        hash ^= hash >> 33;
        hash *= 0xff51afd7ed558ccdULL;
        hash ^= hash >> 33;
        uint32_t slot=static_cast<uint32_t>(hash)&(HASH_CAPACITY-1);
        for(uint32_t probe=0;probe<HASH_CAPACITY;++probe,slot=(slot+1)&(HASH_CAPACITY-1)) {
            const uint32_t entry=slots[slot];
            if(entry && SameActorLifetime(histories[entry-1].key,k)) {
                return entry-1;
            }
            if(!entry) {
                uint32_t index=0;
                if (!ClaimBoundedSlot(historyCount, HISTORY_CAPACITY, index)) {
                    ++historyOverflow;
                    return NO_HISTORY;
                }
                histories[index] = {};
                histories[index].key = k;
                slots[slot] = index + 1;
                historyHighWater = (std::max)(historyHighWater, historyCount);
                return index;
            }
        }
        ++historyOverflow;
        return NO_HISTORY;
    }
};
}
namespace {
/// 現在そのスレッドで処理中のアクター 1 人分の行を指す。thread_local なので、スレッドごとに別の実体で、ロックは要らない (s_animationWorkRow と同じ考え方)。
/// AnimationActorScope が入れ子で付け外しする。ほかのスレッドへは見えないので、別スレッドで走る処理の観測はこの行へ入らない。
thread_local animation_actor_detail::ActorRow* s_animationActorRow=nullptr;
struct ActorCaptureConfig {
    std::string path=ReadAnimationTraceEnv("FBZZ_ANIMATION_ACTOR_TRACE_OUTPUT");
    uint32_t warmup=0,samples=0;
    ActorCaptureConfig() {
        if(path.empty()) {
            return;
        }
        warmup=ReadAnimationTraceCount("FBZZ_ANIMATION_ACTOR_TRACE_WARMUP",120,100000);
        samples=ReadAnimationTraceCount("FBZZ_ANIMATION_ACTOR_TRACE_SAMPLES",120,animation_actor_detail::FRAME_CAPACITY);
    }
};
/// @note 取得を待たない方式により、同一スレッドの再入時に非再帰ミューテックスを取り直さない。
/// 用語: 再入 (reentrancy) とは、処理の途中で同じ処理がもう一度呼ばれること。非再帰の mutex で同じスレッドが 2 回ロックするとデッドロック (誰も進めず永遠に待つ状態) になる。
/// try-lock なら取れなかった時点で即座に諦めるので、再入してもデッドロックしない。
/// 寿命: 取得に成功したら、デストラクターで解放する。ただし AnimationActorFrame のコンストラクターは取得を成功させたとき lease.acquired を false に書き換えて解放を取り消し、握りっぱなしを AnimationActorFrame のデストラクターへ引き継ぐ。
struct ActorCaptureLease {
    animation_actor_detail::ActorCapture& capture;
    bool acquired;
    explicit ActorCaptureLease(animation_actor_detail::ActorCapture& c):capture(c),acquired(animation_actor_detail::TryClaimCapture(c.owned)) {}
    ~ActorCaptureLease()
    {
        if (acquired) {
            animation_actor_detail::ReleaseCapture(capture.owned);
        }
    }
};
ActorCaptureConfig& ActorConfig()
{
    static ActorCaptureConfig config;
    return config;
}
animation_actor_detail::ActorCapture& ActorCaptureStorage()
{
    // 全スレッド共有の唯一の実体。ActorCapture は配列が大きいので、スタックや静的領域に直接置かず make_unique でヒープに確保する。
    // 関数内 static の初期化はスレッドセーフだが、中身の読み書きの排他は owned の旗 (ActorCaptureLease) が担う。
    static auto capture=std::make_unique<animation_actor_detail::ActorCapture>();
    return *capture;
}
void WriteActorCapture(animation_actor_detail::ActorCapture& c)
{
    using namespace animation_actor_detail;
    std::ostringstream actors;
    actors.precision(9);
    actors << "schema,resourceFrame,sceneGeneration,resourceEpoch,resourceInstance,timeFrame,updateOrdinal,entityIndex,entityGeneration,componentLifetime,previousHandleId,previousHandleGeneration,ctxDt,timeDelta,unscaledDelta,effectiveScale,timeScale,vfxScale,localScale,clampedLocalScale,actorDt,snapshotObserved,snapshotGuardPassed,previousValidBeforeSnapshot,currentCountBeforeSnapshot,previousCountBeforeSnapshot,currentClampedCount,previousClampedCount,desiredEqualityAvailable,desiredEqual,compareArgumentBytes,lodDecisionAvailable,safeLod,effectiveInterval,elapsedBeforeAdd,elapsedAtDecision,dueArgument,dueReasons,actualDecisionAvailable,actualRefresh,forceReasonsAvailable,forceReasons,afterRunObserved,afterRunIdentityValid,elapsedAfterRun,frameEndIdentityValid,sourceComplete,duplicateActor,actorComplete,previousObservationContinuous,previousHeldAvailable,previousHeld,heldSuffixLowerBound,heldStreakExactAvailable,consecutiveHeldAtLeast2Available,consecutiveHeldAtLeast2,cpuSameDesiredPotentialAvailable,cpuSameDesiredPotential,previousHistoryInvalidatedAfterSnapshot,lodBandAvailable,selectedLodBand,nearestCameraDistanceSquared,posePathStatus,actualNativeSkipAvailable,actualNativeSkip,nativePublicationProofAvailable\n";
    for(uint32_t index=0;index<c.actorCount;++index) {
        const auto& r = c.actors[index];
        const auto& k = r.key;
        actors<<1<<','<<r.resourceFrame<<','<<k.sceneGeneration<<','<<k.resourceEpoch<<','<<k.resourceInstance<<','<<r.timeFrame<<','<<r.updateOrdinal
            <<','<<k.entityIndex<<','<<k.entityGeneration<<','<<k.componentLifetime<<','<<k.previousHandleId<<','<<k.previousHandleGeneration
            <<','<<r.ctxDt<<','<<r.timeDelta<<','<<r.unscaledDelta<<','<<r.effectiveScale<<','<<r.timeScale<<','<<r.vfxScale
            <<','<<r.localScale<<','<<r.clampedLocalScale<<','<<r.actorDt<<','<<r.snapshotObserved<<','<<r.snapshotGuardPassed<<','<<r.previousValidBeforeSnapshot
            <<','<<r.currentCountBeforeSnapshot<<','<<r.previousCountBeforeSnapshot<<','<<r.currentClampedCount<<','<<r.previousClampedCount
            <<','<<r.desiredEqualityAvailable<<','<<r.desiredEqual<<','<<r.compareArgumentBytes<<','<<r.lodDecisionAvailable<<','<<r.safeLod
            <<','<<r.effectiveInterval<<','<<r.elapsedBeforeAdd<<','<<r.elapsedAtDecision<<','<<r.dueArgument<<','<<r.dueReasons
            <<','<<r.actualDecisionAvailable<<','<<r.actualRefresh<<','<<r.forceReasonsAvailable<<','<<r.forceReasons
            <<','<<r.afterRunObserved<<','<<r.afterRunIdentityValid<<','<<r.elapsedAfterRun<<','<<r.frameEndIdentityValid<<','<<r.sourceComplete
            <<','<<r.duplicateActor<<','<<r.Complete()<<','<<r.previousObservationContinuous<<','<<r.previousHeldAvailable<<','<<r.previousHeld
            <<','<<r.heldSuffixLowerBound<<','<<r.heldStreakExactAvailable<<','<<r.consecutiveHeldAtLeast2Available<<','<<r.consecutiveHeldAtLeast2
            <<','<<r.cpuSameDesiredPotentialAvailable<<','<<r.cpuSameDesiredPotential
            <<','<<r.previousHistoryInvalidatedAfterSnapshot<<','<<r.lodBandAvailable<<','<<r.selectedLodBand<<','<<r.nearestCameraDistanceSquared<<','<<r.posePathStatus<<",0,,0\n";
    }
    std::ostringstream frames;
    frames << "schema,resourceFrame,sceneGeneration,resourceEpoch,resourceInstance,timeFrame,updateOrdinal,endResourceFrame,endSceneGeneration,endResourceEpoch,endResourceInstance,sourceFinalized,sourceComplete,animatorEntityPopulation,excludedMissingObject,excludedInactiveObject,excludedMissingAnimator,excludedDisabledAnimator,observedActors,pendingActors,storedActors,actorRowsDropped,completeActors,missingAfterRun,missingAtFrameEnd,duplicateActors,refreshActors,heldActors,dueActors,forcedRefreshActors,sameDesiredAvailable,sameDesiredActors,consecutiveHeldAvailable,consecutiveHeldActors,heldSameDesiredActors,compareArgumentBytes,actualNativeSkipAvailable,actualNativeSkip,nativePublicationProofAvailable\n";
    for(uint32_t index=0;index<c.sampleCount;++index) {
        const auto& f=c.frames[index];
        frames<<1<<','<<f.resourceFrame<<','<<f.sceneGeneration<<','<<f.resourceEpoch<<','<<f.resourceInstance<<','<<f.timeFrame<<','<<f.updateOrdinal
            <<','<<f.endResourceFrame<<','<<f.endSceneGeneration<<','<<f.endResourceEpoch<<','<<f.endResourceInstance<<','<<f.sourceFinalized<<','<<f.sourceComplete
            <<','<<f.animatorEntityPopulation<<','<<f.excludedActors[0]<<','<<f.excludedActors[1]<<','<<f.excludedActors[2]<<','<<f.excludedActors[3]
            <<','<<f.observedActors<<','<<f.pendingActors<<','<<f.storedActors<<','<<f.actorRowsDropped<<','<<f.completeActors<<','<<f.missingAfterRun<<','<<f.missingAtFrameEnd<<','<<f.duplicateActors
            <<','<<f.refreshActors<<','<<f.heldActors<<','<<f.dueActors<<','<<f.forcedRefreshActors<<','<<f.sameDesiredAvailable<<','<<f.sameDesiredActors
            <<','<<f.consecutiveHeldAvailable<<','<<f.consecutiveHeldActors<<','<<f.heldSameDesiredActors<<','<<f.compareArgumentBytes<<",0,,0\n";
    }
    const bool actorsSaved=util::file_io::WriteTextAtomic(c.path+".actor.csv",actors.str());
    const bool framesSaved=util::file_io::WriteTextAtomic(c.path+".frame.csv",frames.str());
    const bool complete=c.sampleCount==c.samples && !c.pendingOverflow && !c.actorOverflow && !c.historyOverflow
        && !c.duplicateFrames && !c.rejectedOverlapFrames.load() && !c.incompleteActors && !c.incompleteFrames && actorsSaved && framesSaved;
    std::ostringstream summary;
    summary<<"{\n\"schema\":1,\"complete\":"<<(complete?"true":"false")
        <<",\"requestedWarmup\":"<<c.warmup<<",\"completedWarmup\":"<<c.warmed<<",\"requestedSamples\":"<<c.samples<<",\"completedSamples\":"<<c.sampleCount
        <<",\"sampledObservedActors\":"<<c.sampledObservedActors<<",\"warmObservedActors\":"<<c.warmObservedActors<<",\"storedActorRows\":"<<c.actorCount
        <<",\"incompleteActorRows\":"<<c.incompleteActors<<",\"incompleteFrames\":"<<c.incompleteFrames<<",\"duplicateFrames\":"<<c.duplicateFrames
        <<",\"sourceDiscontinuities\":"<<c.sourceDiscontinuities<<",\"frameGaps\":"<<c.frameGaps
        <<",\"rejectedOverlapFrames\":"<<c.rejectedOverlapFrames.load()
        <<",\"pendingOverflow\":"<<c.pendingOverflow<<",\"actorOverflow\":"<<c.actorOverflow<<",\"historyOverflow\":"<<c.historyOverflow
        <<",\"pendingCapacity\":"<<HISTORY_CAPACITY<<",\"historyCapacity\":"<<HISTORY_CAPACITY<<",\"actorCapacity\":"<<ACTOR_CAPACITY<<",\"frameCapacity\":"<<FRAME_CAPACITY
        <<",\"pendingHighWater\":"<<c.pendingHighWater<<",\"historyHighWater\":"<<c.historyHighWater<<",\"actorHighWater\":"<<c.actorHighWater
        <<",\"actorRowBytes\":"<<sizeof(ActorRow)<<",\"captureStorageBytes\":"<<(sizeof(ActorCapture)+uint64_t{ACTOR_CAPACITY}*sizeof(ActorRow))
        <<",\"actorCsvSaved\":"<<(actorsSaved?"true":"false")<<",\"frameCsvSaved\":"<<(framesSaved?"true":"false")
        <<",\"actualNativeSkipAvailable\":false,\"actualNativeSkip\":null,\"nativePublicationProofAvailable\":false"
           ",\"actualGpuBytesAvailable\":false,\"actualGpuBytes\":null,\"comparisonTimingAvailable\":false,\"actorRowCoverage\":\"active enabled animators; other loop entries have frame exclusion counts\",\"heldSuffixUnit\":\"unique contiguous animation updates\"\n}\n";
    if(!util::file_io::WriteTextAtomic(c.path+".summary.json",summary.str()) || !actorsSaved || !framesSaved)
        FBZZ_LOG_WARN("AnimationActorTrace: unable to save complete actor diagnostic capture");
    c.written=true;
}
}
bool AnimationActorTraceRequested()
{
    const auto& c = ActorConfig();
    return !c.path.empty() && c.samples != 0;
}
animation_actor_detail::ActorRow* CurrentAnimationActorRow()
{
    return s_animationActorRow;
}
AnimationActorScope::AnimationActorScope(animation_actor_detail::ActorRow* row)
{
    if(!row && !s_animationActorRow) {
        return;
    }
    m_previous = s_animationActorRow;
    s_animationActorRow = row;
    m_active = true;
}
AnimationActorScope::~AnimationActorScope()
{
    if (m_active) {
        s_animationActorRow = m_previous;
    }
}
namespace {
using animation_actor_detail::ActorCapture;
using animation_actor_detail::ActorFrameRow;
using animation_actor_detail::ActorRow;
using animation_actor_detail::ACTOR_CAPACITY;
using animation_actor_detail::NO_HISTORY;
using animation_actor_detail::ClaimBoundedSlot;

/// @note 前のフレームから元やフレーム番号が飛んでいれば履歴を切り、最後に見たフレームの情報を更新して通し番号を進める。
void TrackFrameContinuity(ActorCapture& c, const AnimationResourceStamp& stamp, uint64_t timeFrame)
{
    if (c.ordinal && (c.lastScene != stamp.generation || c.lastEpoch != stamp.epoch || c.lastInstance != stamp.instance)) {
        ++c.sourceDiscontinuities;
        c.CutHistory();
    } else if (c.ordinal && (c.lastFrame == UINT64_MAX || c.lastTimeFrame == UINT64_MAX || stamp.frame != c.lastFrame + 1 || timeFrame != c.lastTimeFrame + 1)) {
        ++c.frameGaps;
        c.CutHistory();
    }
    c.lastFrame = stamp.frame;
    c.lastScene = stamp.generation;
    c.lastEpoch = stamp.epoch;
    c.lastInstance = stamp.instance;
    c.lastTimeFrame = timeFrame;
    ++c.ordinal;
}

/// @note 新しいフレームの記録を開く。現在のフレーム行を初期化し、標本フレームかどうかを決める。
void OpenActorFrame(ActorCapture& c, const AnimationResourceStamp& stamp, uint64_t timeFrame)
{
    c.overlapAtBegin = c.rejectedOverlapFrames.load();
    c.pendingCount = 0;
    c.current = {};
    c.current.resourceFrame = stamp.frame;
    c.current.sceneGeneration = stamp.generation;
    c.current.resourceEpoch = stamp.epoch;
    c.current.resourceInstance = stamp.instance;
    c.current.timeFrame = timeFrame;
    c.current.updateOrdinal = c.ordinal;
    c.sampled = c.warmed >= c.warmup;
    c.frameOpen = true;
}

/// @note フレームの重なりが拒否されていれば、このフレームの記録は不完全として扱う。
void MarkOverlappedFrameIncomplete(ActorCapture& c)
{
    if(c.rejectedOverlapFrames.load()==c.overlapAtBegin) {
        return;
    }
    c.current.sourceComplete=false;
    for(uint32_t index=0;index<c.pendingCount;++index) {
        c.pending[index].sourceComplete=false;
    }
}

/// @note 保留中のアクター行を履歴と突き合わせ、同じフレーム内で重複したものは履歴を無効にする。
void MatchPendingHistories(ActorCapture& c)
{
    c.current.pendingActors=c.pendingCount;
    for(uint32_t index=0;index<c.pendingCount;++index) {
        auto& r=c.pending[index];
        r.historyIndex=c.FindHistory(r);
        if(r.historyIndex==NO_HISTORY) {
            continue;
        }
        auto& h=c.histories[r.historyIndex];
        if(h.pendingOrdinal==c.ordinal) {
            r.duplicateActor = true;
            c.pending[h.pendingIndex].duplicateActor = true;
            h.history.valid = false;
        } else {
            h.pendingOrdinal = c.ordinal;
            h.pendingIndex = index;
        }
    }
}

/// @note 観測が揃った行と、揃わなかった行 (欠けた段階別) を数え、重複したアクターを数える。
void CountRowCompleteness(ActorCapture& c, const ActorRow& r)
{
    auto& f = c.current;
    if(r.Complete()) {
        ++f.completeActors;
    } else {
        ++c.incompleteActors;
        if (!r.afterRunObserved || !r.afterRunIdentityValid) {
            ++f.missingAfterRun;
        }
        if (!r.frameEndIdentityValid) {
            ++f.missingAtFrameEnd;
        }
    }
    if(r.duplicateActor) {
        ++f.duplicateActors;
    }
}

/// @note 実際に更新した数と保持した数、LOD が更新期限と判定した数、強制更新の数を数える。
void CountRowDecisions(ActorFrameRow& f, const ActorRow& r)
{
    if (r.Complete() && r.actualDecisionAvailable) {
        if (r.actualRefresh) {
            ++f.refreshActors;
        } else {
            ++f.heldActors;
        }
    }
    if(r.Complete() && r.lodDecisionAvailable && r.dueArgument) {
        ++f.dueActors;
    }
    if(r.Complete() && r.actualRefresh && r.forceReasonsAvailable && r.forceReasons) {
        ++f.forcedRefreshActors;
    }
}

/// @note 同じ目標を繰り返す可能性のある数と、連続して保持した数を数える。
void CountRowHolds(ActorFrameRow& f, const ActorRow& r)
{
    if (r.cpuSameDesiredPotentialAvailable) {
        ++f.sameDesiredAvailable;
        if (r.cpuSameDesiredPotential) {
            ++f.sameDesiredActors;
        }
    }
    if (r.consecutiveHeldAtLeast2Available) {
        ++f.consecutiveHeldAvailable;
        if (r.consecutiveHeldAtLeast2) {
            ++f.consecutiveHeldActors;
        }
    }
    if(r.consecutiveHeldAtLeast2 && r.cpuSameDesiredPotential) {
        ++f.heldSameDesiredActors;
    }
}

/// @note 標本フレームならアクター行を保存する。容量を超えた行は捨てて数える。
void StoreSampledRow(ActorCapture& c, const ActorRow& r)
{
    if(!c.sampled) {
        return;
    }
    uint32_t slot=0;
    if (ClaimBoundedSlot(c.actorCount, ACTOR_CAPACITY, slot)) {
        c.actors[slot] = r;
        ++c.current.storedActors;
    } else {
        ++c.actorOverflow;
        ++c.current.actorRowsDropped;
    }
}

/// @note 観測の漏れが無いかを検査し、標本フレームなら記録を残す。必要な数がそろったら書き出す。
void FinishActorFrame(ActorCapture& c)
{
    auto& f = c.current;
    c.actorHighWater=(std::max)(c.actorHighWater,c.actorCount);
    uint64_t accounted=f.observedActors; for(uint64_t excluded:f.excludedActors)accounted+=excluded;
    if(!f.sourceComplete || f.completeActors!=f.observedActors || accounted!=f.animatorEntityPopulation) {
        ++c.incompleteFrames;
    }
    if(c.sampled) {
        c.frames[c.sampleCount++]=f;
    } else ++c.warmed;
    c.frameOpen=false;
    if(c.sampleCount==c.samples && !c.written) {
        WriteActorCapture(c);
    }
}
}

AnimationActorFrame::AnimationActorFrame(bool simulating,const AnimationResourceStamp& stamp,
                                          uint64_t timeFrame,float timeDelta,float unscaledDelta)
    : m_timeDelta(timeDelta), m_unscaledDelta(unscaledDelta)
{
    if(!simulating || !AnimationActorTraceRequested()) {
        return;
    }
    auto& c = ActorCaptureStorage();
    // 呼ばれるスレッド: アニメーションシステムの Update を実行するスレッド (フレームの先頭で 1 回)。
    // ここから c (ActorCapture) の非 atomic のメンバーを触るので、まず owned を try-lock する。取れなければ別のフレームがまだ握っているので、重なりとして数えて諦める (待たない)。
    // 取れた場合、フレームが終わるまで握り続ける。この間 c を触ってよいのは、このフレームを握るスレッドだけ。
    // 前提 (1 スレッド前提): AnimationActorFrame の BeginActor / FinishActor / FinalizeSource / SetPopulation / CountExcluded は、同期なしで c の配列とカウンターを書く。
    // try-lock が守るのは「別のフレーム同士の重なり」だけで、同じフレームの中でアニメーターを複数のワーカーが並列に更新して、これらを同時に呼ぶことは守らない。
    // 現状の AnimatorSystem は 1 つのスレッドがアクターを順に更新するので成り立つ。アクター更新を並列化するときは、診断の収集を無効にするか、ワーカーごとの行へ分けて最後に併合する設計へ変える必要がある。
    ActorCaptureLease lease(c);
    if (!lease.acquired) {
        // 取れなかったスレッドは c の中身を一切触らず、数だけ atomic に足す。握っているスレッドが後で値の変化を見て「このフレームは重なりで不完全」と判定する (MarkOverlappedFrameIncomplete)。
        c.rejectedOverlapFrames.fetch_add(1);
        return;
    }
    const auto& config=ActorConfig();
    if(c.written || c.sampleCount>=config.samples) {
        return;
    }
    if (c.frameOpen) {
        ++c.duplicateFrames;
        c.CutHistory();
        return;
    }
    c.path = config.path;
    c.warmup = config.warmup;
    c.samples = config.samples;
    if(c.lastFrame==stamp.frame && c.lastScene==stamp.generation && c.lastEpoch==stamp.epoch && c.lastInstance==stamp.instance) {
        ++c.duplicateFrames;
        c.CutHistory();
        return;
    }
    TrackFrameContinuity(c, stamp, timeFrame);
    OpenActorFrame(c, stamp, timeFrame);
    m_capture = &c;
    // 所有権の引き渡し。ここで Lease の自動解放を取り消し、握る役目を AnimationActorFrame (m_capture) へ移す。
    // 以降、c を触ってよいのは、この AnimationActorFrame を持つスレッドだけ。解放はデストラクターが ReleaseCapture で行う。
    // 早期リターンした経路 (上の return) では lease が自動で解放される。引き渡した経路だけがデストラクターまで握り続ける。
    lease.acquired = false;
}
void AnimationActorFrame::SetPopulation(uint64_t population)
{
    if (m_capture) {
        m_capture->current.animatorEntityPopulation = population;
    }
}
void AnimationActorFrame::CountExcluded(uint32_t reason)
{
    if (m_capture && reason < 4) {
        ++m_capture->current.excludedActors[reason];
    }
}
animation_actor_detail::ActorRow* AnimationActorFrame::BeginActor(uint32_t entityIndex,uint32_t entityGeneration,uint64_t lifetime,float ctxDt,float localScale)
{
    using namespace animation_actor_detail;
    if(!m_capture) {
        return nullptr;
    }
    auto& c = *m_capture;
    // 呼ばれるスレッド: このフレームの AnimationActorFrame を作ったスレッド。pending などの配列にロックは無く、フレームを握る 1 スレッドだけが書く前提 (所有権は owned の旗が保証する)。
    // 並列に複数のワーカーがアニメーターを更新する構成でこれを呼ぶと、同じカウンターへ同期なしに書き込み、データ競合になる点に注意。
    ++c.current.observedActors;
    if(c.sampled) {
        ++c.sampledObservedActors;
    } else ++c.warmObservedActors;
    uint32_t slot=0;
    if (!ClaimBoundedSlot(c.pendingCount, HISTORY_CAPACITY, slot)) {
        ++c.pendingOverflow;
        return nullptr;
    }
    c.pendingHighWater=(std::max)(c.pendingHighWater,c.pendingCount);
    auto& r = c.pending[slot];
    r = {};
    r.key = {c.current.sceneGeneration, c.current.resourceEpoch, c.current.resourceInstance, lifetime, entityIndex, entityGeneration, 0, 0};
    r.resourceFrame = c.current.resourceFrame;
    r.timeFrame = c.current.timeFrame;
    r.updateOrdinal = c.ordinal;
    r.ctxDt = ctxDt;
    r.timeDelta = m_timeDelta;
    r.unscaledDelta = m_unscaledDelta;
    r.effectiveScale = Time::GetEffectiveTimeScale();
    r.timeScale = Time::timeScale;
    r.vfxScale = Time::vfxTimeScale;
    r.localScale = localScale;
    r.clampedLocalScale = std::clamp(localScale, 0.0f, 8.0f);
    r.actorDt = ctxDt * r.clampedLocalScale;
    return &r;
}
void AnimationActorFrame::FinishActor(animation_actor_detail::ActorRow* row,Scene& scene,uint64_t frame,uint64_t generation,uint64_t epoch,uint64_t instance)
{
    if(!m_capture || !row) {
        return;
    }
    auto& r = *row;
    r.afterRunObserved = true;
    if(frame!=r.resourceFrame || generation!=r.key.sceneGeneration || epoch!=r.key.resourceEpoch || instance!=r.key.resourceInstance) {
        return;
    }
    const EntityID entity{r.key.entityIndex,r.key.entityGeneration};
    if(!r.key.componentLifetime || scene.GetComponentLifetime<AnimatorComponent>(entity)!=r.key.componentLifetime) {
        return;
    }
    const auto* current=scene.GetComponent<AnimatorComponent>(entity);
    if(!current) {
        return;
    }
    r.afterRunIdentityValid = true;
    r.elapsedAfterRun = current->poseUpdateElapsed;
    if(r.actualDecisionAvailable && r.actualRefresh!=current->poseEvaluatedThisFrame) {
        r.afterRunIdentityValid=false;
    }
}
void AnimationActorFrame::FinalizeSource(Scene& scene,uint64_t frame,uint64_t generation,uint64_t epoch,uint64_t instance)
{
    if(!m_capture) {
        return;
    }
    auto& c = *m_capture;
    auto& f = c.current;
    const bool finalizedBefore=f.sourceFinalized;
    const bool matching=f.resourceFrame==frame && f.sceneGeneration==generation && f.resourceEpoch==epoch && f.resourceInstance==instance
        && c.rejectedOverlapFrames.load()==c.overlapAtBegin;
    f.sourceComplete = matching && (!finalizedBefore || f.sourceComplete);
    f.sourceFinalized = true;
    f.endResourceFrame = frame;
    f.endSceneGeneration = generation;
    f.endResourceEpoch = epoch;
    f.endResourceInstance = instance;
    for(uint32_t index=0;index<c.pendingCount;++index) {
        auto& r = c.pending[index];
        r.sourceComplete = f.sourceComplete;
        const EntityID entity{r.key.entityIndex,r.key.entityGeneration};
        const bool valid=f.sourceComplete && r.key.componentLifetime!=0 && scene.GetComponentLifetime<AnimatorComponent>(entity)==r.key.componentLifetime;
        r.frameEndIdentityValid=valid && (!finalizedBefore || r.frameEndIdentityValid);
    }
}
AnimationActorFrame::~AnimationActorFrame()
{
    if(!m_capture) {
        return;
    }
    auto& c = *m_capture;
    auto& f = c.current;
    // 呼ばれるスレッド: フレームを握っているスレッド。ここまでで行を全部ためたので、集計して書き出し、最後に所有権を手放す。
    // 先に重なりの有無を確認する。握っている間に別のフレームが入ろうとして諦めた (rejectedOverlapFrames が増えた) なら、そのフレームの記録は不完全として扱う。
    MarkOverlappedFrameIncomplete(c);
    MatchPendingHistories(c);
    // アクター行を 1 つずつ履歴へ観測し、フレームの集計へ加算する。
    for(uint32_t index=0;index<c.pendingCount;++index) {
        auto& r=c.pending[index];
        if(r.historyIndex!=NO_HISTORY) {
            c.histories[r.historyIndex].history.Observe(r);
        }
        CountRowCompleteness(c, r);
        CountRowDecisions(f, r);
        CountRowHolds(f, r);
        // 比較引数のバイト数を足し、標本フレームならアクター行を保存する。
        f.compareArgumentBytes+=r.compareArgumentBytes;
        StoreSampledRow(c, r);
    }
    FinishActorFrame(c);
    // 所有権を手放す。release なので、ここまでに書いた記録 (非 atomic のメンバー) が、次に TryClaimCapture (acquire) で握ったスレッドから必ず見える。
    // 握っている間は return で抜ける経路が無い (上は全部ここへ落ちる) ので、手放し忘れは起きない。
    animation_actor_detail::ReleaseCapture(c.owned);
}

void CountAnimationCompatibilityUpdate(uint64_t bytes)
{
    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->cbUpdates;
        row->cbApiBytes += bytes;
    }
}
AnimationWorkFrame::AnimationWorkFrame(bool simulating, uint64_t resourceFrame, uint64_t sceneGeneration, uint64_t resourceEpoch)
{
    // 呼ばれるスレッド: 計測フレームの先頭を実行するスレッド (アニメーション更新を始めるスレッド)。
    // path と samples は構築後に変わらない設定値なので、ロックの前に読んでよい。無効のときは mutex を取らずに戻る。
    auto& capture = Capture();
    if (!simulating || capture.path.empty() || capture.samples == 0) {
        return;
    }
    // ここから cpuCount・lastStartedFrame・lastBegin*・warmed を読み書きする。ほかの計測関数 (GPU・スキニング) と同じ mutex で守る。
    // 3 手 (重複確認 → 時刻の記録 → ウォームアップ消化) を 1 つのロックにまとめるのは、途中で別スレッドが割り込んで同じフレームを二重に数えないため。
    std::lock_guard lock(capture.mutex);
    if (capture.cpuCount >= capture.samples) {
        return;
    }
    if (capture.lastStartedFrame == resourceFrame) {
        ++capture.duplicateCpuFrames;
        return;
    }
    capture.lastStartedFrame = resourceFrame;
    // 連続する別々のアニメーション更新開始間の実時間を測り、スコープの累計や固定ステップ時間は使わない。
    const uint64_t beginNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    const uint64_t intervalNs = capture.lastBeginNs && capture.lastBeginGeneration == sceneGeneration && capture.lastBeginEpoch == resourceEpoch ? beginNs-capture.lastBeginNs : 0;
    capture.lastBeginNs = beginNs;
    capture.lastBeginGeneration = sceneGeneration;
    capture.lastBeginEpoch = resourceEpoch;
    if (capture.warmed < capture.warmup) {
        ++capture.warmed;
        return;
    }
    m_row.BeginSource(resourceFrame, sceneGeneration, resourceEpoch);
    m_row.poseCountersAvailable = true;
    m_row.legacyBoneWritesAvailable = true;
    m_row.paletteApiCountersAvailable = true;
    m_row.wallBeginIntervalNs = intervalNs;
    // ロックの外で thread_local の行を差し替える。s_animationWorkRow は自分のスレッドだけが見る変数なので、ロックは要らない。
    // 前の値を覚えておき、デストラクターで元に戻す (入れ子の計測に対応)。
    m_previous = s_animationWorkRow;
    s_animationWorkRow = &m_row;
    m_active = true;
}
AnimationWorkFrame::~AnimationWorkFrame()
{
    if (!m_active) {
        return;
    }
    // 呼ばれるスレッド: AnimationWorkFrame を作ったのと同じスレッド (スコープを抜けるとき)。thread_local を元に戻すだけなので、ロックの前に行う。
    s_animationWorkRow = m_previous;
    auto& capture = Capture();
    // m_row (このスレッドのローカルなコピー) を共有の配列へ移す。ここから共有データを触るのでロックを取る。
    // 計測中の m_row への加算はロックなしで行われた (自分のスレッドだけが触る) ので、ロックの範囲は配列への 1 回のコピーと書き出しの判定だけに絞れている。
    // 規定数がそろったら、このスレッドがロックを持ったまま CSV を書き出す (診断で 1 回しか起きないので、待たされる側の影響は許容している)。
    std::lock_guard lock(capture.mutex);
    if (capture.cpuCount < capture.samples) {
        capture.cpu[capture.cpuCount++] = m_row;
    }
    if (capture.cpuCount == capture.samples && !capture.cpuWritten) {
        WriteAnimationCpuCapture(capture);
    }
}
void AnimationWorkFrame::FinalizeSource(uint64_t resourceFrame, uint64_t sceneGeneration, uint64_t resourceEpoch)
{
    if (m_active) {
        m_row.FinalizeSource(resourceFrame, sceneGeneration, resourceEpoch);
    }
}
namespace {
/// @note パス名から GPU 行の区分 (1: BakedBoneReplay, 2: VertexSkinningCompute, 0: AnimationSkinningCompute) を決める。対象外のパスは false。
bool ClassifyGpuPass(const std::string& name, uint32_t& part)
{
    part = 0;
    if (name == "BakedBoneReplay") {
        part = 1;
    } else if (name == "VertexSkinningCompute") {
        part = 2;
    } else if (name != "AnimationSkinningCompute") {
        return false;
    }
    return true;
}
}
/// @note PerformanceProfiler とゲームビューの絞り込みを経由せず、レンダラーの完了済みタイムスタンプを読む。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing 完了済みキューのタイムスタンプをそのキューの周波数で換算する。
void CaptureAnimationGpuWork(const renderer::GpuProfilerSnapshot& snapshot)
{
    auto& capture = Capture();
    if (capture.path.empty() || !snapshot.supported || !snapshot.available) {
        return;
    }
    // 呼ばれるスレッド: GPU プロファイラーのスナップショットを受け取るスレッド (主にレンダリング側)。CPU 行は更新スレッドが書くので、突き合わせるために同じ mutex を取る。
    // ロックの範囲は、1 つのスナップショット内の全パスの照合・追記・書き出しの判定まで。途中で cpu / gpu の配列が増えると重複判定 (HasGpuRow) が崩れるため。
    std::lock_guard lock(capture.mutex);
    if (capture.gpuWritten || capture.cpuCount == 0) {
        return;
    }
    for (const auto& pass : snapshot.passes) {
        uint32_t part = 0;
        if (!ClassifyGpuPass(pass.name, part)) {
            continue;
        }
        if (!pass.available || !std::isfinite(pass.gpuMs) || pass.gpuMs < 0.0) {
            continue;
        }
        const auto& source = pass.metadata;
        if (!capture.HasCompleteCpuSource(source.applicationFrameSerial, source.sceneGeneration, source.resourceEpoch)) {
            continue;
        }
        if (capture.HasGpuRow(pass, part) || capture.gpuCount >= capture.samples * 3) {
            continue;
        }
        capture.gpu[capture.gpuCount++] = {source.applicationFrameSerial, pass.physicalFrameSerial, pass.deviceEpoch,
            source.sceneGeneration, source.resourceEpoch, source.viewId, pass.gpuMs, snapshot.complete, snapshot.droppedPassCount, part};
        if (part == 2) {
            ++capture.vertexGpuFrames;
        }
    }
    if (capture.vertexGpuFrames == capture.samples) {
        WriteAnimationGpuCapture(capture);
    }
}
}
