/// @file    TaskSystem.cpp
/// @brief   ThreadPool の実体。TaskSystem は Init() で生成した ThreadPool への static facade。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#include "Engine/Core/Concurrency/TaskSystem.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cassert>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

namespace fbzz {

namespace {

/// ThreadPool: 固定数のワーカースレッドが 1 本の待ち行列からタスクを取り出して実行する、最も素朴な共有プール。
/// 待ち行列 (m_queue) と停止フラグ (m_stop) は、投入する側 (任意のスレッド) と取り出す側 (ワーカー) の両方が触るので m_mutex で守る。
/// 統計用のカウンターは atomic にして、ロックの外から読めるようにしてある。
/// 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、少なくとも 1 つが書き込みであること。C++ では未定義動作になる。
class ThreadPool {
    using Task = std::function<void()>;

    /// 待ち行列に積む 1 件分。実行する処理と、積んだ時刻を一緒に運ぶ。
    struct QueuedTask {
        Task function; ///< 実行する処理。
        std::chrono::steady_clock::time_point enqueuedAt; ///< 待ち行列へ入れた時刻。待ち時間の計測に使う。
    };

    /// m_queue と m_stop は m_mutex を取って触る。統計用の atomic はロック不要 (理由は使う箇所に書いた)。
    std::deque<QueuedTask>   m_queue; ///< 待機中のタスク。m_mutex で守る。
    std::vector<std::thread> m_workers; ///< ワーカースレッド。
    int                      m_aliveWorkers{ 0 }; ///< まだ WorkerLoop から抜けていないワーカーの数。m_mutex で守る。停止後の Submit を受け付けてよいかの判断に使う (Submit 参照)。
    std::mutex               m_mutex; ///< m_queue と m_stop を守るミューテックス。
    std::condition_variable  m_cv; ///< 待機中のワーカーを起こす条件変数。
    std::atomic<bool>        m_stop{ false }; ///< 停止要求。true になったらワーカーは待ち行列を空にしてから終了する。書き込みは m_mutex の中 (~ThreadPool 参照)。
    std::atomic<int>         m_pending{ 0 }; ///< 投入済みで未完了の数 (待機中 + 実行中)。任意のスレッドが統計として読むだけなので relaxed。
    std::atomic<int>         m_queued{ 0 };
    std::atomic<int>         m_active{ 0 };
    std::atomic<uint64_t>    m_completed{ 0 };
    std::atomic<uint64_t>    m_totalQueueWaitNs{ 0 };
    std::atomic<uint64_t>    m_totalExecutionNs{ 0 };
    std::atomic<uint64_t>    m_maxQueueWaitNs{ 0 };
    std::atomic<uint64_t>    m_maxExecutionNs{ 0 };

    static void UpdateMaximum(std::atomic<uint64_t>& maximum, uint64_t value)
    {
        // 最大値を更新する。複数のワーカーが同時に呼ぶので、読んでから書くと他のワーカーの更新を上書きして小さい値に戻してしまう。
        // そこで compare_exchange_weak (現在値が observed のままなら value に置き換え、違えば observed を最新値に直して再試行) のループにする。
        // weak 版は理由なく失敗することがあるが、ループで再試行するので問題ない。最大値は増える一方なので ABA 問題 (値が A→B→A と戻って気付けないこと) も起きない。
        // 値は統計だけに使うので relaxed で足りる。
        // @see https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange std::atomic::compare_exchange_weak
        uint64_t observed = maximum.load(std::memory_order_relaxed);
        while (observed < value
               && !maximum.compare_exchange_weak(observed, value, std::memory_order_relaxed)) {}
    }

    /// タスクを実行し、投げられた例外を捨てる。ワーカー上と、プールが無いときの呼び出し元上の両方で使う。
    /// 例外を運ぶ future を持つのは Submit() 経由のタスクだけで、SubmitRaw 直接のタスクには例外の届け先が無い。
    static void RunTaskGuarded(const Task& task) noexcept
    {
        try {
            task();
        } catch (...) {
            // 届け先が無いので捨てる。捨てずに伝えるとワーカーのスレッドが std::terminate で落ちる。
        }
    }

