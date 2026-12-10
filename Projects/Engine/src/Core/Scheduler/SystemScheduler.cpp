/// @file    SystemScheduler.cpp
/// @brief   Phase × DAG によるシステム実行管理。
/// @author  Hasegawa Jin
/// @date    2026-06-18

/// @note Build() でトポロジカルソートし、競合しない System ペアを同バッチに配置する。
/// @note 同バッチの System は TaskSystem 経由で並列実行される。
#include "Engine/Core/Scheduler/SystemScheduler.hpp"
#include "Engine/Core/Concurrency/TaskSystem.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <exception>
#include <future>
#include <queue>
#include <typeindex>

namespace fbzz {
namespace {

using SystemBatch = std::vector<ISystem*>;
using SystemBatches = std::vector<SystemBatch>;

bool HasConflict(const ComponentAccess& a, const ComponentAccess& b)
{
    // 2 つのシステムが同じバッチで並列に動いてよいかを判定する (true なら並列にできない競合あり)。
    // メインスレッドが Build() の中で呼ぶだけで、スレッドは関係しない。
    // 並列実行すると別々のワーカーが同じコンポーネントを同時に触るので、片方でも書くなら競合する (データ競合: 同期なしに同じメモリを複数スレッドが触り、1 つ以上が書くこと)。読み同士は安全。
    // アクセス先を宣言していないシステムは何を触るか分からないので、すべてと競合するとみなして単独で動かす。
    if (a.unrestricted || b.unrestricted) {
        return true;
    }

    // 2 つの型リストに共通の型があるかを調べる小さな関数。リストは短いので線形探索で足りる。
    const auto intersects = [](const std::vector<std::type_index>& left,
                               const std::vector<std::type_index>& right) {
        return std::any_of(left.begin(), left.end(), [&](const auto& type) {
            return std::find(right.begin(), right.end(), type) != right.end();
        });
    };

    // 競合は「書き×書き」「書き×読み」「読み×書き」の 3 通り。読み×読みは並列でも安全なので含めない。
    return intersects(a.writes, b.writes) || intersects(a.writes, b.reads) || intersects(b.writes, a.reads);
}

bool HasPath(const std::vector<std::vector<size_t>>& successors, size_t from, size_t to)
{
    // 依存グラフ (successors[x] = x の直後に動くべきシステム) の上で from から to へ辿れるかを深さ優先で調べる。
    // 競合の直列化で逆向きの辺を足して循環を作らないために使う。メインスレッドが Build() の中で呼ぶ。
    // 訪問済みの印。同じ頂点を何度も展開しないので、合流のあるグラフでも計算が爆発せず、循環があっても止まる。
    std::vector<bool> visited(successors.size(), false);
    std::vector<size_t> pending{from};
    while (!pending.empty()) {
        const size_t current = pending.back();
        pending.pop_back();
        if (current == to) {
            return true;
        }
        if (visited[current]) {
            continue;
        }
        visited[current] = true;
        for (size_t next : successors[current]) {
            pending.push_back(next);
        }
    }
    return false;
}

size_t BuildPhaseBatches(const SystemBatch& systems, SystemBatches& batches)
{
    // 1 つの Phase のシステムを「バッチ」に分ける。同じバッチ内は並列に動かしてよく、バッチ同士は前から順に実行する。
    // 手順: (1) 明示の順序ヒントを辺にする、(2) 競合するペアを登録順で直列化する辺を足す、(3) Kahn 法 (入ってくる辺が 0 の頂点から取り除いていく) で層に分ける。
    // メインスレッドが Build() の中で 1 回だけ呼ぶ。戻り値は配置できたシステム数で、全数に満たなければ循環がある。
    const size_t systemCount = systems.size();
    // successors[x] は「x が終わってから動くシステム」の一覧。
    std::vector<std::vector<size_t>> successors(systemCount);
    // dependenciesRemaining[x] は x がまだ待っている先行システムの数。0 になれば実行できる。
    std::vector<int> dependenciesRemaining(systemCount, 0);
    const auto addDependency = [&](size_t first, size_t next) {
        successors[first].push_back(next);
        ++dependenciesRemaining[next];
    };

    // 明示の順序を先に登録する。同じ Phase 内の同型 System はすべてヒントの対象になる。
    for (size_t index = 0; index < systemCount; ++index) {
        const OrderingHints hints = systems[index]->GetOrder();
        for (const auto& type : hints.after) {
            for (size_t candidate = 0; candidate < systemCount; ++candidate) {
                if (std::type_index(typeid(*systems[candidate])) == type) {
                    addDependency(candidate, index);
                }
            }
        }
        for (const auto& type : hints.before) {
            for (size_t candidate = 0; candidate < systemCount; ++candidate) {
                if (std::type_index(typeid(*systems[candidate])) == type) {
                    addDependency(index, candidate);
                }
            }
        }
    }

    // 両方向に経路がない競合だけを登録順で直列化する。間接的な依存にも従うことで逆向きの辺による循環を防ぐ。
    for (size_t first = 0; first < systemCount; ++first) {
        for (size_t second = first + 1; second < systemCount; ++second) {
            if (!HasConflict(systems[first]->GetAccess(), systems[second]->GetAccess())) {
                continue;
            }
            if (!HasPath(successors, first, second) && !HasPath(successors, second, first)) {
                addDependency(first, second);
            }
        }
    }

    // 先行が無い (実行可能な) システムの待ち行列から層を作り始める。
    std::queue<size_t> ready;
    for (size_t index = 0; index < systemCount; ++index) {
        if (dependenciesRemaining[index] == 0) {
            ready.push(index);
        }
    }

    // 配置できたシステムの数。循環があると辺が残り、一部が最後まで ready に入らず、全数より小さくなる。
    size_t processed = 0;
    while (!ready.empty()) {
        // Kahn 法の各ラウンドの先頭でバッチ幅を確定する。今回の完了で実行可能になる後続は次のバッチへ回す。
        const size_t batchSize = ready.size();
        SystemBatch batch;
        for (size_t slot = 0; slot < batchSize; ++slot) {
            const size_t index = ready.front();
            ready.pop();
            batch.push_back(systems[index]);
            for (size_t next : successors[index]) {
                if (--dependenciesRemaining[next] == 0) {
                    ready.push(next);
                }
            }
            ++processed;
        }
        batches.push_back(std::move(batch));
    }
    return processed;
}

}

void SystemScheduler::ConfigurePhase(Phase phase, PhaseConfig cfg)
{
    // Phase ごとの実行設定 (固定ステップか、周波数、追いつき上限) を保存する。Build 前後どちらでもメインスレッドから呼べる。
    m_phaseConfigs[static_cast<size_t>(phase)] = cfg;
}

void SystemScheduler::AddSystemPtr(std::unique_ptr<ISystem> sys)
{
    // システムの所有権をスケジューラーへ移して登録する。登録順は競合の直列化の優先順になる。Build 前にメインスレッドから呼ぶ (実行中は並列に走るので追加できない)。
    assert(!m_built && "AddSystem() must be called before Build()");
    m_systems.push_back(std::move(sys));
}

bool SystemScheduler::Build()
{
    // 登録済みシステムを Phase ごとのバッチへ変換し、OnInit を呼ぶ。メインスレッドから Update が始まる前に 1 回だけ呼ぶ。
    // 成功すると以後 m_batches は読み取り専用になり、ワーカーが並列に読んでも安全 (書き換えるのはこの関数だけ)。
    assert(!m_built);
    if (m_built) {
        return false;
    }

    // Phase 間の順序は Update にあり、ここでは各 Phase 内の依存だけを実行バッチに変換する。
    // Phase ごとに、そこに属するシステムを集めてバッチ化する。
    for (size_t phaseIndex = 0; phaseIndex < static_cast<size_t>(Phase::Count); ++phaseIndex) {
        const Phase phase = static_cast<Phase>(phaseIndex);
        auto& batches = m_batches[phaseIndex];
        batches.clear();

        SystemBatch phaseSystems;
        for (auto& system : m_systems) {
            if (system->GetPhase() == phase) {
                phaseSystems.push_back(system.get());
            }
        }
        if (phaseSystems.empty()) {
            continue;
        }

        // 循環が見つかったら、半端なバッチが実行されないようにすべての Phase のバッチを空にして失敗を返す。
        const size_t processed = BuildPhaseBatches(phaseSystems, batches);
        if (processed != phaseSystems.size()) {
            FBZZ_LOG_ERROR("SystemScheduler: cyclic ordering in phase %zu (%zu/%zu systems).",
                           phaseIndex, processed, phaseSystems.size());
            for (auto& phaseBatches : m_batches) {
                phaseBatches.clear();
            }
            return false;
        }
    }

    // 全 Phase を検証してから初期化する。循環のあるスケジュールで OnInit の副作用を一部だけ起こさない。
    // OnInit はメインスレッドで 1 つずつ呼ぶ。ワーカーはまだ何も実行していないので、初期化中に他のスレッドと競合しない。
    for (auto& system : m_systems) {
        system->OnInit();
    }

    m_built = true;
    return true;
}

void SystemScheduler::SetSingleStep(bool enabled)
{
    // 固定ステップの Phase を 1 回だけ進めるデバッグ機能 (一時停止中のコマ送り) のフラグ。メインスレッド専用。
    m_singleStep = enabled;
}

void SystemScheduler::ResetAccumulator()
{
    // 固定ステップの溜まり時間を 0 に戻す。シーン切り替え直後などに、溜まった分を一気に消化するのを防ぐ。メインスレッド専用。
    m_accumulator = 0.0f;
}

namespace {

void RunParallelBatch(const SystemBatch& systems, SystemContext& context)
{
    // 1 つのバッチの全システムを TaskSystem のワーカーへ投入し、全部の完了を待つ。メインスレッドが呼ぶ。
    // ワーカーと共有するのは SystemContext (全システムが同じ参照を読む) と、システムごとに分けた計測用の配列 (各ワーカーは自分の要素だけを書く)。
    // 同じ context を複数のワーカーが同時に使うので、Update は context を書き換えてはならない。コンポーネントの競合は HasConflict で同じバッチに入らないようにしてある。
    std::vector<std::future<void>> tasks;
    // 計測結果の置き場。ワーカーは自分の添字の要素だけを書くので、要素ごとの書き込みは重ならず、ロックは要らない。(読むのは全タスクの完了後だけ。)
    std::vector<double> elapsedMs(systems.size(), 0.0);
    std::vector<double> queueWaitMs(systems.size(), 0.0);
    tasks.reserve(systems.size());
    // 最初に起きた例外。システムの Update が投げた例外と、投入そのものの失敗 (メモリ不足など) をここへ預け、全タスクの完了を待ってから投げ直す。
    // 待たずに例外で関数を抜けると、まだ動いているワーカーが、破棄されたこの関数のスタック上の elapsedMs / queueWaitMs (と呼び出し元の context) を書き・読んでしまう (解放後使用 = 未定義動作)。
    std::exception_ptr firstError;
    try {
        for (size_t index = 0; index < systems.size(); ++index) {
            ISystem* system = systems[index];
            // このタスク専用の書き込み先。reserve / 初期化済みでベクターは大きさが変わらないため、ポインターは無効にならない。
            double* elapsed = &elapsedMs[index];
            double* queueWait = &queueWaitMs[index];
            const auto submittedAt = std::chrono::steady_clock::now();
            tasks.push_back(TaskSystem::Submit([system, &context, elapsed, queueWait, submittedAt] {
                // ワーカーへ投入する。ラムダはメインスレッドのスタック上の context と配列を参照するので、下の task.get() ですべての完了を待つまで、この関数を抜けてはならない。
                // ここからワーカー上。投入から実行開始までの待ち時間 (ワーカーの空きを待った時間) を測る。
                const auto startedAt = std::chrono::steady_clock::now();
                *queueWait = std::chrono::duration<double, std::milli>(startedAt - submittedAt).count();
                // システム本体。ほかのワーカーが同じバッチの別システムを同時に実行しているが、コンポーネントの競合がない組み合わせだけが同じバッチになっている。
                system->Update(context);
                *elapsed = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - startedAt).count();
            }));
        }
    } catch (...) {
        // 投入の途中で失敗した。ここまでに投入したタスクはもう走っているので、抜ける前に下の待ちで必ず終わらせる。
        firstError = std::current_exception();
    }

