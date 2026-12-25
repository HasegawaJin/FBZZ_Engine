/// @file    RenderCommandTransportTests.cpp
/// @brief   RenderCommandTransport の記録・公開の順序、同期、待ち、終了の冪等性を、GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/RHI/Commands/RenderCommandTransport.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <semaphore>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {

using renderer::EarlySubmitKind;
using renderer::OpaqueQueueOrigin;
using renderer::RenderCommandTransport;
using renderer::ResourceSubmitOutcome;
using renderer::VertexBufferAccess;

/// @brief 描画スレッドが実行した順序を残す。描画スレッドから書き、生産側から読む。
class ExecutionLog {
public:
    void Add(int value)
    {
        std::lock_guard lock(m_mutex);
        m_values.push_back(value);
    }
    std::vector<int> Snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_values;
    }
private:
    mutable std::mutex m_mutex; ///< m_values を守る。
    std::vector<int> m_values; ///< 実行された値。実行順。
};

class RenderCommandTransportTest : public testkit::Fixture {
protected:
    /// @brief 前回の早期送信が忙しい (BUSY) 間だけ、短く待って再試行する。
    ResourceSubmitOutcome SubmitEarlyUntilNotBusy(EarlySubmitKind kind)
    {
        auto outcome = m_transport.TrySubmitPendingCommands(kind);
        for (int attempt = 0; attempt < 200 && outcome == ResourceSubmitOutcome::BUSY; ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            outcome = m_transport.TrySubmitPendingCommands(kind);
        }
        return outcome;
    }

    RenderCommandTransport m_transport; ///< 検証対象。実デバイスを持たない。
    ExecutionLog m_log; ///< 描画スレッドで実行された順序。
};

/// @brief CPU フレームの間に記録したコマンドは、EndCpuFrame で公開されるまで実行されず、記録順に実行される。
TEST_F(RenderCommandTransportTest, RecordedCommandsRunInOrderAfterEndCpuFrame)
{
    m_transport.BeginCpuFrame(1);
    m_transport.Record([this] { m_log.Add(1); });
    m_transport.Record([this] { m_log.Add(2); });
    m_transport.Record([this] { m_log.Add(3); });
    EXPECT_TRUE(m_log.Snapshot().empty());

    m_transport.EndCpuFrame([this] { m_log.Add(4); });
    m_transport.WaitForCpuFrame();

    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3, 4}));
}

/// @brief フレーム末尾の操作は通常のコマンドの後、フレーム終了処理の前に実行される。
TEST_F(RenderCommandTransportTest, FrameTailRunsAfterRecordedCommandsAndBeforeFrameEnd)
{
    m_transport.BeginCpuFrame(1);
    EXPECT_TRUE(m_transport.RecordFrameTail([this] { m_log.Add(2); }));
    m_transport.Record([this] { m_log.Add(1); });

    m_transport.EndCpuFrame([this] { m_log.Add(3); });
    m_transport.WaitForCpuFrame();

    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief CPU フレームが閉じている間は、フレーム末尾の操作を預けられない。
TEST_F(RenderCommandTransportTest, FrameTailIsRejectedWhileFrameIsClosed)
{
    EXPECT_FALSE(m_transport.RecordFrameTail([this] { m_log.Add(1); }));
    m_transport.WaitForCpuFrame();
    EXPECT_TRUE(m_log.Snapshot().empty());
}

/// @brief CPU フレームの外の Record は同期へ切り替わり、戻る前に実行済みになる。
TEST_F(RenderCommandTransportTest, RecordOutsideFrameRunsBeforeReturning)
{
    m_transport.Record([this] { m_log.Add(1); });
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1}));
}

/// @brief Sync は、それまでに記録したコマンドを先に流してから実行し、結果を返す。
TEST_F(RenderCommandTransportTest, SyncFlushesPendingCommandsBeforeRunning)
{
    m_transport.BeginCpuFrame(1);
    m_transport.Record([this] { m_log.Add(1); });
    m_transport.Record([this] { m_log.Add(2); });

    const int result = m_transport.Sync([this] {
        m_log.Add(3);
        return 7;
    });
    m_transport.EndCpuFrame([this] { m_log.Add(4); });
    m_transport.WaitForCpuFrame();

    EXPECT_EQ(result, 7);
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3, 4}));
}

