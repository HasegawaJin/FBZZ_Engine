/// @file    SchedulerBatchingTests.cpp
/// @brief   SystemScheduler が競合と順序宣言からバッチ列を組み、固定ステップを刻むことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-09

/// @note Build() が組むバッチ列は «どの System が同時に走ってよいか» そのもの。競合を見落とせば
/// @note 2 本の System が同じ Component を同時に書き、再現しないデータ競合になる。逆に競合を
/// @note 過剰に見れば全部が直列化して並列化の意味が消える。どちらも実行結果が «だいたい合う»
/// @note ため、症状からは辿れない。

/// @note 固定ステップの刻み方も同じ性質を持つ。追いつき上限が効かないと、ブレークポイントで
/// @note 止めた次のフレームに数百回ぶんの物理が一気に走って世界が吹き飛ぶ。

/// @note 宣言そのものの値契約は `SchedulerDeclarationTests`、Build/Find/Shutdown の基本は
/// @note `SchedulerExecutionTests` が見る。ここは «組み上がった順序» だけを見る。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/LogSinks.hpp>

#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Core/Scheduler/SystemScheduler.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Physics/World/World.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

/// @note 実行順の記録先。同じバッチに入った System はワーカースレッドから同時に書くため、
/// @note 記録側で直列化しないとテスト自身がデータ競合になる。
class Trace {
public:
    void Record(std::string_view name)
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_entries.emplace_back(name);
    }

    [[nodiscard]] std::vector<std::string> Entries() const
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_entries;
    }

    void Clear()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_entries.clear();
    }

private:
    mutable std::mutex       m_mutex;
    std::vector<std::string> m_entries;
};

/// @note System は AddSystem<T>() から default 構築されるので、記録先をコンストラクタで
/// @note 渡せない。ファイル内で 1 つだけ持ち、fixture が各テストの先頭で空にする。
Trace& SharedTrace()
{
    static Trace trace;
    return trace;
}

struct Position {};
struct Velocity {};

/// @note 名前を記録するだけの System。順序制約は «型» で宣言するため、
/// @note テスト用の System は中身が同じでも別の型として書く必要がある。
struct WriteA final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "WriteA"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Writes<Position>(); }
};

struct WriteB final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "WriteB"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Writes<Position>(); }
};

struct ReadPosition final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "ReadPosition"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Reads<Position>(); }
};

struct ReadVelocity final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "ReadVelocity"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Reads<Velocity>(); }
};

struct TouchesEverything final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "TouchesEverything"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Unrestricted(); }
};

struct Leader final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "Leader"; }
    Phase GetPhase() const override { return Phase::Script; }
};

struct FollowerAfterLeader final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "FollowerAfterLeader"; }
    Phase GetPhase() const override { return Phase::Script; }
    OrderingHints    GetOrder() const override { return OrderingHints{}.After<Leader>(); }
};

struct Closer final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "Closer"; }
    Phase GetPhase() const override { return Phase::Script; }
};

struct OpenerBeforeCloser final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "OpenerBeforeCloser"; }
    Phase GetPhase() const override { return Phase::Script; }
    OrderingHints    GetOrder() const override { return OrderingHints{}.Before<Closer>(); }
};

struct FixedStepCounter final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "FixedStepCounter"; }
    Phase GetPhase() const override { return Phase::Physics; }
};

struct LateOnly final : ISystem {
    void Update(SystemContext& ctx) override
    {
        SharedTrace().Record(Name());
        observedAlpha = ctx.interpolationAlpha;
    }
    std::string_view Name() const override { return "LateOnly"; }
    Phase GetPhase() const override { return Phase::LateUpdate; }

    float observedAlpha = -1.0f;
};

struct ChainedMiddle;
struct ChainedLast;
struct ChainedFirst final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "First"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess GetAccess() const override { return ComponentAccess{}.Writes<Position>(); }
    OrderingHints GetOrder() const override;
};
struct ChainedMiddle final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "Middle"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess GetAccess() const override { return ComponentAccess{}.Writes<Velocity>(); }
    OrderingHints GetOrder() const override;
};
struct ChainedLast final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record(Name()); }
    std::string_view Name() const override { return "Last"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess GetAccess() const override { return ComponentAccess{}.Writes<Position>(); }
};
OrderingHints ChainedFirst::GetOrder() const { return OrderingHints{}.After<ChainedMiddle>(); }
OrderingHints ChainedMiddle::GetOrder() const { return OrderingHints{}.After<ChainedLast>(); }