    // 後続バッチはこのバッチの書き込みを読む。全タスクの完了と書き込みの可視化をここで待つ。
    const auto waitBegin = std::chrono::steady_clock::now();
    // 誰が待つか: メインスレッドが各 future の get() で待つ。誰が起こすか: ワーカーが packaged_task を終えて future を ready にする。
    // get() は結果の書き込みより後に返るので (future の完了と get() が同期する)、elapsedMs などのワーカーの書き込みと、システムが書いたコンポーネントの更新は、この後メインスレッドから見える。
    // 待つ間、メインスレッドは遊んでいる (ここがバッチの同期点)。
    // Update が例外を投げると、その例外は future に預けられ、get() がここで再送出する。
    // そこで get() を try で囲み、例外が出ても残りの future を最後まで待つ。最初の 1 件だけを覚えておき、全員の完了後に投げ直す (2 件目以降は捨てる)。
    // @see https://en.cppreference.com/w/cpp/thread/future/get std::future::get
    for (auto& task : tasks) {
        try {
            task.get();
        } catch (...) {
            if (!firstError) {
                firstError = std::current_exception();
            }
        }
    }
    // ここに来た時点で全ワーカーはラムダを抜けており、スタック上の変数を触るものはもう無い。投げ直してよい。
    // 例外のときは下の計測の記録を行わない (途中で止まったバッチの時間は意味を持たないため)。
    if (firstError) {
        std::rethrow_exception(firstError);
    }
    const double mainWaitMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - waitBegin).count();