/// @brief 生産側スレッドは描画スレッドではなく、Sync と Record の中身は描画スレッドで実行される。描画スレッド上の Record はその場で実行される。
TEST_F(RenderCommandTransportTest, SyncRunsOnRenderThreadAndNestedRecordRunsInline)
{
    EXPECT_FALSE(m_transport.IsRenderThread());

    bool onRenderThread = false;
    bool nestedRanInline = false;
    m_transport.Sync([&] {
        onRenderThread = m_transport.IsRenderThread();
        bool ran = false;
        m_transport.Record([&ran] { ran = true; });
        nestedRanInline = ran;
    });

    EXPECT_TRUE(onRenderThread);
    EXPECT_TRUE(nestedRanInline);
}

/// @brief CancelCpuFrame は未送信のコマンドとフレーム末尾の操作を捨て、フレームを閉じる。
TEST_F(RenderCommandTransportTest, CancelCpuFrameDiscardsPendingWork)
{
    m_transport.BeginCpuFrame(1);
    m_transport.Record([this] { m_log.Add(1); });
    EXPECT_TRUE(m_transport.RecordFrameTail([this] { m_log.Add(2); }));

    m_transport.CancelCpuFrame();
    m_transport.WaitForCpuFrame();

    EXPECT_TRUE(m_log.Snapshot().empty());
    EXPECT_FALSE(m_transport.RecordFrameTail([this] { m_log.Add(3); }));
}

/// @brief BeginCpuFrame で渡したフレーム番号を ApplicationSerial が返す。
TEST_F(RenderCommandTransportTest, ApplicationSerialFollowsBeginCpuFrame)
{
    m_transport.BeginCpuFrame(42);
    EXPECT_EQ(m_transport.ApplicationSerial(), 42u);
    m_transport.CancelCpuFrame();
}

/// @brief WaitForCpuFrame は、公開済みの遅いコマンドが終わるまで戻らない。
TEST_F(RenderCommandTransportTest, WaitForCpuFrameBlocksUntilSlowCommandFinishes)
{
    std::atomic<bool> finished{false};
    m_transport.BeginCpuFrame(1);
    m_transport.Record([&finished] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        finished.store(true);
    });
    m_transport.EndCpuFrame([] {});

    m_transport.WaitForCpuFrame();

    EXPECT_TRUE(finished.load());
}

/// @brief 何も積んでいないときの WaitForCpuFrame は待たずに戻る。
TEST_F(RenderCommandTransportTest, WaitForCpuFrameReturnsWhenIdle)
{
    m_transport.WaitForCpuFrame();
    m_transport.WaitForCpuFrame();
    EXPECT_TRUE(m_log.Snapshot().empty());
}

/// @brief Shutdown は描画スレッドで終了処理を 1 回だけ実行し、2 回目以降は何もしない。
TEST_F(RenderCommandTransportTest, ShutdownIsIdempotent)
{
    int teardownCount = 0;
    bool teardownOnRenderThread = false;

    m_transport.Shutdown([&] {
        ++teardownCount;
        teardownOnRenderThread = m_transport.IsRenderThread();
    });
    m_transport.Shutdown([&] { ++teardownCount; });

    EXPECT_EQ(teardownCount, 1);
    EXPECT_TRUE(teardownOnRenderThread);
}

/// @brief Shutdown は未送信のコマンドを流し切ってから終了処理を実行する。
TEST_F(RenderCommandTransportTest, ShutdownDrainsPendingCommandsBeforeTeardown)
{
    m_transport.BeginCpuFrame(1);
    m_transport.Record([this] { m_log.Add(1); });

    m_transport.Shutdown([this] { m_log.Add(2); });

    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2}));
}