struct CyclicSecond;
struct CyclicFirst final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record("update"); }
    void OnInit() override { SharedTrace().Record("init"); }
    void OnShutdown() override { SharedTrace().Record("shutdown"); }
    std::string_view Name() const override { return "CyclicFirst"; }
    Phase GetPhase() const override { return Phase::Script; }
    OrderingHints GetOrder() const override;
};
struct CyclicSecond final : ISystem {
    void Update(SystemContext&) override { SharedTrace().Record("update"); }
    std::string_view Name() const override { return "CyclicSecond"; }
    Phase GetPhase() const override { return Phase::Script; }
    OrderingHints GetOrder() const override { return OrderingHints{}.After<CyclicFirst>(); }
};
OrderingHints CyclicFirst::GetOrder() const { return OrderingHints{}.After<CyclicSecond>(); }

/// @note 例外を投げる System と、遅れて終わる System。Read だけ宣言して競合させず、同じバッチ (= 別々のワーカー) で走らせる。
/// @note 遅いほうは終了を atomic に記録する。例外が出た時点でこれが立っていなければ、ワーカーを待たずに抜けたことになる。
std::atomic<bool>& SlowSystemFinished()
{
    static std::atomic<bool> finished{ false };
    return finished;
}

struct ThrowingReader final : ISystem {
    void Update(SystemContext&) override { std::rethrow_exception(std::make_exception_ptr(std::runtime_error("system failure"))); }
    std::string_view Name() const override { return "ThrowingReader"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Reads<Position>(); }
};

struct SlowReader final : ISystem {
    void Update(SystemContext&) override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        SlowSystemFinished().store(true, std::memory_order_release);
    }
    std::string_view Name() const override { return "SlowReader"; }
    Phase GetPhase() const override { return Phase::Script; }
    ComponentAccess  GetAccess() const override { return ComponentAccess{}.Reads<Velocity>(); }
};

} /// @note namespace

class SchedulerBatchingTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        // 同じバッチの System はワーカースレッドで走る。プールが無いと Submit が落ちる。
        TaskSystem::Init(2);
        SharedTrace().Clear();
    }

    void TearDown() override
    {
        scheduler.Shutdown();
        TaskSystem::Shutdown();
        EngineFixture::TearDown();
    }

    SystemContext Context(float dt) { return SystemContext{ scene, world, nullptr, nullptr,
                                                            dt, dt, true }; }

    [[nodiscard]] std::vector<std::string> Trail() const { return SharedTrace().Entries(); }

    [[nodiscard]] std::size_t CountOf(std::string_view name) const
    {
        const std::vector<std::string> entries = SharedTrace().Entries();
        return static_cast<std::size_t>(
            std::count(entries.begin(), entries.end(), std::string(name)));
    }

    SystemScheduler      scheduler;
    scene::Scene         scene;
    physics::World       world;
};

/// @name 競合からの直列化

/// @brief Serialises systems that write the same component.
TEST_F(SchedulerBatchingTest, SerialisesSystemsThatWriteTheSameComponent)
{
    scheduler.AddSystem<WriteA>();
    scheduler.AddSystem<WriteB>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(testkit::kFixedDeltaTime));

    // 同じ Component を書く 2 本を同時に走らせると、再現しない壊れ方をする。
    // 順序の宣言が無い競合は «登録順» で決めるのが約束。
    EXPECT_EQ(Trail(), (std::vector<std::string>{ "WriteA", "WriteB" }));
}

/// @brief Serialises an unrestricted system against every other.
TEST_F(SchedulerBatchingTest, SerialisesAnUnrestrictedSystemAgainstEveryOther)
{
    scheduler.AddSystem<TouchesEverything>();
    scheduler.AddSystem<ReadPosition>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(testkit::kFixedDeltaTime));

    // 「何を触るか宣言できない」System は、全部と競合する扱いにするしかない。
    EXPECT_EQ(Trail(), (std::vector<std::string>{ "TouchesEverything", "ReadPosition" }));
}