    void WorkerLoop() {
        // ワーカースレッドの本体。ThreadPool 生成時に起動され、~ThreadPool が join するまで 1 件ずつタスクを取り出して実行し続ける。
        // 呼ばれるスレッド: プールのワーカー (数は Init で決まる)。他のスレッドと共有するのは m_queue と m_stop (m_mutex で守る) と統計 atomic。
        while (true) {
            QueuedTask queued;
            {
                // ここから m_queue を触るのでロックを取る。取らないと投入側の push_back と同時に deque を書き換え、データ競合で壊れる。
                // unique_lock にしているのは、条件変数の wait が待っている間ロックを手放し、起きたら取り直すため (lock_guard ではできない)。
                std::unique_lock lk(m_mutex);
                // 待機: 「停止要求がある」か「待ち行列が空でない」になるまで眠る。Submit / ~ThreadPool が notify して起こす。
                // 述語 (ラムダ) を渡す形にしているので、通知が無いのに起きる偽の起床 (spurious wakeup) や、別のワーカーに先に取られた場合も、条件を再確認して眠り直せる。
                // 述語はロックを取った状態で評価される。
                // m_stop の読み取りは順序指定なし (既定の seq_cst) にしている。書き込みも読み取りも m_mutex の中で行うので、順序の保証はミューテックスが担い、atomic である必要は薄い。性能が問題になる場所ではないので最も単純な指定を選んだ。
                m_cv.wait(lk, [this] { return m_stop.load() || !m_queue.empty(); });
                // 停止要求が出ていて、かつ残りのタスクが無いときだけ終了する。
                // 停止要求が出ても待ち行列が空でない間は取り出し続けるので、投入済みのタスクは捨てられず、future が永遠に完了しない取り残しは起きない。
                if (m_stop.load() && m_queue.empty()) {
                    // 抜けると決めた記録 (生存数の減算) も、この「空かどうかの判定」と同じロックの中で行う。
                    // こうすると Submit が見る「生存数 > 0」は「このワーカーはまだ待ち行列を確認しに戻ってくる」と同じ意味になり、受け付けた後で取り残されるタスクが出ない。
                    --m_aliveWorkers;
                    return;
                }
                // 先頭を取り出す。pop までロックの中で行うので、2 つのワーカーが同じタスクを取ることはない。
                queued = std::move(m_queue.front());
                m_queue.pop_front();
                // 待機中の数を減らし、実行中の数を増やす。2 つの統計値の更新は個別に行われるので、GetStats の読み取り側では一瞬だけ合計が合わないことがある (表示用なので許容している)。
                m_queued.fetch_sub(1, std::memory_order_relaxed);
                m_active.fetch_add(1, std::memory_order_relaxed);
            }
            // ここからロックの外。タスクの実行中に m_mutex を持ち続けると他のワーカーも投入側も止まり、並列に動く意味が無くなるため、取り出した直後に手放している。
            // queued はこのスレッドのローカル変数なので、他のスレッドは触らない (所有権はキューからこのワーカーへ移った)。
            const auto startedAt = std::chrono::steady_clock::now();
            // タスク本体を実行する。Submit() 経由の処理は packaged_task が例外を future に預けるので、ここまで例外は届かない。
            // SubmitRaw へ直接渡された処理が投げた場合は預け先が無い。ワーカースレッドの最上位から例外が抜けると std::terminate でプロセスごと落ちるので、ここで受け止めて捨てる。
            // 捨てても統計 (m_active / m_pending) の減算は下で必ず行われ、ワーカーも次のタスクへ進める。
            RunTaskGuarded(queued.function);
            const auto finishedAt = std::chrono::steady_clock::now();
            const uint64_t queueWaitNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                startedAt - queued.enqueuedAt).count());
            const uint64_t executionNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                finishedAt - startedAt).count());
            // 統計の更新。いずれも合計・最大を取るだけの値で、他のデータの書き込みを先に見せる必要が無いので relaxed (原子性だけ必要) を選ぶ。
            // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
            m_totalQueueWaitNs.fetch_add(queueWaitNs, std::memory_order_relaxed);
            m_totalExecutionNs.fetch_add(executionNs, std::memory_order_relaxed);
            UpdateMaximum(m_maxQueueWaitNs, queueWaitNs);
            UpdateMaximum(m_maxExecutionNs, executionNs);
            m_completed.fetch_add(1, std::memory_order_relaxed);
            // 完了の記録。pending は「投入済みで未完了」なので、タスクの実行が終わってから減らす。
            m_active.fetch_sub(1, std::memory_order_relaxed);
            m_pending.fetch_sub(1, std::memory_order_relaxed);
        }
    }