/// @brief 読み取り境界の観測は、未送信のコマンドがある間は失敗し、空いたら成功して版が進む。
TEST_F(RenderCommandTransportTest, IdleReadBoundaryIsObservedOnlyWhenNothingIsPending)
{
    uint64_t submission = 0;
    uint64_t revision = 0;
    m_transport.BeginCpuFrame(1);
    m_transport.Record([] {});
    EXPECT_FALSE(m_transport.TryObserveIdleReadBoundary(submission, revision));

    m_transport.EndCpuFrame([] {});
    m_transport.WaitForCpuFrame();
    uint64_t firstRevision = 0;
    EXPECT_TRUE(m_transport.TryObserveIdleReadBoundary(submission, firstRevision));
    EXPECT_GE(submission, 1u);

    m_transport.Record([] {});
    uint64_t secondRevision = 0;
    EXPECT_TRUE(m_transport.TryObserveIdleReadBoundary(submission, secondRevision));
    EXPECT_GT(secondRevision, firstRevision);
}

/// @brief 生産側スレッド以外からの読み取り境界の観測は失敗する。
TEST_F(RenderCommandTransportTest, IdleReadBoundaryIsRejectedFromOtherThreads)
{
    bool observed = true;
    std::thread other([&] {
        uint64_t submission = 0;
        uint64_t revision = 0;
        observed = m_transport.TryObserveIdleReadBoundary(submission, revision);
    });
    other.join();
    EXPECT_FALSE(observed);
}

/// @brief 頂点バッファーを変更し得る記録が未送信の間は read を呼ばず、変更しない記録だけなら read を呼ぶ。
TEST_F(RenderCommandTransportTest, StableBufferStatesRequireNoPendingMutation)
{
    struct ReadProbe {
        int calls = 0;
        static void Read(void* context) { ++static_cast<ReadProbe*>(context)->calls; }
    };
    ReadProbe probe;

    m_transport.BeginCpuFrame(1);
    m_transport.Record([] {}, false, OpaqueQueueOrigin::OTHER, VertexBufferAccess::UNKNOWN);
    EXPECT_FALSE(m_transport.TryWithStableBufferStates(&ReadProbe::Read, &probe));
    EXPECT_EQ(probe.calls, 0);

    m_transport.EndCpuFrame([] {});
    m_transport.WaitForCpuFrame();
    EXPECT_TRUE(m_transport.TryWithStableBufferStates(&ReadProbe::Read, &probe));
    EXPECT_EQ(probe.calls, 1);
}

/// @brief 早期送信は、CPU 影転送だけが溜まっているときだけ成功し、混ざっていれば MIXED、何もなければ NO_QUEUED を返す。
TEST_F(RenderCommandTransportTest, EarlySubmitReportsWhyItDidNotSubmit)
{
    EXPECT_EQ(SubmitEarlyUntilNotBusy(EarlySubmitKind::CPU_SHADOW_TRANSFERS), ResourceSubmitOutcome::NO_QUEUED);

    m_transport.BeginCpuFrame(1);
    m_transport.Record([this] { m_log.Add(1); }, true, OpaqueQueueOrigin::RESOURCE_UPDATE);
    m_transport.Record([this] { m_log.Add(2); });
    EXPECT_EQ(SubmitEarlyUntilNotBusy(EarlySubmitKind::CPU_SHADOW_TRANSFERS), ResourceSubmitOutcome::MIXED);
    m_transport.CancelCpuFrame();

    m_transport.BeginCpuFrame(2);
    m_transport.Record([this] { m_log.Add(3); }, true, OpaqueQueueOrigin::RESOURCE_UPDATE);
    EXPECT_EQ(SubmitEarlyUntilNotBusy(EarlySubmitKind::CPU_SHADOW_TRANSFERS), ResourceSubmitOutcome::SUCCESS);
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{3}));

    EXPECT_EQ(SubmitEarlyUntilNotBusy(EarlySubmitKind::CPU_SHADOW_TRANSFERS), ResourceSubmitOutcome::NO_QUEUED);
    m_transport.CancelCpuFrame();
}