/// @brief Runs systems with disjoint access together.
TEST_F(SchedulerBatchingTest, RunsSystemsWithDisjointAccessTogether)
{
    scheduler.AddSystem<ReadPosition>();
    scheduler.AddSystem<ReadVelocity>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(testkit::kFixedDeltaTime));

    // 触るものが重ならない 2 本は同じバッチに入り、並列に走る。順序は保証されないので
    // «両方走ったこと» だけを見る。ここが直列化していると並列化の意味が消える。
    EXPECT_EQ(CountOf("ReadPosition"), 1u);
    EXPECT_EQ(CountOf("ReadVelocity"), 1u);
}

/// @name 順序宣言

/// @brief Honours an after hint even against registration order.
TEST_F(SchedulerBatchingTest, HonoursAnAfterHintEvenAgainstRegistrationOrder)
{
    scheduler.AddSystem<FollowerAfterLeader>();
    scheduler.AddSystem<Leader>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(testkit::kFixedDeltaTime));

    // 登録順に負けると、宣言した依存が «たまたま順番が合っていただけ» になる。
    EXPECT_EQ(Trail(), (std::vector<std::string>{ "Leader", "FollowerAfterLeader" }));
}

/// @brief Honours a before hint even against registration order.
TEST_F(SchedulerBatchingTest, HonoursABeforeHintEvenAgainstRegistrationOrder)
{
    scheduler.AddSystem<Closer>();
    scheduler.AddSystem<OpenerBeforeCloser>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(testkit::kFixedDeltaTime));

    EXPECT_EQ(Trail(), (std::vector<std::string>{ "OpenerBeforeCloser", "Closer" }));
}

/// @brief Respects transitive ordering when conflicting endpoints were registered backwards.
TEST_F(SchedulerBatchingTest, RespectsTransitiveOrderingWhenConflictingEndpointsWereRegisteredBackwards)
{
    scheduler.AddSystem<ChainedFirst>();
    scheduler.AddSystem<ChainedMiddle>();
    scheduler.AddSystem<ChainedLast>();
    ASSERT_TRUE(scheduler.Build());
    scheduler.Update(Context(testkit::kFixedDeltaTime));
    EXPECT_EQ(Trail(), (std::vector<std::string>{"Last", "Middle", "First"}));
}

/// @brief Rejects cycles before initializing any system.
TEST_F(SchedulerBatchingTest, RejectsCyclesBeforeInitializingAnySystem)
{
    scheduler.AddSystem<CyclicFirst>();
    scheduler.AddSystem<CyclicSecond>();
    EXPECT_FALSE(scheduler.Build());
    scheduler.Shutdown();
    EXPECT_TRUE(Trail().empty());
}

/// @name 固定ステップ

/// @brief Runs a fixed step phase once per elapsed interval.
TEST_F(SchedulerBatchingTest, RunsAFixedStepPhaseOncePerElapsedInterval)
{
    scheduler.ConfigurePhase(Phase::Physics, PhaseConfig{ true, 60, 8.0f });
    scheduler.AddSystem<FixedStepCounter>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(3.5f / 60.0f));

    // 3.5 ステップぶんの時間なら 3 回。端数は次フレームへ持ち越す。
    EXPECT_EQ(CountOf("FixedStepCounter"), 3u);
}

/// @brief Clamps the fixed step catch up after a long stall.
TEST_F(SchedulerBatchingTest, ClampsTheFixedStepCatchUpAfterALongStall)
{
    scheduler.ConfigurePhase(Phase::Physics, PhaseConfig{ true, 60, 3.5f });
    scheduler.AddSystem<FixedStepCounter>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(10.0f));

    // 上限が無ければ 600 回。ブレークポイントで止めた次のフレームに 10 秒ぶんの
    // 物理が一気に走ると、掴んでいた物が視界の外まで飛ぶ。
    EXPECT_EQ(CountOf("FixedStepCounter"), 3u);
}

/// @brief Runs exactly one fixed step while single stepping.
TEST_F(SchedulerBatchingTest, RunsExactlyOneFixedStepWhileSingleStepping)
{
    scheduler.ConfigurePhase(Phase::Physics, PhaseConfig{ true, 60, 8.0f });
    scheduler.AddSystem<FixedStepCounter>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.SetSingleStep(true);
    scheduler.Update(Context(0.0f));
    scheduler.Update(Context(0.0f));

    // «1 コマ進める» は 1 回きり。解除し忘れると以降ずっと dt 無視で回り続ける。
    EXPECT_EQ(CountOf("FixedStepCounter"), 1u);
}