public:
    explicit ThreadPool(int n) {
        // 呼ばれるスレッド: Init を呼んだスレッド (通常はメインスレッド)。
        // ワーカーを n 本起動する。起動した瞬間から WorkerLoop が m_queue と m_mutex を触るので、これらのメンバーはワーカーより先に宣言されて初期化済みでなければならない (上のメンバー宣言順がその条件を満たす)。
        // emplace_back による再配置で std::thread が動くのを避け、起動中のワーカーとの競合も無くすため、先に容量を確保する。
        m_workers.reserve(static_cast<size_t>(n));
        // 生存数はワーカーを起動する前に決める。起動した瞬間から WorkerLoop が m_mutex の下でこの値を触るので、起動後に書くとデータ競合になる。
        m_aliveWorkers = n;
        for (int i = 0; i < n; ++i) {
            m_workers.emplace_back([this] { WorkerLoop(); });
        }
    }

    ~ThreadPool() {
        // 破棄の前に必ず停止と join を済ませる。StopAndJoin は 2 回目以降は何もしないので、Shutdown が先に呼んでいても安全。
        StopAndJoin();
    }

    /// 停止要求を出し、投入済みのタスクをすべて実行し終えてから全ワーカーを join する。
    /// 呼ばれるスレッド: Shutdown を呼んだスレッド (通常はメインスレッド)。2 つのスレッドから同時に呼んではならない (join を二重に行うため)。TaskSystem 側が s_lifecycleMutex で直列にしている。
    /// 戻るまでプール自体は壊れないので、実行中のタスクが TaskSystem::Submit を呼んでも安全で、その分も実行し終えてから戻る。
    void StopAndJoin() {
        // 停止の手順: (1) 停止フラグを立てる、(2) 全ワーカーを起こす、(3) 全ワーカーを join で待つ。
        // ワーカーは残りのタスクを全部実行してから終了するので、join が戻った時点で投入済みのタスクはすべて完了している。
        {
            // 停止フラグをロックの中で書くのは、ワーカーの「述語を評価 → 眠る」の間に書き込みが割り込むのを防ぐため。
            // ロックの外で書くと、ワーカーが述語を false と判定した直後 (まだ眠っていない) に flag を立てて notify_all しても、通知を受け取る者がおらず、そのワーカーが永遠に眠る (起こし損ね / lost wakeup) 可能性がある。
            std::lock_guard lk(m_mutex);
            m_stop.store(true);
        }
        // 眠っている全ワーカーを起こす。通知はロックを手放してから送る (起きたワーカーがすぐロックを取れるようにするため)。
        m_cv.notify_all();
        for (auto& w : m_workers) {
            // ワーカーの終了を待つ。join するまで ThreadPool のメンバーは生きたままなので、ワーカーが破棄済みのメンバーを触ることは無い。
            // joinable で確かめるのは、2 回目の呼び出し (デストラクター) で join 済みのスレッドを再び join しないため。
            if (w.joinable()) {
                w.join();
            }
        }
    }

    /// タスクを待ち行列へ積む。受け付けたら true (fn はキューへ移動済み)、受け付けられなければ false (fn は呼び出し側に残る)。
    /// 受け付けられないのは、停止要求の後で全ワーカーが既に抜けたとき。このとき積むと誰も取り出さず、future が永遠に完了しない。
    bool Submit(std::function<void()>& fn) {
        // 呼ばれるスレッド: 任意 (メイン・ワーカー・I/O スレッドなど)。ワーカー内から再投入してもよい。
        // 積んだ後は fn の所有権がキューに移り、投入側は触らない。実行するのは空いたワーカー 1 本。
        {
            // m_queue への追加は WorkerLoop の取り出しと同時に起きうるので、ロックで守る。時刻を取るのもロックの中なので、キューの並びと enqueuedAt の順序が一致する。
            std::lock_guard lk(m_mutex);
            // 停止要求が出た後でも、生存ワーカーが 1 本でも残っていれば受け付ける。
            // 残っているワーカーは、抜ける前に必ず同じロックの下で待ち行列を確かめる (WorkerLoop 参照) ので、いま積んだ分も実行される。
            // 例: 消化中のタスクが続きの仕事を Submit するケース。これを断ると future が完了せず、get() で待つ側が永遠に止まる。
            if (m_stop.load() && m_aliveWorkers == 0) {
                return false;
            }
            // 未完了の数は、ワーカーが取り出せるようになる前 (このロックの中) に増やす。先に実行が終わって減算が先行すると、数が一瞬負になるため。
            m_pending.fetch_add(1, std::memory_order_relaxed);
            m_queue.push_back({ std::move(fn), std::chrono::steady_clock::now() });
            m_queued.fetch_add(1, std::memory_order_relaxed);
        }
        // 待っているワーカーを 1 本だけ起こす。1 件増えたので 1 本で足りる。ロックの外で通知するのは、起きたワーカーがすぐロックを取れるようにするため。
        m_cv.notify_one();
        return true;
    }

    /// RunTaskGuarded の公開口。プールが無いとき、呼び出し元のスレッドで同じ例外の扱いにするために TaskSystem 側から使う。
    static void RunInline(const Task& task) noexcept { RunTaskGuarded(task); }

    /// m_workers は構築後に変わらないので、ロック無しで読んでよい。
    int WorkerCount() const { return static_cast<int>(m_workers.size()); }
    int PendingCount() const { return m_pending.load(std::memory_order_relaxed); }

    TaskSystem::Stats GetStats() const
    {
        // 統計のスナップショットを作る。呼ばれるスレッド: 任意 (デバッグ UI・プロファイラーなど)。
        // 各値を個別の atomic から relaxed で読むので、ある瞬間の厳密な整合は保証せず、値同士が少しずれることがある (表示用)。
        TaskSystem::Stats stats;
        stats.workerCount = WorkerCount();
        stats.queuedCount = m_queued.load(std::memory_order_relaxed);
        stats.activeCount = m_active.load(std::memory_order_relaxed);
        stats.completedCount = m_completed.load(std::memory_order_relaxed);
        // 内部はナノ秒の整数で積算 (浮動小数だと足し込むうちに桁落ちする)、報告のときだけミリ秒の double に直す。
        constexpr double kNanosecondsToMilliseconds = 1.0 / 1'000'000.0;
        stats.totalQueueWaitMs = static_cast<double>(m_totalQueueWaitNs.load(std::memory_order_relaxed))
            * kNanosecondsToMilliseconds;
        stats.totalExecutionMs = static_cast<double>(m_totalExecutionNs.load(std::memory_order_relaxed))
            * kNanosecondsToMilliseconds;
        stats.maxQueueWaitMs = static_cast<double>(m_maxQueueWaitNs.load(std::memory_order_relaxed))
            * kNanosecondsToMilliseconds;
        stats.maxExecutionMs = static_cast<double>(m_maxExecutionNs.load(std::memory_order_relaxed))
            * kNanosecondsToMilliseconds;
        return stats;
    }
};

