/// @file    DX12DeviceRemovedReportTests.cpp
/// @brief   GPU クラッシュの記録 (DRED) が、止まったパス・命令・資源の名前を読める行になることを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/DX12/DX12DeviceRemovedReport.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

namespace dred = renderer::dred;

/// @brief 行を改行でつなぐ。どの行に出たかを問わない確認と、失敗したときの表示に使う。
std::string Join(const std::vector<std::string>& lines)
{
    std::string text;
    for (const auto& line : lines) {
        text += line;
        text += '\n';
    }
    return text;
}

class DX12DeviceRemovedReportTest : public testkit::Fixture {
protected:
    /// @brief 1 本のコマンドリストの記録を作る。渡した配列は、結果を使い終わるまで生かしておく。
    template <std::size_t OPS, std::size_t CONTEXTS>
    static D3D12_AUTO_BREADCRUMB_NODE1 MakeList(const wchar_t* name, const std::array<D3D12_AUTO_BREADCRUMB_OP, OPS>& operations,
                                              std::array<D3D12_DRED_BREADCRUMB_CONTEXT, CONTEXTS>& contexts, const UINT& completed)
    {
        D3D12_AUTO_BREADCRUMB_NODE1 node{};
        node.pCommandListDebugNameW = name;
        node.pCommandQueueDebugNameW = L"Graphics Queue";
        node.BreadcrumbCount = static_cast<UINT>(operations.size());
        node.pLastBreadcrumbValue = &completed;
        node.pCommandHistory = operations.data();
        node.BreadcrumbContextsCount = static_cast<UINT>(contexts.size());
        node.pBreadcrumbContexts = contexts.data();
        return node;
    }
};
} // namespace

/// @brief 途中で止まったリストは、終わった数・開いたままの区間・最後に終わった命令・終わっていない命令が分かる。
TEST_F(DX12DeviceRemovedReportTest, UnfinishedListShowsWhereItStopped)
{
    constexpr std::array OPERATIONS{
        D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT, D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT, D3D12_AUTO_BREADCRUMB_OP_ENDEVENT,
        D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT, D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED,
        D3D12_AUTO_BREADCRUMB_OP_DISPATCH, D3D12_AUTO_BREADCRUMB_OP_ENDEVENT, D3D12_AUTO_BREADCRUMB_OP_ENDEVENT};
    std::array<D3D12_DRED_BREADCRUMB_CONTEXT, 3> contexts{{{0, L"Frame"}, {1, L"ShadowPass"}, {3, L"GBufferPass"}}};
    const UINT completed = 5;
    const auto list = MakeList(L"Frame Graphics List", OPERATIONS, contexts, completed);

    const std::string text = Join(dred::DescribeBreadcrumbs(&list));

    EXPECT_NE(text.find("command list \"Frame Graphics List\" on queue \"Graphics Queue\": 5 of 8 operations finished"), std::string::npos) << text;
    EXPECT_NE(text.find("inside: Frame > GBufferPass\n"), std::string::npos) << "終わった ShadowPass は含まない\n" << text;
    EXPECT_NE(text.find("finished     #4 DrawIndexedInstanced"), std::string::npos) << text;
    EXPECT_NE(text.find("not finished #5 Dispatch"), std::string::npos) << text;
}

/// @brief 終わったリストは出さない。終わったものしか無ければ、そのことを書く。
TEST_F(DX12DeviceRemovedReportTest, FinishedListsAreNotBlamed)
{
    constexpr std::array OPERATIONS{D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT, D3D12_AUTO_BREADCRUMB_OP_ENDEVENT};
    std::array<D3D12_DRED_BREADCRUMB_CONTEXT, 1> contexts{{{0, L"Frame"}}};
    const UINT allCompleted = 2;
    const UINT noneCompleted = 0;
    auto finished = MakeList(L"Copy List", OPERATIONS, contexts, allCompleted);

    const std::string onlyFinished = Join(dred::DescribeBreadcrumbs(&finished));
    EXPECT_EQ(onlyFinished.find("Copy List"), std::string::npos) << onlyFinished;
    EXPECT_NE(onlyFinished.find("every recorded command list had finished"), std::string::npos) << onlyFinished;

    const auto blocked = MakeList(L"Compute List", OPERATIONS, contexts, noneCompleted);
    finished.pNext = &blocked;
    const std::string both = Join(dred::DescribeBreadcrumbs(&finished));
    EXPECT_EQ(both.find("Copy List"), std::string::npos) << both;
    EXPECT_NE(both.find("\"Compute List\""), std::string::npos) << both;
    EXPECT_NE(both.find("0 of 2 operations finished"), std::string::npos) << both;
}