/// @brief PublishPendingCommands は、フレームの途中でもその時点までのコマンドを描画スレッドへ流す。
TEST_F(RenderCommandTransportTest, PublishPendingCommandsSendsCommandsBeforeEndOfFrame)
{
    m_transport.BeginCpuFrame(1);
    m_transport.Record([this] { m_log.Add(1); });
    m_transport.PublishPendingCommands();
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1}));

    m_transport.Record([this] { m_log.Add(2); });
    m_transport.EndCpuFrame([this] { m_log.Add(3); });
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 止めた描画スレッドを、生産側の待ちに入ったときだけ起こすための状態。
struct BusyWorkerPumpState {
    std::binary_semaphore* resume = nullptr; ///< 描画スレッドが待っている合図。
    bool waited = false; ///< 生産側が待ちに入ったか。
};
thread_local BusyWorkerPumpState* s_busyWorkerPump = nullptr;

void ResumeBusyWorkerFromWaitPump()
{
    if (s_busyWorkerPump && !s_busyWorkerPump->waited) {
        s_busyWorkerPump->waited = true;
        s_busyWorkerPump->resume->release();
    }
}

/// @brief 描画スレッドが前のパケットを処理中なら、PublishPendingCommands は待たずに戻る。残ったコマンドは次の送信で順番どおりに流れる。
TEST_F(RenderCommandTransportTest, PublishPendingCommandsLeavesCommandsPendingWhileTheWorkerIsBusy)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.Record([&] {
        entered.release();
        resume.acquire();
        m_log.Add(1);
    });
    m_transport.PublishPendingCommands();
    entered.acquire();

    // 待つ実装ではポンプが描画スレッドを起こす。テストは止まらず、待ったことが分かる。
    BusyWorkerPumpState pump{.resume = &resume};
    s_busyWorkerPump = &pump;
    m_transport.SetWaitPump(&ResumeBusyWorkerFromWaitPump);
    m_transport.Record([this] { m_log.Add(2); });
    m_transport.PublishPendingCommands();
    m_transport.SetWaitPump(nullptr);
    s_busyWorkerPump = nullptr;
    EXPECT_FALSE(pump.waited);

    if (!pump.waited) {
        resume.release();
    }
    m_transport.EndCpuFrame([this] { m_log.Add(3); });
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 描画スレッドを止めた状態で operation を呼び、生産側が待ちに入ったかを返す。待ちに入ったときは、ポンプが描画スレッドを進めるのでテストは止まらない。
template<typename Operation>
bool WaitsWhileTheWorkerIsBlocked(RenderCommandTransport& transport, std::binary_semaphore& resume, Operation operation)
{
    BusyWorkerPumpState pump{.resume = &resume};
    s_busyWorkerPump = &pump;
    transport.SetWaitPump(&ResumeBusyWorkerFromWaitPump);
    operation();
    transport.SetWaitPump(nullptr);
    s_busyWorkerPump = nullptr;
    return pump.waited;
}