/// 共有プールの唯一のインスタンス。Init で作り Shutdown で消す。
/// この unique_ptr 自体 (ポインターの値) の読み書きは s_poolMutex で守る。
/// 読む側 (Submit / GetStats / WorkerCount / PendingCount) は shared_lock、書き換える側 (Init / Shutdown の差し替えの瞬間) は unique_lock を取る。
/// 読む側が複数同時に入れるのは、投入が頻繁で、読み取り同士を直列にしたくないため。
std::unique_ptr<ThreadPool> s_pool;
/// s_pool のポインターを守る読み書きロック。保持するのはポインターを読む・差し替える短い間だけで、タスクの実行や join は持ったまま行わない (持ったまま join すると、消化中のタスクが Submit でこのロックを待ち、デッドロックする)。
std::shared_mutex s_poolMutex;
/// Init / Shutdown 同士を直列にするロック。2 つのスレッドが同時に Shutdown して同じワーカーを二重に join するのを防ぐ。s_poolMutex より先に取る (逆順に取るとデッドロックする)。
std::mutex s_lifecycleMutex;
/// Init が一度でも呼ばれたか。Init 忘れを assert で見つけるための印で、Shutdown 後に戻さないのは「Shutdown 後の Submit は呼び出し元で実行する」と「Init 忘れ」を区別するため。立てる側と見る側に他のデータの受け渡しは無いので relaxed。
std::atomic<bool> s_everInitialized{ false };
/// プール以外で動くワーカー (音声スレッドなど) の稼働数をカテゴリーごとに数える。添字は ExternalWorkerCategory。統計表示専用なので relaxed。
std::array<std::atomic<int>, 3> s_externalWorkers{};

} // namespace

