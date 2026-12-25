/// @file    RenderThread.hpp
/// @brief   所有済み描画入力を最大 1 フレームだけ処理する専用 CPU スレッド。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Util/FunctionRef.hpp>

namespace fbzz::renderer {

/// @note 入力はフレーム自身が所有し、Scene/Component や呼び出し元の一時領域を参照しない。
/// @note 受付済みフレームの Execute と破棄は同じ Render Thread で行う。拒否された入力は producer が破棄する。
/// @see Docs/design/render-thread.md
class IRenderFrame {
public:
    virtual ~IRenderFrame() = default;
    virtual void Execute() = 0;
};

/// @note Submit/Wait は producer の同期点。ゲーム更新は Submit 間で処理中のフレームと並行できる。
/// @note 未完了の入力は、Submit で渡した 1 個と、SubmitFollowUp で並べたその続き 1 個までに限る。
/// @note Stop は新規入力を閉じ、受付済み入力の実行と破棄を待ってから thread を join する。
/// @note この executor は ImGui/Scene/RHI を自動的に thread-safe にしない。入力の所有契約が前提。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/threaded-rendering-in-unreal-engine Thread specific data structures.
class RenderThread final {
public:
    /// @brief 入力の公開前に空きスロットを確保する、ムーブ専用の予約。予約中はスロットのミューテックスを保持する。
    /// @note 未公開の予約を破棄しても、連番、フレーム、稼働状態は変化しない。
    class SubmissionReservation final {
    public:
        SubmissionReservation() = default;
        SubmissionReservation(SubmissionReservation&&) noexcept = default;
        SubmissionReservation& operator=(SubmissionReservation&&) noexcept = default;
        SubmissionReservation(const SubmissionReservation&) = delete;
        SubmissionReservation& operator=(const SubmissionReservation&) = delete;
        [[nodiscard]] bool IsValid() const { return m_owner && m_lock.owns_lock(); }
        /// @pre 有効な予約と生存中の実行器を使い、予約したスレッドで公開すること。
        /// @pre フレームがワーカーの全入力を所有していること。
        /// @note 通知の前に公開する。待機、コールバック、提出側でのフレーム実行は行わない。
        [[nodiscard]] FBZZ_GRAPHICS_API bool Publish(std::unique_ptr<IRenderFrame> frame);
    private:
        friend class RenderThread;
        SubmissionReservation(RenderThread& owner, uint64_t serial, std::unique_lock<std::mutex> lock)
            : m_owner(&owner), m_serial(serial), m_lock(std::move(lock)) {}
        RenderThread* m_owner = nullptr;  ///< ロックを取得した RenderThread。
        uint64_t m_serial = 0;  ///< ロックを取得した時点の通し番号。
        std::unique_lock<std::mutex> m_lock;  ///< スレッドの状態を保護するロック。
    };

    /// @return ミューテックスまたはスロットが使用中、停止処理中、ワーカー側からの呼び出し、または連番が増加していなければ無効な予約。
    /// @pre 呼び出し元はこの実行器の予約を保持していないこと。
    /// @note try-lock だけで判定し、成功後に入力の組み立てと連番の確定を行う。
    [[nodiscard]] FBZZ_GRAPHICS_API SubmissionReservation TryReserveSubmission(uint64_t serial);

    FBZZ_GRAPHICS_API RenderThread();
    FBZZ_GRAPHICS_API ~RenderThread();
    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

    /// @return 受付済みなら true。停止中、空入力、単調増加しない serial では false。
    /// @note 前フレームの入力が生存する間だけ待つ。serial は application frame の識別値。
    /// @pre Render Thread 自身から呼ばないこと。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Submit(uint64_t serial, std::unique_ptr<IRenderFrame> frame);

    /// @brief 先に渡した入力の完了を待たずに、その続きを後ろへ 1 個だけ並べる。
    /// @param[in] serial 入力の識別値。前に渡した値より大きくする。
    /// @param[in] frame 続きの入力。先に渡した入力の実行と破棄が終わってから処理する。
    /// @return 受付済みなら true。停止中、空入力、単調増加しない serial、または未完了の入力が上限に達していれば false。
    /// @pre Render Thread 自身から呼ばないこと。
    /// @note 1 つのフレームを分けて渡すときに使う。次のフレームの入力は Submit で渡し、前のフレームの完了を待つ。
    [[nodiscard]] FBZZ_GRAPHICS_API bool SubmitFollowUp(uint64_t serial, std::unique_ptr<IRenderFrame> frame);