/// @brief 同じフレームの途中で渡したパケットが処理中なら、EndCpuFrame は待たずに続きを後ろへ並べる。
TEST_F(RenderCommandTransportTest, EndCpuFrameQueuesBehindAPacketOfTheSameFrame)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.Record([&] {
        entered.release();
        resume.acquire();
        m_log.Add(1);
    });
    m_transport.PublishPendingCommands();
    entered.acquire();

    m_transport.Record([this] { m_log.Add(2); });
    const bool waited = WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.EndCpuFrame([this] { m_log.Add(3); });
    });
    EXPECT_FALSE(waited);
    if (!waited) {
        EXPECT_TRUE(m_log.Snapshot().empty());
        resume.release();
    }
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 前のフレームが処理中なら、EndCpuFrame は終わるまで待つ。ゲームの更新が表示より 2 フレーム以上先へ進まないようにするため。
TEST_F(RenderCommandTransportTest, EndCpuFrameWaitsForThePreviousFrame)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.Record([&] {
        entered.release();
        resume.acquire();
        m_log.Add(1);
    });
    m_transport.EndCpuFrame([] {});
    entered.acquire();

    // 途中で渡そうとしても、前のフレームが処理中なので列に残る。
    m_transport.BeginCpuFrame(2);
    m_transport.Record([this] { m_log.Add(2); });
    m_transport.PublishPendingCommands();
    const bool waited = WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.EndCpuFrame([this] { m_log.Add(3); });
    });
    EXPECT_TRUE(waited);
    if (!waited) {
        resume.release();
    }
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 開始処理が終わるまで、EndCpuFrame は戻らない。GPU が追い付かないときに、次の更新だけが先へ進まないようにするため。
TEST_F(RenderCommandTransportTest, EndCpuFrameWaitsUntilTheFrameHasBegun)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.RecordFrameBegin([&] {
        entered.release();
        resume.acquire();
        m_log.Add(1);
    });
    m_transport.PublishPendingCommands();
    entered.acquire();

    m_transport.Record([this] { m_log.Add(2); });
    const bool waited = WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.EndCpuFrame([this] { m_log.Add(3); });
    });
    EXPECT_TRUE(waited);
    if (!waited) {
        resume.release();
    }
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 途中で渡さなかったフレームでも、開始処理が終わるまで待つ。フレーム番号が前より小さくなっても変わらない。
TEST_F(RenderCommandTransportTest, EndCpuFrameWaitsForTheBeginOfAFrameSentWhole)
{
    m_transport.BeginCpuFrame(100);
    m_transport.RecordFrameBegin([this] { m_log.Add(1); });
    m_transport.EndCpuFrame([] {});
    m_transport.WaitForCpuFrame();

    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.RecordFrameBegin([&] {
        resume.acquire();
        m_log.Add(2);
    });
    const bool waited = WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.EndCpuFrame([this] { m_log.Add(3); });
    });
    EXPECT_TRUE(waited);
    if (!waited) {
        resume.release();
    }
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 開始処理が終わっていれば、残りの描画が処理中でも EndCpuFrame は待たない。CPU が上限の場面で、次の更新を遅らせないため。
TEST_F(RenderCommandTransportTest, EndCpuFrameDoesNotWaitOnceTheFrameHasBegun)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.RecordFrameBegin([this] { m_log.Add(1); });
    m_transport.Record([&] {
        entered.release();
        resume.acquire();
        m_log.Add(2);
    });
    m_transport.PublishPendingCommands();
    entered.acquire();

    const bool waited = WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.EndCpuFrame([this] { m_log.Add(3); });
    });
    EXPECT_FALSE(waited);
    if (!waited) {
        resume.release();
    }
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
}

/// @brief 取り消したフレームの開始処理は実行されない。その後のフレームは、それを待ち続けない。
TEST_F(RenderCommandTransportTest, DiscardedFrameBeginDoesNotStopTheNextFrame)
{
    m_transport.BeginCpuFrame(1);
    m_transport.RecordFrameBegin([this] { m_log.Add(1); });
    m_transport.CancelCpuFrame();

    m_transport.BeginCpuFrame(2);
    m_transport.EndCpuFrame([this] { m_log.Add(2); });
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{2}));
}

/// @brief 前のフレームの続きが並んでいる間の同期は、両方が終わってから実行される。
TEST_F(RenderCommandTransportTest, SyncRunsAfterBothPacketsOfThePreviousFrame)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.Record([&] {
        entered.release();
        resume.acquire();
        m_log.Add(1);
    });
    m_transport.PublishPendingCommands();
    entered.acquire();
    EXPECT_FALSE(WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.EndCpuFrame([this] { m_log.Add(2); });
    }));

    m_transport.BeginCpuFrame(2);
    m_transport.Record([this] { m_log.Add(3); });
    EXPECT_TRUE(WaitsWhileTheWorkerIsBlocked(m_transport, resume, [this] {
        m_transport.Sync([this] { m_log.Add(4); });
    }));
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3, 4}));
    m_transport.CancelCpuFrame();
}

/// @brief 途中のパケットと続きのパケットを何フレーム重ねても、命令は積んだ順に 1 回ずつ実行される。
TEST_F(RenderCommandTransportTest, FollowUpPacketsKeepTheRecordedOrderOverManyFrames)
{
    constexpr int FRAMES = 2000;
    std::vector<int> expected;
    for (int frame = 0; frame < FRAMES; ++frame) {
        const int first = frame * 3;
        m_transport.BeginCpuFrame(static_cast<uint64_t>(frame) + 1);
        m_transport.Record([this, first] { m_log.Add(first); });
        m_transport.PublishPendingCommands();
        m_transport.Record([this, first] { m_log.Add(first + 1); });
        m_transport.EndCpuFrame([this, first] { m_log.Add(first + 2); });
        expected.insert(expected.end(), {first, first + 1, first + 2});
    }
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), expected);
}