    // ワーカーで測った値は呼び出し側でまとめ、タスクの完了順に左右されないバッチ順で記録する。
    // 全タスク完了後なので、ワーカーはもう書かない。メインスレッドだけが読み、プロファイラーへ記録する。プロファイラーの記録器はスレッドごと (thread_local) なので、ワーカー上で記録せず値を持ち帰ってメインスレッドの記録器へ入れる。
    double totalQueueWaitMs = 0.0;
    for (size_t index = 0; index < systems.size(); ++index) {
        totalQueueWaitMs += queueWaitMs[index];
        profiler::Profiler::PushSample(
            profiler::ProfilerMarker(systems[index]->Name().data()), elapsedMs[index]);
    }
    profiler::Profiler::PushSample(profiler::ProfilerMarker("Scheduler queue wait"), totalQueueWaitMs);
    profiler::Profiler::PushSample(profiler::ProfilerMarker("Scheduler main wait"), mainWaitMs);
}

}

void SystemScheduler::RunPhase(Phase phase, SystemContext& ctx)
{
    // 1 つの Phase (処理の段階) のシステムを、固定ステップの回数分、バッチ順に実行する。メインスレッドが Update / LateUpdate から呼ぶ。
    // バッチの中が複数システムなら TaskSystem のワーカーで並列に、1 つだけなら (または ワーカーが 1 本以下なら) メインスレッド上でそのまま実行する。
    // バッチ間は必ず直列で、前のバッチの書き込みが済んでから次が読む。
    assert(m_built);
    const size_t phaseIndex = static_cast<size_t>(phase);
    const PhaseConfig& configuration = m_phaseConfigs[phaseIndex];

    // バッチを前から順に実行する本体。固定ステップでは同じ内容を複数回呼ぶ。
    const auto runBatches = [&](SystemContext& context) {
        for (const auto& batch : m_batches[phaseIndex]) {
            // 前のバッチが状態を書き換え得るので、ShouldRun は各バッチの直前に評価する。
            SystemBatch runnable;
            for (ISystem* system : batch) {
                const RunMode mode = system->GetRunMode();
                if (mode == RunMode::SimOnly && !context.simulating) {
                    continue;
                }
                if (mode == RunMode::EditorOnly && context.simulating) {
                    continue;
                }
                // 実行間隔は外側のフレーム基準。1 フレーム内で追いつく固定ステップも同じ番号を使う。
                if (m_frameCounter % system->RunInterval() != 0) {
                    continue;
                }
                if (!system->ShouldRun(context)) {
                    continue;
                }
                runnable.push_back(system);
            }
            if (runnable.empty()) {
                continue;
            }

            // 実行対象が複数あり、ワーカーに並行実行を割り当てられるときだけ仕事を分ける。
            // ワーカーが 1 本だけなら並列にならず、投入と待ちの手間だけが増えるので、メインスレッドで直接実行する。
            const bool dispatchInParallel = runnable.size() > 1 && TaskSystem::WorkerCount() > 1;
            if (dispatchInParallel) {
                RunParallelBatch(runnable, context);
                continue;
            }
            for (ISystem* system : runnable) {
                FBZZ_PROFILE_SCOPE(system->Name().data());
                system->Update(context);
            }
        }
    };

    // 可変ステップの Phase は、フレームごとに 1 回だけ実行する。
    if (!configuration.fixedStep) {
        runBatches(ctx);
        return;
    }

    // 固定ステップ: 一定の dt (1/hz 秒) で何回か実行して、物理などの結果がフレームレートに依存しないようにする。
    const float fixedDt = 1.0f / static_cast<float>(configuration.hz);
    const float maxAccumulatedTime = fixedDt * configuration.maxCatchUp;
    SystemContext fixedCtx = ctx;
    fixedCtx.fixedDt = fixedDt;

    if (m_singleStep) {
        // 単発ステップでは固定刻みを一度だけ実行し、通常の蓄積時間を消費しない。
        runBatches(fixedCtx);
        m_singleStep = false;
        return;
    }

    // 長いフレームの後に固定ステップだけで次のフレームを占有しないよう、追いつく時間を制限する。
    // フレームの経過時間を溜め、fixedDt 以上たまった分だけステップを進める。上限 (maxCatchUp 回分) があるので、処理落ちから戻る時にステップを大量に回して、さらに遅くなる悪循環を避ける。
    m_accumulator = std::min(m_accumulator + ctx.dt, maxAccumulatedTime);
    while (m_accumulator >= fixedDt) {
        runBatches(fixedCtx);
        m_accumulator -= fixedDt;
    }
}

