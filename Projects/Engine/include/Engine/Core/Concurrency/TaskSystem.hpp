/// @file    TaskSystem.hpp
/// @brief   スレッドプールを中核としたバックグラウンド非同期タスク実行基盤。
/// @author  Hasegawa Jin
/// @date    2026-06-17

/// @note Submit(fn) -> future<T> の単一 API でどこからでも非同期タスクを投入できる。
#pragma once
#include <Engine/Api.hpp>
#include <functional>
#include <future>
#include <memory>
#include <cstdint>
#include <tuple>
#include <type_traits>

namespace fbzz {

class TaskSystem {
public:
    /// @brief 共有プール以外のワーカーの種類。統計 (Stats) でカテゴリー別に数えるために使う。
    enum class ExternalWorkerCategory : std::uint8_t { Other, Audio, VolumeFluid };

    /// @brief プールの稼働状況のスナップショット。各値は別々に読み取るため、互いに一瞬ずれることがある (表示用)。
    struct Stats {
        int workerCount = 0; ///< 共有プールのワーカー数。
        int queuedCount = 0; ///< 待機中のタスク数。
        int activeCount = 0; ///< 実行中のタスク数。
        int externalWorkerCount = 0; ///< ExternalWorkerScope に登録された外部ワーカー数の合計。
        int externalOtherWorkerCount = 0; ///< カテゴリー Other の外部ワーカー数。
        int externalAudioWorkerCount = 0; ///< カテゴリー Audio の外部ワーカー数。
        int externalFluidWorkerCount = 0; ///< カテゴリー VolumeFluid の外部ワーカー数。
        uint64_t completedCount = 0; ///< 完了したタスクの累計。
        double totalQueueWaitMs = 0.0; ///< 投入から実行開始までの待ち時間の累計 [ms]。
        double totalExecutionMs = 0.0; ///< 実行時間の累計 [ms]。
        double maxQueueWaitMs = 0.0; ///< 待ち時間の最大 [ms]。
        double maxExecutionMs = 0.0; ///< 実行時間の最大 [ms]。
    };

    /// @brief 共有プール以外で動くワーカーの実行期間を登録する。
    /// @note スコープの生成・破棄は対象ワーカー上で行う。
    class ExternalWorkerScope {
    public:
        FBZZ_ENGINE_API explicit ExternalWorkerScope(ExternalWorkerCategory category) noexcept;
        FBZZ_ENGINE_API ~ExternalWorkerScope();
        ExternalWorkerScope(const ExternalWorkerScope&) = delete;
        ExternalWorkerScope& operator=(const ExternalWorkerScope&) = delete;

    private:
        ExternalWorkerCategory m_category; ///< このスコープが登録したワーカーのカテゴリー。
    };

    /// @brief エンジン起動時に一度だけ呼ぶ。numWorkers=0 で hw_concurrency を使用。
    FBZZ_ENGINE_API static void Init(int numWorkers = 0);
    /// @brief プールを止める。投入済みのタスクをすべて実行し終えてから全ワーカーを join する。
    /// @note メインスレッドから呼ぶ。Submit / GetStats と同時に呼んでもよい。Shutdown の最中や後に投入されたタスクは、ワーカーが残っていれば消化に加わり、残っていなければ呼び出し元のスレッドで実行される (future は必ず完了する)。
    FBZZ_ENGINE_API static void Shutdown();

    /// @brief 関数を共有プールのワーカーで非同期に実行し、結果を受け取る future を返す。
    /// @param[in] fn 実行する関数。コピー / ムーブして保持する。
    /// @param[in] args fn へ渡す引数。コピー / ムーブして保持する (参照を渡したいときは std::ref)。
    /// @return fn の戻り値を運ぶ future。fn が例外を投げると get() で再送出される。
    /// @note 任意のスレッドから呼べる (ワーカー内からの再投入も可)。ワーカー内から同じプールのタスクを future.get() で待つと、全ワーカーが待ちに入ってデッドロックしうる。
    template<typename F, typename... Args>
    static auto Submit(F&& fn, Args&&... args)
        -> std::future<std::invoke_result_t<F, Args...>>
    {
        using R = std::invoke_result_t<F, Args...>;
        auto bound = [fn  = std::forward<F>(fn),
                      tup = std::make_tuple(std::forward<Args>(args)...)]() mutable -> R {
            return std::apply(std::move(fn), std::move(tup));
        };
        auto pt  = std::make_shared<std::packaged_task<R()>>(std::move(bound));
        auto fut = pt->get_future();
        SubmitRaw([pt = std::move(pt)] { (*pt)(); });
        return fut;
    }

    /// @brief 共有プールのワーカー数。Init 前は 0。
    FBZZ_ENGINE_API static int WorkerCount();
    /// @brief 投入済みで未完了のタスク数 (待機中 + 実行中)。任意のスレッドから読める統計値で、厳密な同期は取らない。
    FBZZ_ENGINE_API static int PendingCount();
    /// @brief 共有プールと登録済み外部ワーカーの現在数、およびプールの累積待ち時間を返す。
    [[nodiscard]] FBZZ_ENGINE_API static Stats GetStats();

private:
    /// @brief Submit が使う型消去済みの投入口。task はワーカー 1 本が 1 回だけ実行する。
    FBZZ_ENGINE_API static void SubmitRaw(std::function<void()> task);
};

} // namespace fbzz