/// @brief RunWhileWorkerIsIdle は、渡し済みのパケットが終わってから記録側で実行する。積んだだけの命令は流さない。
TEST_F(RenderCommandTransportTest, RunWhileWorkerIsIdleWaitsForSentPacketsAndKeepsPendingCommands)
{
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    m_transport.BeginCpuFrame(1);
    m_transport.Record([&] {
        entered.release();
        resume.acquire();
        m_log.Add(1);
    });
    m_transport.EndCpuFrame([] {});
    entered.acquire();
    EXPECT_FALSE(m_transport.IsWorkerIdle());

    m_transport.BeginCpuFrame(2);
    m_transport.Record([this] { m_log.Add(3); });
    std::thread::id runner;
    EXPECT_TRUE(WaitsWhileTheWorkerIsBlocked(m_transport, resume, [&] {
        m_transport.RunWhileWorkerIsIdle([&] {
            runner = std::this_thread::get_id();
            m_log.Add(2);
        });
    }));
    EXPECT_EQ(runner, std::this_thread::get_id());
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2}));
    EXPECT_TRUE(m_transport.IsWorkerIdle());

    // 空いていれば、待ちの合図も無しに実行する。
    EXPECT_FALSE(WaitsWhileTheWorkerIsBlocked(m_transport, resume, [&] { m_transport.RunWhileWorkerIsIdle([] {}); }));
    m_transport.EndCpuFrame([this] { m_log.Add(4); });
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3, 4}));
}

/// @brief RunWhileWorkerIsIdle の処理は、バッファーの状態を変えうる。前に読んだ値を使い回せないように、読み取り境界の版が進む。
TEST_F(RenderCommandTransportTest, RunWhileWorkerIsIdleEndsTheReuseOfObservedStates)
{
    uint64_t submission = 0;
    uint64_t before = 0;
    ASSERT_TRUE(m_transport.TryObserveIdleReadBoundary(submission, before));

    m_transport.RunWhileWorkerIsIdle([] {});

    uint64_t after = 0;
    ASSERT_TRUE(m_transport.TryObserveIdleReadBoundary(submission, after));
    EXPECT_GT(after, before);
}

/// @brief CPU フレームが閉じていれば、PublishPendingCommands は何もしない。
TEST_F(RenderCommandTransportTest, PublishPendingCommandsDoesNothingWhileFrameIsClosed)
{
    m_transport.PublishPendingCommands();
    m_transport.WaitForCpuFrame();
    EXPECT_TRUE(m_log.Snapshot().empty());
}

/// @brief 内部領域に収まらない大きな命令 (DrawCall の複製のような値を持つ命令) も、記録順に実行され、破棄される。
TEST_F(RenderCommandTransportTest, LargeCommandsRunInOrderAndAreDestroyed)
{
    auto alive = std::make_shared<int>(0);
    m_transport.BeginCpuFrame(1);
    for (int index = 1; index <= 3; ++index) {
        // 値を 1 KiB 持たせて、内部領域 (64 バイト) に収まらない命令にする。
        std::array<int, 256> payload{};
        payload[0] = index;
        m_transport.Record([this, payload, alive] { m_log.Add(payload[0]); });
    }
    EXPECT_EQ(alive.use_count(), 4);
    m_transport.EndCpuFrame([] {});
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{1, 2, 3}));
    EXPECT_EQ(alive.use_count(), 1);
}

/// @brief 移動できるだけの (コピーできない) 命令も積める。
TEST_F(RenderCommandTransportTest, MoveOnlyCommandsAreAccepted)
{
    m_transport.BeginCpuFrame(1);
    auto value = std::make_unique<int>(7);
    m_transport.Record([this, value = std::move(value)] { m_log.Add(*value); });
    m_transport.EndCpuFrame([] {});
    m_transport.WaitForCpuFrame();
    EXPECT_EQ(m_log.Snapshot(), (std::vector<int>{7}));
}

} // namespace
} // namespace fbzz::tests