void SystemScheduler::Update(SystemContext ctx)
{
    // 1 フレーム分の Phase を、依存の順 (スクリプト → 物理 → ナビ → 後処理) に実行する。メインスレッドが毎フレーム 1 回呼ぶ。
    // 各 Phase の中でだけワーカーによる並列実行が起き、Phase 同士は直列なので、Phase 間に同期の仕組みは要らない。
    assert(m_built);
    if (!m_built) {
        return;
    }
    RunPhase(Phase::PreScript,   ctx);
    RunPhase(Phase::Script,      ctx);

    // Script が書いたローカル姿勢と流れを物理の前に確定し、物理の書き戻しを Navigation が読む。
    RunPhase(Phase::PrePhysics,  ctx);
    RunPhase(Phase::Physics,     ctx);
    RunPhase(Phase::PostPhysics, ctx);
    RunPhase(Phase::Navigation,  ctx);
    RunPhase(Phase::LateScript,  ctx);

    // シミュレーションからの破棄要求を処理してから、別入口の LateUpdate が描画用の姿勢を組む。
    RunPhase(Phase::Cleanup,     ctx);
    ++m_frameCounter;
}

void SystemScheduler::LateUpdate(SystemContext ctx)
{
    // 描画用の姿勢を確定する後半の入口。メインスレッドが Update の後に呼ぶ。
    // 物理の固定ステップの途中経過を補間係数にして、描画だけがなめらかに動くようにする。
    assert(m_built);
    if (!m_built) {
        return;
    }
    const PhaseConfig& physicsConfig = m_phaseConfigs[static_cast<size_t>(Phase::Physics)];
    if (physicsConfig.fixedStep && physicsConfig.hz > 0)
    {
        const float fixedDt = 1.0f / static_cast<float>(physicsConfig.hz);
        // Update() 後に残った accumulator は、現在の確定姿勢から次の fixed step
        // までの経過割合。LateUpdate の描画だけをこの係数で補間する。
        ctx.interpolationAlpha = std::clamp(m_accumulator / fixedDt, 0.0f, 1.0f);
    }
    RunPhase(Phase::LateUpdate, ctx);
}

void SystemScheduler::Shutdown()
{
    // 全システムの終了処理を呼び、所有していたシステムを破棄する。メインスレッドから、Update が走っていない状態で呼ぶ。
    // TaskSystem のタスクは RunParallelBatch が必ず完了を待ってから戻るので、ここで破棄してもワーカーがシステムを触っている最中にはならない。
    if (m_built) {
        for (auto& sys : m_systems) {
            sys->OnShutdown();
        }
    }

    // 非所有参照を持つバッチは破棄済みシステムへ実行を渡さないように空にする。
    m_systems.clear();
    for (auto& b : m_batches) {
        b.clear();
    }
    m_built = false;
}

/// @name デバッグ

ISystem* SystemScheduler::FindSystem(std::string_view name) const
{
    // 名前でシステムを探す (デバッグ・エディター用)。登録後は m_systems が変わらないので読み取りだけ。実行中の並列タスクとは独立にメインスレッドから呼ぶ。
    for (const auto& system : m_systems) {
        if (system->Name() == name) {
            return system.get();
        }
    }
    return nullptr;
}

}
