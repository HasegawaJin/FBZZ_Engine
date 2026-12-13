/// @file    RenderGraphQueues.cpp
/// @brief   レンダーグラフの計画で、各パスを走らせるキューと、キューをまたぐ受け渡し (区間・完了を待つ位置) を申告から決める。
/// @author  Hasegawa Jin
/// @date    2026-12-13
///
/// @note 描画キューが本線で、ほかのキューのパスは «区間» として本線から受け渡されて走る。受け渡しのバリアは RenderGraphBarriers.cpp が並べる (Docs/design/render-graph.md の「キューの割り当て」)。
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {
namespace {

/// @brief 区間が触る資源の名前 → 区間のどこかのパスが書くか。
using QueueTouches = std::unordered_map<std::string_view, bool>;

/// @brief 申告が書く申告か (Write と ReadWrite)。
bool WritesAccess(const RenderResourceAccess& access)
{
    return access.usage != RenderResourceUsage::Read;
}

/// @brief パスの申告を、区間が触る資源の表へ足す。ブラックボードは CPU 側の値なので、キューの順序づけには関係しない。
/// @param[in] pass 区間のパス。
/// @param[in,out] touches 区間が触る資源の表。
void AddQueueTouches(const RenderGraphPass& pass, QueueTouches& touches)
{
    for (const auto& access : pass.accesses) {
        if (access.name.starts_with(BLACKBOARD_RESOURCE_PREFIX)) {
            continue;
        }
        bool& writes = touches[access.name];
        writes = writes || WritesAccess(access);
    }
}

/// @brief 描画キューのパスが、まだ完了を待っていない区間と同じ資源を触るか。
/// @param[in] pass 描画キューのパス。
/// @param[in] touches 区間が触る資源の表。
/// @return どちらかが書く資源を共有していれば true (区間の完了を待ってから走らせる)。
/// @note 両方が読むだけの資源は、待たずに重ねてよい。受け渡しの前に描画キューが読み取りの使い方へ切り替えてあり、重なる間はどちらのキューも切り替えないため。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization Multi-engine synchronization: Multi-queue resource access
bool ConflictsWithQueueRun(const RenderGraphPass& pass, const QueueTouches& touches)
{
    for (const auto& access : pass.accesses) {
        const auto found = touches.find(access.name);
        if (found == touches.end()) {
            continue;
        }
        if (found->second || WritesAccess(access)) {
            return true;
        }
    }
    return false;
}

/// @brief 実行順を先頭から見て、描画キュー以外で続けて走るパスを区間にまとめ、描画キューが各区間の完了を待つ位置を決める。
/// @param[in] passes 登録したパス。
/// @param[in] order 実行順。
/// @param[in] passQueues パスの添字 → 走らせるキュー。
/// @return 区間を実行順に並べたもの。
/// @note フェンスを最小にするため、同じキューで続くパスは 1 つの区間にし、まだ待っていない区間がいくつあっても描画キューは 1 回だけ待つ (キューの中は投入順に終わるので、最後の区間を待てば前の区間も終わっている)。
std::vector<RenderGraphQueueRun> FindQueueRuns(const std::vector<RenderGraphPass>& passes, const std::vector<size_t>& order,
    const std::vector<GraphQueue>& passQueues)
{
    std::vector<RenderGraphQueueRun> runs;
    std::vector<size_t> waitingRuns;
    QueueTouches touches;
    for (size_t position = 0; position < order.size(); ++position) {
        const size_t passIndex = order[position];
        const GraphQueue queue = passQueues[passIndex];

        // 描画キュー以外のパス: 直前のパスと同じキューなら区間を延ばし、そうでなければ新しい区間を始める。
        if (queue != GraphQueue::GRAPHICS) {
            const bool continuesRun = !runs.empty() && runs.back().lastPass + 1 == position && runs.back().queue == queue;
            if (continuesRun) {
                runs.back().lastPass = position;
            } else {
                runs.push_back(RenderGraphQueueRun{queue, position, position, order.size()});
                waitingRuns.push_back(runs.size() - 1);
            }
            AddQueueTouches(passes[passIndex], touches);
            continue;
        }

        // 描画キューのパス: まだ待っていない区間と資源を取り合うなら、このパスの直前で待つ。取り合わなければ区間と重ねて走らせる。
        if (waitingRuns.empty() || !ConflictsWithQueueRun(passes[passIndex], touches)) {
            continue;
        }
        for (const size_t run : waitingRuns) {
            runs[run].waitPass = position;
        }
        waitingRuns.clear();
        touches.clear();
    }
    // 最後まで待たなかった区間は、最後のパスの後で待つ (waitPass は実行順の数のまま)。
    return runs;
}

/// @brief 区間が触る資源の名前を集める。
std::unordered_set<std::string_view> CollectRunTouches(const std::vector<RenderGraphPass>& passes, const std::vector<size_t>& order,
    const RenderGraphQueueRun& run)
{
    QueueTouches touches;
    for (size_t position = run.firstPass; position <= run.lastPass; ++position) {
        AddQueueTouches(passes[order[position]], touches);
    }
    std::unordered_set<std::string_view> names;
    for (const auto& [name, writes] : touches) {
        names.insert(name);
    }
    return names;
}

} // namespace

GraphQueue RenderGraphPlanner::ResolveQueue(const RenderGraphDeclaration& declaration, const RenderGraphPass& pass) const
{
    // 描画キューを望むパスと、別のキューを使えない構成 (コンピュートキューが無い・設定で切った) は描画キューで走らせる。
    if (pass.queue == GraphQueue::GRAPHICS || !m_asyncComputeQueue) {
        return GraphQueue::GRAPHICS;
    }
    // コンピュートキューは描画先へ書けない。描画先へ書くと申告したパスは、望んでも描画キューで走らせる。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#command-queue-access-compatibility D3D12 Enhanced Barriers: Command Queue Access Compatibility
    const auto& resources = declaration.Resources();
    for (const auto& access : pass.accesses) {
        const auto desc = resources.find(access.name);
        if (WritesAccess(access) && desc != resources.end() && desc->second.kind == RenderGraphResourceKind::RenderTarget) {
            return GraphQueue::GRAPHICS;
        }
    }
    return pass.queue;
}

std::vector<bool> RenderGraphPlanner::MarkQueueLeaders(const RenderGraphDeclaration& declaration, const std::vector<bool>& live) const
{
    // 別のキューで走るパスに印を付ける。印の付いたパスは、実行できるようになりしだい (依存元がすべて並んだら) 先に並べる。
    // 依存元までは前へ動かさない。描画キューのパスは今までどおり登録順の若いものから並べ (申告に出ない順序の前提を崩さない)、別のキューのパスだけを早く出す。
    const auto& passes = declaration.Passes();
    std::vector<bool> leaders(passes.size(), false);
    if (!m_asyncComputeQueue) {
        return leaders;
    }
    for (size_t pass = 0; pass < passes.size(); ++pass) {
        leaders[pass] = live[pass] && ResolveQueue(declaration, passes[pass]) != GraphQueue::GRAPHICS;
    }
    return leaders;
}

void RenderGraphPlanner::PlanQueues(const RenderGraphDeclaration& declaration, RenderGraphExecutionReport& report) const
{
    // 実行順が決まったあとに、各パスのキューを決め、描画キュー以外で走る区間と、描画キューがその完了を待つ位置を求める。
    // 除外したパスは走らないので GRAPHICS のまま (計画のどこからも読まれない)。
    const auto& passes = declaration.Passes();
    report.passQueues.assign(passes.size(), GraphQueue::GRAPHICS);
    for (const size_t passIndex : report.executionOrder) {
        report.passQueues[passIndex] = ResolveQueue(declaration, passes[passIndex]);
    }
    report.queueRuns = FindQueueRuns(passes, report.executionOrder, report.passQueues);
}

void RenderGraphPlanner::ExtendLifetimesOverQueueRuns(const RenderGraphDeclaration& declaration, const std::vector<size_t>& order,
    const std::vector<RenderGraphQueueRun>& queueRuns, std::vector<RenderGraphResourceLifetime>& lifetimes)
{
    // 区間の資源は、区間の最初のパスの前 (描画キューが受け渡す所) から、描画キューが完了を待つパスの前まで GPU が使っているかもしれない。
    // その間に描画キューのパスが同じ領域を別の資源として使うと、2 つのキューが同時に同じメモリを書く。寿命を延ばして、詰めで重ならないようにする。
    const auto& passes = declaration.Passes();
    for (const RenderGraphQueueRun& run : queueRuns) {
        const auto touched = CollectRunTouches(passes, order, run);
        const int runFirst = static_cast<int>(run.firstPass);
        const int lastBeforeWait = static_cast<int>(run.waitPass) - 1;
        for (RenderGraphResourceLifetime& lifetime : lifetimes) {
            if (!touched.contains(lifetime.name)) {
                continue;
            }
            lifetime.firstPass = std::min(lifetime.firstPass, runFirst);
            lifetime.lastPass = std::max(lifetime.lastPass, lastBeforeWait);
        }
    }
}

} // namespace fbzz::renderer