    /// @return 指定 serial 以上の CPU 処理と入力破棄が完了したら true。未受付の未来 serial なら false。
    /// @pre Render Thread 自身から呼ばないこと。
    [[nodiscard]] FBZZ_GRAPHICS_API bool WaitUntilCompleted(uint64_t serial);

    /// @note 受付済みの最新入力が破棄されるまで待つ。GPU の fence は別途待つ。
    /// @pre Render Thread 自身から呼ばないこと。
    FBZZ_GRAPHICS_API void WaitIdle();

    /// @return ミューテックスを取得でき、待ち行列に入力がなく、実行と入力の破棄も完了していれば true。
    /// @pre 呼び出し元はこの実行器の予約を保持していないこと。
    /// @note ワーカーからの呼び出しやロック取得失敗時は、待機や処理の進行を行わず false を返す。true は確認時点の状態を示す。
    [[nodiscard]] FBZZ_GRAPHICS_API bool TryIsIdle();

    /// @return 待ち行列に入力がなく、実行と入力の破棄も完了していれば true。
    /// @pre Render Thread 自身から呼ばず、呼び出し元はこの実行器の予約を保持していないこと。
    /// @note 状態を守るミューテックスは取るが、処理の完了は待たない。TryIsIdle と違い、空いているのにロックの競合で false を返すことはない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsIdle();

    /// @return 指定したパケットの実行と破棄が完了済みなら true。ロックを取得できなければ false。
    [[nodiscard]] FBZZ_GRAPHICS_API bool TryHasCompleted(uint64_t serial);

    /// @pre producer から呼ぶ。Stop 同士を並行実行せず、Render Thread 自身から呼ばないこと。
    FBZZ_GRAPHICS_API void Stop();

    /// @note 同期呼び出しの再入を判定し、Render Thread が自分の完了を待たないための境界。
    [[nodiscard]] bool IsCurrentThread() const { return CalledFromWorker(); }
    /// @note 起動時に producer が設定する。Win32 の送信メッセージを完了待ち中にも処理するための hook。
    void SetWaitPump(void (*pump)()) { m_waitPump = pump; }

private:
    /// @brief 受け付けて、まだ実行を始めていない入力。
    struct QueuedFrame {
        std::unique_ptr<IRenderFrame> frame; ///< 実行する入力。
        uint64_t serial = 0; ///< 入力の識別値。
        profiler::frame_timeline::Context timeline; ///< 渡した側の、タイムライン計測の文脈。
    };
    static constexpr size_t MAX_UNFINISHED = 2; ///< 未完了の入力の上限。先に渡した 1 個と、その続きの 1 個。

    FBZZ_GRAPHICS_API void Run();
    [[nodiscard]] FBZZ_GRAPHICS_API bool CalledFromWorker() const;
    FBZZ_GRAPHICS_API void Wait(std::unique_lock<std::mutex>& lock, util::FunctionRef<bool()> ready);

    std::mutex m_mutex;  ///< 共有状態を保護するミューテックス。
    std::condition_variable m_wakeup;  ///< ワーカーを起こす条件変数。
    std::condition_variable m_completed;  ///< フレームの完了を知らせる条件変数。
    std::vector<QueuedFrame> m_queue;  ///< 実行待ちの入力。渡された順。
    size_t m_unfinished = 0;  ///< 受け付けて、実行と破棄が終わっていない入力の数。
    uint64_t m_submittedSerial = 0;  ///< 提出済みのフレームの通し番号。
    uint64_t m_completedSerial = 0;  ///< 完了済みのフレームの通し番号。
    bool m_stopping = false;  ///< 停止を要求したか。
    void (*m_waitPump)() = nullptr;
    std::jthread m_thread;  ///< 描画ワーカースレッド。
    const std::thread::id m_workerId;  ///< ワーカースレッドの識別子。
};

} // namespace fbzz::renderer