void TaskSystem::Init(int numWorkers) {
    // プールを作る。呼ばれるスレッド: メインスレッド (エンジン起動時に 1 回)。
    // 0 以下ならハードウェアのスレッド数を使う。hardware_concurrency は取れないと 0 を返すので、最低 1 本は確保する。
    const int n = (numWorkers > 0)
        ? numWorkers
        : static_cast<int>(std::thread::hardware_concurrency());
    // Init / Shutdown 同士の直列化。
    std::lock_guard lifecycle(s_lifecycleMutex);
    auto fresh = std::make_unique<ThreadPool>(n > 0 ? n : 1);
    std::unique_ptr<ThreadPool> previous;
    {
        // ポインターの差し替えは書き込みなので unique_lock。入れ替えの瞬間だけ Submit などを止める。
        std::unique_lock lk(s_poolMutex);
        previous = std::move(s_pool);
        s_pool = std::move(fresh);
    }
    s_everInitialized.store(true, std::memory_order_relaxed);
    // 二重に Init されたときの古いプール。ロックの外で破棄して、残りのタスクを消化させてから join する。差し替え後なので、消化中のタスクが Submit しても新しいプールへ入る。
    previous.reset();
}

void TaskSystem::Shutdown() {
    // プールを破棄する。呼ばれるスレッド: 通常はメインスレッド (終了時に 1 回)。他のスレッドが Submit / GetStats を同時に呼んでいてもよい。
    // 手順を 2 段に分けている。(1) プールを生かしたまま停止して join する、(2) その後でポインターを外して破棄する。
    // 1 段で s_pool.reset() すると、unique_ptr はポインターを空にしてから中身を壊すので、消化中のタスクの Submit が空のポインターを踏む。
    // また (2) を (1) より先にすると、Submit が読んだ直後のプールを破棄してしまい、解放後使用になる。
    std::lock_guard lifecycle(s_lifecycleMutex);
    ThreadPool* pool = nullptr;
    {
        std::shared_lock lk(s_poolMutex);
        pool = s_pool.get();
    }
    if (pool == nullptr) {
        return;
    }
    // ここから先のポインター差し替えは s_lifecycleMutex を持つ自分だけが行うので、pool は join の間も生きている。
    // 消化中のタスクが Submit するときは s_poolMutex の shared_lock を取るが、ここでは s_poolMutex を持っていないので待たされない。
    pool->StopAndJoin();
    std::unique_ptr<ThreadPool> doomed;
    {
        // join が済み、全ワーカーは抜けている。ポインターを外す。これ以降の Submit は pool が無いので呼び出し元のスレッドで実行される (SubmitRaw 参照)。
        std::unique_lock lk(s_poolMutex);
        doomed = std::move(s_pool);
    }
    // doomed はここで破棄される (デストラクターの StopAndJoin は何もしない)。
}