/// @brief 記録そのものが無いときと、名前の無いリストでも、行は空にならない。
TEST_F(DX12DeviceRemovedReportTest, MissingDataIsReportedAsMissing)
{
    EXPECT_NE(Join(dred::DescribeBreadcrumbs(nullptr)).find("D3D12 left no command progress"), std::string::npos);

    constexpr std::array OPERATIONS{D3D12_AUTO_BREADCRUMB_OP_DISPATCH};
    std::array<D3D12_DRED_BREADCRUMB_CONTEXT, 0> contexts{};
    const UINT completed = 0;
    auto unnamed = MakeList(nullptr, OPERATIONS, contexts, completed);
    unnamed.pCommandQueueDebugNameW = nullptr;
    const std::string text = Join(dred::DescribeBreadcrumbs(&unnamed));
    EXPECT_NE(text.find("command list \"(unnamed)\" on queue \"(unnamed)\""), std::string::npos) << text;
}

/// @brief 失った直後に読めなければ、間隔を空けて読み直す。すぐ読めれば待たず、いつまでも読めなければ上限で諦める。
TEST_F(DX12DeviceRemovedReportTest, LateRecordIsReadAgain)
{
    uint32_t reads = 0;
    uint32_t sleeps = 0;
    const auto sleep = [&sleeps](std::chrono::milliseconds duration) {
        EXPECT_EQ(duration, dred::RECORD_POLL_INTERVAL);
        ++sleeps;
    };

    EXPECT_TRUE(dred::WaitForRecord([&reads] { return ++reads == 1; }, sleep));
    EXPECT_EQ(sleeps, 0u) << "すぐ読めたのに待っている";

    reads = 0;
    EXPECT_TRUE(dred::WaitForRecord([&reads] { return ++reads == 4; }, sleep));
    EXPECT_EQ(reads, 4u);
    EXPECT_EQ(sleeps, 3u);

    reads = 0;
    sleeps = 0;
    EXPECT_FALSE(dred::WaitForRecord([&reads] { ++reads; return false; }, sleep));
    EXPECT_EQ(reads, dred::RECORD_POLL_LIMIT + 1);
    EXPECT_EQ(sleeps, dred::RECORD_POLL_LIMIT);
}

/// @brief 命令が多すぎて古い記録が上書きされていても、残っている範囲だけを正しい位置から読む。
TEST_F(DX12DeviceRemovedReportTest, LongListReadsTheWrappedHistory)
{
    constexpr UINT HISTORY_CAPACITY = 65536;
    constexpr UINT RECORDED = HISTORY_CAPACITY + 10;
    std::vector<D3D12_AUTO_BREADCRUMB_OP> history(HISTORY_CAPACITY, D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED);
    // 通し番号 65541 番の命令は、一周した 5 番目の場所に入る。
    history[5] = D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH;
    const UINT completed = HISTORY_CAPACITY + 5;
    D3D12_AUTO_BREADCRUMB_NODE1 list{};
    list.BreadcrumbCount = RECORDED;
    list.pLastBreadcrumbValue = &completed;
    list.pCommandHistory = history.data();

    const std::string text = Join(dred::DescribeBreadcrumbs(&list));

    EXPECT_NE(text.find("65541 of 65546 operations finished"), std::string::npos) << text;
    EXPECT_NE(text.find("not finished #65541 DispatchMesh"), std::string::npos) << text;
}

/// @brief 不正なアドレスの読み書きは、アドレスと、そこにある資源・解放した資源の名前が分かる。
TEST_F(DX12DeviceRemovedReportTest, PageFaultNamesLiveAndFreedResources)
{
    D3D12_DRED_ALLOCATION_NODE1 live{};
    live.ObjectNameW = L"SceneColor Color0";
    live.AllocationType = D3D12_DRED_ALLOCATION_TYPE_RESOURCE;
    D3D12_DRED_ALLOCATION_NODE1 freed{};
    freed.ObjectNameA = "VertexBuffer (MeshFactory.cpp:120)";
    freed.AllocationType = D3D12_DRED_ALLOCATION_TYPE_RESOURCE;
    D3D12_DRED_PAGE_FAULT_OUTPUT2 fault{};
    fault.PageFaultVA = 0x1234ABCD000ull;
    fault.pHeadExistingAllocationNode = &live;
    fault.pHeadRecentFreedAllocationNode = &freed;

    const std::string text = Join(dred::DescribePageFault(fault));

    EXPECT_NE(text.find("page fault at GPU address 0x000001234ABCD000"), std::string::npos) << text;
    EXPECT_NE(text.find("live:  \"SceneColor Color0\" (resource)"), std::string::npos) << text;
    EXPECT_NE(text.find("freed: \"VertexBuffer (MeshFactory.cpp:120)\" (resource)"), std::string::npos) << text;

    EXPECT_NE(Join(dred::DescribePageFault({})).find("no GPU page fault was recorded"), std::string::npos);
}

/// @brief 何も指定しなければ区間だけを記録し、環境変数で止める・細かくすることができる。
TEST_F(DX12DeviceRemovedReportTest, ModeFollowsTheEnvironmentValue)
{
    EXPECT_EQ(dred::ParseMode(L""), dred::Mode::MARKERS);
    EXPECT_EQ(dred::ParseMode(L"1"), dred::Mode::MARKERS);
    EXPECT_EQ(dred::ParseMode(L"0"), dred::Mode::OFF);
    EXPECT_EQ(dred::ParseMode(L"full"), dred::Mode::ALL_OPERATIONS);
}

} // namespace fbzz::tests