/// @brief Reset accumulator drops the leftover fraction.
TEST_F(SchedulerBatchingTest, ResetAccumulatorDropsTheLeftoverFraction)
{
    scheduler.ConfigurePhase(Phase::Physics, PhaseConfig{ true, 60, 8.0f });
    scheduler.AddSystem<FixedStepCounter>();
    ASSERT_TRUE(scheduler.Build());

    // 1 回実行し、0.5 ステップぶん残る
    scheduler.Update(Context(1.5f / 60.0f));
    scheduler.ResetAccumulator();
    // 残りを捨てていれば 1 ステップに届かない
    scheduler.Update(Context(0.6f / 60.0f));

    // Play を押し直したときに前セッションの端数が残っていると、開始直後に
    // 余分な 1 ステップが走って «押した瞬間に少し動く»。
    EXPECT_EQ(CountOf("FixedStepCounter"), 1u);
}

/// @name LateUpdate

/// @brief Update skips the late update phase.
TEST_F(SchedulerBatchingTest, UpdateSkipsTheLateUpdatePhase)
{
    scheduler.AddSystem<Leader>();
    scheduler.AddSystem<LateOnly>();
    ASSERT_TRUE(scheduler.Build());

    scheduler.Update(Context(testkit::kFixedDeltaTime));

    EXPECT_EQ(CountOf("Leader"), 1u);
    EXPECT_EQ(CountOf("LateOnly"), 0u);
}

/// @brief Late update runs only the late update phase.
TEST_F(SchedulerBatchingTest, LateUpdateRunsOnlyTheLateUpdatePhase)
{
    scheduler.AddSystem<Leader>();
    scheduler.AddSystem<LateOnly>();
    ASSERT_TRUE(scheduler.Build());

    SystemContext context = Context(testkit::kFixedDeltaTime);
    scheduler.LateUpdate(context);

    EXPECT_EQ(CountOf("LateOnly"), 1u);
    EXPECT_EQ(CountOf("Leader"), 0u);
}

/// @brief Late update reports how far the fixed step has progressed.
TEST_F(SchedulerBatchingTest, LateUpdateReportsHowFarTheFixedStepHasProgressed)
{
    scheduler.ConfigurePhase(Phase::Physics, PhaseConfig{ true, 60, 8.0f });
    scheduler.AddSystem<LateOnly>();
    ASSERT_TRUE(scheduler.Build());

    auto* lateSystem = static_cast<LateOnly*>(scheduler.FindSystem("LateOnly"));
    ASSERT_NE(lateSystem, nullptr);

    // 1 ステップ消化して 0.5 ステップ残る
    scheduler.Update(Context(1.5f / 60.0f));
    SystemContext context = Context(1.5f / 60.0f);
    scheduler.LateUpdate(context);

    // 描画はこの係数で «前回の確定姿勢と次の姿勢» を補間する。0 に固定すると
    // 60Hz 固定の物理が 144Hz の画面でカクつく。
    EXPECT_NEAR(lateSystem->observedAlpha, 0.5f, testkit::kLooseTolerance);
}

/// @brief Waits for every worker of a batch before rethrowing a system exception.
TEST_F(SchedulerBatchingTest, WaitsForEveryWorkerBeforeRethrowingASystemException)
{
    // 以前は、1 本が例外を投げると get() で関数を抜け、残りのワーカーが破棄済みのスタック上の計測配列を書いた。
    // 例外が出た時点で遅いほうの System がもう終わっていること (= 全員を待ってから投げ直したこと) を確かめる。
    SlowSystemFinished().store(false, std::memory_order_release);
    scheduler.AddSystem<ThrowingReader>();
    scheduler.AddSystem<SlowReader>();
    ASSERT_TRUE(scheduler.Build());

    EXPECT_THROW(scheduler.Update(Context(testkit::kFixedDeltaTime)), std::runtime_error);

    EXPECT_TRUE(SlowSystemFinished().load(std::memory_order_acquire));
}

} /// @note namespace fbzz::tests