TaskSystem::ExternalWorkerScope::ExternalWorkerScope(ExternalWorkerCategory category) noexcept
    : m_category(category)
{
    // 外部ワーカーが自分の実行期間の開始を宣言する。対象のワーカースレッド自身が生成する。数えるだけなので relaxed。
    s_externalWorkers[static_cast<size_t>(m_category)].fetch_add(1, std::memory_order_relaxed);
}

TaskSystem::ExternalWorkerScope::~ExternalWorkerScope()
{
    // スコープを抜けた (ワーカーが終わる) ので登録を外す。
    s_externalWorkers[static_cast<size_t>(m_category)].fetch_sub(1, std::memory_order_relaxed);
}

void TaskSystem::SubmitRaw(std::function<void()> task) {
    // Submit テンプレートが使う型消去済みの投入口。呼ばれるスレッド: 任意。Init 前に呼ぶとプールが無いので assert で検出する。
    assert(s_everInitialized.load(std::memory_order_relaxed) && "TaskSystem::Init() has not been called");
    bool accepted = false;
    {
        // プールのポインターを読む間だけ shared_lock を取る。Shutdown がポインターを外すのは unique_lock の下なので、この間に解放されることは無い。
        // ThreadPool::Submit は積むだけで、タスクを実行しない。ロックを持ったままタスクを走らせると、そのタスクが Submit してデッドロックするため。
        std::shared_lock lk(s_poolMutex);
        if (s_pool) {
            accepted = s_pool->Submit(task);
        }
    }
    if (!accepted) {
        // プールが無い (Shutdown 後) か、全ワーカーが抜けた後。積んでも誰も実行せず future が永遠に完了しないので、呼び出し元のスレッドで今すぐ実行して future を完了させる。
        // 実行するのはロックの外。Submit 経由なら packaged_task が例外を future へ預ける。
        ThreadPool::RunInline(task);
    }
}

int TaskSystem::WorkerCount()
{
    // Shutdown が s_pool を外す瞬間と重ならないよう、読む間だけ shared_lock を取る。
    std::shared_lock lk(s_poolMutex);
    return s_pool ? s_pool->WorkerCount() : 0;
}
int TaskSystem::PendingCount()
{
    std::shared_lock lk(s_poolMutex);
    return s_pool ? s_pool->PendingCount() : 0;
}

TaskSystem::Stats TaskSystem::GetStats()
{
    // 共有プールの統計に、外部ワーカーの稼働数を足して返す。プールが無い (Init 前 / Shutdown 後) ときは 0 の統計から始める。
    // プールの統計を読む間だけ shared_lock を取る (Shutdown によるポインターの解放と重ならないようにするため)。外部ワーカーの atomic は下で別に読むので、ロックの外。
    Stats stats;
    {
        std::shared_lock lk(s_poolMutex);
        stats = s_pool ? s_pool->GetStats() : Stats{};
    }
    stats.externalOtherWorkerCount = s_externalWorkers[static_cast<size_t>(ExternalWorkerCategory::Other)]
        .load(std::memory_order_relaxed);
    stats.externalAudioWorkerCount = s_externalWorkers[static_cast<size_t>(ExternalWorkerCategory::Audio)]
        .load(std::memory_order_relaxed);
    stats.externalFluidWorkerCount = s_externalWorkers[static_cast<size_t>(ExternalWorkerCategory::VolumeFluid)]
        .load(std::memory_order_relaxed);
    stats.externalWorkerCount = stats.externalOtherWorkerCount + stats.externalAudioWorkerCount
        + stats.externalFluidWorkerCount;
    return stats;
}

} // namespace fbzz
