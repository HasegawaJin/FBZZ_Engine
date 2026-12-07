/// @file    RenderGraphExecutorTests.cpp
/// @brief   RenderGraphExecutor (実行と計測の枠だけ) を、計画結果を手で渡して検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実行順は Planner を使わず report.executionOrder へ直接書く。フックの呼び出し順と executePass の差し替えを固定する。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphExecutor.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {

using renderer::RenderGraphDeclaration;
using renderer::RenderGraphExecutionReport;
using renderer::RenderGraphExecutor;

class RenderGraphExecutorTest : public testkit::Fixture {};

/// @brief 指定した実行順でパス本体を呼び、フックは GPU 開始 → 本体 → GPU 終了 → CPU 終了 → 完了の順に回る。
TEST_F(RenderGraphExecutorTest, RunsInReportOrderAndWrapsEachPassWithHooks)
{
    std::vector<std::string> log;
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", {}, {}, [&] { log.push_back("run A"); });
    declaration.AddPass("B", {}, {}, [&] { log.push_back("run B"); });

    RenderGraphExecutionReport report;
    report.executionOrder = { 1, 0 };

    RenderGraphExecutor executor;
    executor.SetProfilerHooks([&](std::string_view name) { log.push_back("cpu+ " + std::string(name)); },
                              [&](std::string_view name) { log.push_back("cpu- " + std::string(name)); });
    executor.SetGpuProfilerHooks([&](std::string_view name) { log.push_back("gpu+ " + std::string(name)); },
                                 [&](std::string_view name) { log.push_back("gpu- " + std::string(name)); });
    executor.SetPassCompletedHook([&](size_t index) { log.push_back("done " + std::to_string(index)); });

    executor.Execute(declaration, report, {});

    EXPECT_EQ(log, (std::vector<std::string>{
        "cpu+ B", "gpu+ B", "run B", "gpu- B", "cpu- B", "done 1",
        "cpu+ A", "gpu+ A", "run A", "gpu- A", "cpu- A", "done 0" }));
    ASSERT_EQ(report.profiles.size(), 2u);
    EXPECT_EQ(report.profiles[0].name, "B");
    EXPECT_EQ(report.profiles[1].name, "A");
    EXPECT_GE(report.profiles[0].cpuMilliseconds, 0.0);
    EXPECT_EQ(report.profiles[0].gpuMilliseconds, -1.0);
}

/// @brief executePass を渡すと、パス本体の代わりに添字で呼ばれる。
TEST_F(RenderGraphExecutorTest, ExecutePassReplacesPassBodies)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", {}, {}, [] { ADD_FAILURE(); });

    RenderGraphExecutionReport report;
    report.executionOrder = { 0 };

    std::vector<size_t> called;
    RenderGraphExecutor executor;
    executor.Execute(declaration, report, [&](size_t index) { called.push_back(index); });

    EXPECT_EQ(called, (std::vector<size_t>{ 0 }));
}

/// @brief 本体の無いパスは executePass も無ければ飛ばし、計測にも載せない。前回の計測は作り直す。
TEST_F(RenderGraphExecutorTest, PassWithoutBodyIsSkippedAndProfilesAreRebuilt)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("NoBody", {}, {}, renderer::RenderGraphExecuteFn{});

    RenderGraphExecutionReport report;
    report.executionOrder = { 0 };
    report.profiles.push_back({ "stale", 1.0, -1.0 });

    RenderGraphExecutor executor;
    bool completed = false;
    executor.SetPassCompletedHook([&](size_t) { completed = true; });
    executor.Execute(declaration, report, {});

    EXPECT_TRUE(report.profiles.empty());
    EXPECT_FALSE(completed);
}

} // namespace fbzz::tests
