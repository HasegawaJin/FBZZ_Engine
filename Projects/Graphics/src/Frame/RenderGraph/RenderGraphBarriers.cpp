/// @file    RenderGraphBarriers.cpp
/// @brief   レンダーグラフの計画で、パスごとに出すバリアの並び (面ごとの使い方の切り替え・領域の切り替え・初期化・加速構造の同期・キューの受け渡し) を申告から求める。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 実行のときはこの並びを描画器へ渡すだけで、描画器は束縛のたびにグラフの資源の状態を決め直さない (Docs/design/render-graph.md の「バリアの事前計算」)。
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::renderer {
namespace {

/// @brief 1 つのパスが、資源の面 1 つへ求める使い方。
struct PlaneUse {
    uint32_t resource = 0; ///< lifetimes の添字。
    GraphResourcePlane plane = GraphResourcePlane::COLOR; ///< 面。
    GraphResourceUse use = GraphResourceUse::SHADER_READ; ///< 使い方。

    /// @brief 資源の添字、面の順に並べる。計画の結果が申告の順に依らないようにするため。
    bool operator<(const PlaneUse& other) const
    {
        return std::tie(resource, plane) < std::tie(other.resource, other.plane);
    }
};

/// @brief 1 つのパスが、計画する資源 (描画先とテクスチャ) の面へ求める使い方と、加速構造の読み書き。
struct PassUses {
    std::vector<PlaneUse> planes; ///< 面ごとの使い方。資源の添字・面の順で、同じ面は 1 つにまとめる。
    bool readsAcceleration = false; ///< 加速構造を読むか (レイの追跡・TLAS の構築の入力)。
    bool writesAcceleration = false; ///< 加速構造を構築するか。
};

/// @brief 計画を作る途中の、資源の面 1 つの今の使い方。
struct PlaneCursor {
    GraphResourceUse current = GraphResourceUse::EXTERNAL; ///< 直前のパスが残した使い方。最初はグラフの外の状態。
    GraphQueue queue = GraphQueue::GRAPHICS; ///< 今の使い方で面を触るキュー。コンピュートキューだけが読む面は、描画キューが読む前に切り替え直す。
    bool touched = false; ///< このグラフで 1 度でも使ったか。
};

/// @brief lifetimes の添字 → 面ごとの今の使い方。
using PlaneCursors = std::vector<std::array<PlaneCursor, GRAPH_RESOURCE_PLANE_COUNT>>;

/// @brief 面を順に並べた表。面ごとの繰り返しに使う。
constexpr std::array<GraphResourcePlane, GRAPH_RESOURCE_PLANE_COUNT> ALL_PLANES{GraphResourcePlane::COLOR,
    GraphResourcePlane::DEPTH};

/// @brief 面ごとの表 (PlaneCursors) の添字。
constexpr size_t PlaneIndex(GraphResourcePlane plane)
{
    return static_cast<size_t>(plane);
}

/// @brief 申告 1 つが資源に求める使い方を返す。描画先とテクスチャ以外は状態を計画しないので空。
/// @param[in] kind 資源の種別。
/// @param[in] usage 読み・書き・読み書きの別。
/// @note 描画先は書くなら描画先、読むならシェーダーの読み取り。テクスチャは書くなら UAV、読むならシェーダーの読み取り。
/// @note バッファは頂点・インデックス・間接引数として申告なしに束縛されることが多く、状態の追跡 (DX12StateTracker) に任せる。
std::optional<GraphResourceUse> UseOfAccess(RenderGraphResourceKind kind, RenderResourceUsage usage)
{
    const bool writes = usage != RenderResourceUsage::Read;
    if (kind == RenderGraphResourceKind::RenderTarget) {
        return writes ? GraphResourceUse::RENDER_TARGET : GraphResourceUse::SHADER_READ;
    }
    if (kind == RenderGraphResourceKind::Texture) {
        return writes ? GraphResourceUse::UNORDERED_ACCESS : GraphResourceUse::SHADER_READ;
    }
    return std::nullopt;
}

/// @brief 資源が持つ面か。描画先は色の面の数と深度の有無で決まり、テクスチャは COLOR だけを持つ。
/// @param[in] desc 資源の宣言。
/// @param[in] plane 調べる面。
bool HasPlane(const RenderGraphResourceDesc& desc, GraphResourcePlane plane)
{
    if (desc.kind != RenderGraphResourceKind::RenderTarget) {
        return plane == GraphResourcePlane::COLOR;
    }
    if (plane == GraphResourcePlane::DEPTH) {
        return desc.withDepth;
    }
    return desc.colorCount > 0;
}

/// @brief 申告が触る面か。COLOR_READ は色の面だけ、DEPTH_READ は深度の面だけ、それ以外 (書く申告を含む) はすべての面を触る。
/// @param[in] purpose 申告の目的。
/// @param[in] plane 調べる面。
/// @note 書く申告は面を選べない。描画先を束縛すると、色の面と深度の面が両方とも出力になるため。
bool AccessTouchesPlane(RenderResourceAccessPurpose purpose, GraphResourcePlane plane)
{
    if (purpose == RenderResourceAccessPurpose::COLOR_READ) {
        return plane == GraphResourcePlane::COLOR;
    }
    if (purpose == RenderResourceAccessPurpose::DEPTH_READ) {
        return plane == GraphResourcePlane::DEPTH;
    }
    return true;
}

/// @brief 同じパスが同じ面を 2 度申告したときに、どちらの使い方を残すか。書く使い方を優先する (読むだけの使い方では書けない)。
GraphResourceUse MergeUse(GraphResourceUse first, GraphResourceUse second)
{
    if (first == GraphResourceUse::SHADER_READ) {
        return second;
    }
    return first;
}

/// @brief 面 1 つの使い方を足す。同じ面の申告が既にあれば 1 つにまとめる (読みと書きを別々に申告したパスは書く使い方になる)。
/// @param[in,out] planes パスの面ごとの使い方。
/// @param[in] added 足す使い方。
void AddPlaneUse(std::vector<PlaneUse>& planes, const PlaneUse& added)
{
    const auto same = std::find_if(planes.begin(), planes.end(),
        [&](const PlaneUse& entry) { return entry.resource == added.resource && entry.plane == added.plane; });
    if (same != planes.end()) {
        same->use = MergeUse(same->use, added.use);
        return;
    }
    planes.push_back(added);
}

/// @brief パス 1 つの申告を、資源の面ごとの使い方と加速構造の読み書きへまとめる。
/// @param[in] pass 申告を読むパス。
/// @param[in] indexOf 資源名 → lifetimes の添字。
/// @param[in] lifetimes 資源の宣言 (種別と面の有無) を読む寿命の一覧。
PassUses CollectPassUses(const RenderGraphPass& pass, const std::unordered_map<std::string_view, uint32_t>& indexOf,
    const std::vector<RenderGraphResourceLifetime>& lifetimes)
{
    PassUses uses;
    for (const auto& access : pass.accesses) {
        // 加速構造は状態 (レイアウト) を持たないので、構築と読みの順序だけを覚える。
        if (access.purpose == RenderResourceAccessPurpose::AS_WRITE) {
            uses.writesAcceleration = true;
            continue;
        }
        const auto found = indexOf.find(access.name);
        if (found == indexOf.end()) {
            continue;
        }
        const RenderGraphResourceDesc& desc = lifetimes[found->second].desc;
        if (desc.kind == RenderGraphResourceKind::AccelerationStructure) {
            uses.readsAcceleration = true;
            continue;
        }
        const auto use = UseOfAccess(desc.kind, access.usage);
        if (!use) {
            continue;
        }
        // 資源が持ち、申告が触る面ごとに使い方を足す (COLOR_READ・DEPTH_READ はどちらか片方の面だけ)。
        for (const GraphResourcePlane plane : ALL_PLANES) {
            if (HasPlane(desc, plane) && AccessTouchesPlane(access.purpose, plane)) {
                AddPlaneUse(uses.planes, PlaneUse{found->second, plane, *use});
            }
        }
    }
    // 面の並びを資源の添字・面の順にそろえ、計画の結果が申告の順に依らないようにする。
    std::sort(uses.planes.begin(), uses.planes.end());
    return uses;
}

/// @brief 最初の使用の前に、ヒープの領域を切り替える資源か。グラフがヒープへ置いた資源 (一時資源) だけが当てはまる。
bool ActivatesOnFirstUse(const RenderGraphResourceLifetime& lifetime)
{
    return lifetime.heapIndex >= 0;
}

/// @brief 今の使い方のまま、次の使い方ができるか。読み取りは、触るキューが変わると状態が変わる (コンピュートキューだけが読む状態はピクセルシェーダーの読み取りを含まない)。
/// @param[in] cursor 面の今の使い方と触るキュー。
/// @param[in] use 次の使い方。
/// @param[in] queue 次の使い方で触るキュー。
bool KeepsUse(const PlaneCursor& cursor, GraphResourceUse use, GraphQueue queue)
{
    if (cursor.current != use) {
        return false;
    }
    return use != GraphResourceUse::SHADER_READ || cursor.queue == queue;
}

/// @brief 資源の面 1 つを、このパスが求める使い方へ切り替えるバリアを足す。
/// @param[in] planeUse 資源の面と、このパスが求める使い方。
/// @param[in] lifetime 資源の寿命と置き場所。
/// @param[in] queue その使い方で面を触るキュー。
/// @param[in,out] cursor その面の今の使い方。
/// @param[in,out] out このパスの直前に出すバリアの並び。
void AppendUse(const PlaneUse& planeUse, const RenderGraphResourceLifetime& lifetime, GraphQueue queue, PlaneCursor& cursor,
    std::vector<RenderGraphBarrier>& out)
{
    const uint32_t resource = planeUse.resource;
    const GraphResourcePlane plane = planeUse.plane;
    // ヒープへ置いた資源は、面を最初に使うパスの直前で領域を前の持ち主から引き継ぐ (aliasing)。中身は未定義になる。
    // 面ごとに別の資源としてヒープへ置いているので、引き継ぎも面ごと (深度の面を後のパスで初めて使うなら、そのパスの直前)。
    if (!cursor.touched) {
        cursor.touched = true;
        if (ActivatesOnFirstUse(lifetime)) {
            out.push_back({GraphBarrierKind::ALIASING, resource, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED, plane});
            cursor.current = GraphResourceUse::UNDEFINED;
        }
    }

    // 読み → 読み、描画先 → 描画先のように使い方が同じなら、切り替えは要らない。
    // UAV → UAV の書き込みの順序づけは、Dispatch ごとに描画器が出す UAV バリアが受け持つ。
    const GraphResourceUse before = cursor.current;
    const GraphResourceUse use = planeUse.use;
    if (KeepsUse(cursor, use, queue)) {
        return;
    }
    out.push_back({GraphBarrierKind::TRANSITION, resource, before, use, plane, queue});
    // 領域を引き継いだ直後の描画先・深度は、中身を捨てて初期化してから描く (圧縮の情報が前の持ち主のままだと壊れた絵になる)。
    if (before == GraphResourceUse::UNDEFINED && use == GraphResourceUse::RENDER_TARGET) {
        out.push_back({GraphBarrierKind::DISCARD, resource, use, use, plane});
    }
    cursor.current = use;
    cursor.queue = queue;
}

/// @brief グラフの最後に、外とやり取りする資源の面を外の状態へ返すバリアを並べる。
/// @param[in] lifetimes 寿命と置き場所。
/// @param[in] heaps ヒープの計画。共有ヒープの資源は寿命が終わるので返さない。
/// @param[in] cursors 最後のパスが残した面ごとの使い方。
/// @param[in] accelerationPending 構築したまま、読む前の同期を出していない加速構造があるか。
std::vector<RenderGraphBarrier> MakeExitBarriers(const std::vector<RenderGraphResourceLifetime>& lifetimes,
    const std::vector<RenderGraphHeapLayout>& heaps, const PlaneCursors& cursors, bool accelerationPending)
{
    std::vector<RenderGraphBarrier> exit;
    for (uint32_t resource = 0; resource < lifetimes.size(); ++resource) {
        const RenderGraphResourceLifetime& lifetime = lifetimes[resource];
        // 共有ヒープの資源は、次に使う資源 (同じビューの後の資源・別のビュー) が領域を引き継ぐので、外へは返さない。
        const bool sharedHeap = lifetime.heapIndex >= 0 && heaps[static_cast<size_t>(lifetime.heapIndex)].shared;
        if (sharedHeap) {
            continue;
        }
        for (const GraphResourcePlane plane : ALL_PLANES) {
            const PlaneCursor& cursor = cursors[resource][PlaneIndex(plane)];
            if (cursor.touched && cursor.current != GraphResourceUse::EXTERNAL) {
                exit.push_back({GraphBarrierKind::TRANSITION, resource, cursor.current, GraphResourceUse::EXTERNAL, plane});
            }
        }
    }
    // 読むパスが無いまま構築を終えた加速構造は、次のビュー・次のフレームの読みに備えて最後に同期する。
    if (accelerationPending) {
        exit.push_back({GraphBarrierKind::AS_SYNC, RenderGraphBarrier::NO_RESOURCE, GraphResourceUse::EXTERNAL, GraphResourceUse::EXTERNAL});
    }
    return exit;
}

/// @brief 資源を指さないバリア (加速構造の同期・キューの受け渡し) を 1 本作る。
/// @param[in] kind 種類。
/// @param[in] queue QUEUE_* が受け渡す相手のキュー。
RenderGraphBarrier UnboundBarrier(GraphBarrierKind kind, GraphQueue queue = GraphQueue::GRAPHICS)
{
    return {kind, RenderGraphBarrier::NO_RESOURCE, GraphResourceUse::EXTERNAL, GraphResourceUse::EXTERNAL,
        GraphResourcePlane::COLOR, queue};
}

/// @brief 実行順にパスをたどりながら、各パスの直前に出すバリアの並びを作る。面ごとの今の使い方と、加速構造の同期待ちを持ち回る。
/// @note キューの受け渡しは «描画キューが本線» の形で並べる。区間へ渡す面は描画キューの側で区間の最初の使い方へ切り替えてから渡し、区間から戻った面は描画キューの側で次の使い方へ切り替える。
/// @note 描画キューはどの使い方へも切り替えられるが、コンピュートキューは描画先・深度・ピクセルシェーダーの読み取りを扱えないため。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#command-queue-layout-compatibility D3D12 Enhanced Barriers: Command Queue Layout Compatibility
class BarrierSequence {
public:
    /// @param[in] declaration 申告を読む宣言。
    /// @param[in] report 実行順・寿命・区間を読む計画。
    BarrierSequence(const RenderGraphDeclaration& declaration, const RenderGraphExecutionReport& report)
        : m_passes(declaration.Passes()), m_report(report), m_cursors(report.lifetimes.size())
    {
        for (uint32_t index = 0; index < report.lifetimes.size(); ++index) {
            m_indexOf.emplace(report.lifetimes[index].name, index);
        }
    }

    /// @brief 実行順の position のパスの直前に出す並びを out へ足す。
    /// @param[in] position 実行順の中の位置。
    /// @param[in,out] out そのパスの直前に出す並び。
    void AppendBeforePass(size_t position, std::vector<RenderGraphBarrier>& out)
    {
        // 前のパスまでで別のキューの区間が終わっていれば閉じ、このパスが区間と依存するなら完了を待つ。
        AppendQueueReturn(position, out);
        // ここから別のキューの区間が始まるなら、区間が触る面を描画キューの側で切り替えてから渡す。
        if (const RenderGraphQueueRun* run = RunBeginningAt(position)) {
            AppendHandOff(*run, out);
        }
        AppendPassUses(UsesAt(position), RunContaining(position), out);
    }

    /// @brief 最後のパスの後に出す並びを作る。残っている区間を閉じて待ち、外とやり取りする資源を外の状態へ返す。
    /// @param[in] heaps ヒープの計画。共有ヒープの資源は返さない。
    std::vector<RenderGraphBarrier> MakeExit(const std::vector<RenderGraphHeapLayout>& heaps)
    {
        std::vector<RenderGraphBarrier> exit;
        AppendQueueReturn(m_report.executionOrder.size(), exit);
        std::vector<RenderGraphBarrier> returns = MakeExitBarriers(m_report.lifetimes, heaps, m_cursors, m_accelerationPending);
        exit.insert(exit.end(), returns.begin(), returns.end());
        return exit;
    }

private:
    /// @return 実行順の position のパスの申告を、面ごとの使い方へまとめたもの。
    PassUses UsesAt(size_t position) const
    {
        return CollectPassUses(m_passes[m_report.executionOrder[position]], m_indexOf, m_report.lifetimes);
    }

    /// @return position から始まる区間。無ければ nullptr。
    const RenderGraphQueueRun* RunBeginningAt(size_t position) const
    {
        const auto& runs = m_report.queueRuns;
        const auto found = std::find_if(runs.begin(), runs.end(), [position](const RenderGraphQueueRun& run) { return run.firstPass == position; });
        return found != runs.end() ? &*found : nullptr;
    }

    /// @return position のパスを含む区間。描画キューのパスなら nullptr。
    const RenderGraphQueueRun* RunContaining(size_t position) const
    {
        const auto& runs = m_report.queueRuns;
        const auto found = std::find_if(runs.begin(), runs.end(),
            [position](const RenderGraphQueueRun& run) { return run.firstPass <= position && position <= run.lastPass; });
        return found != runs.end() ? &*found : nullptr;
    }

    /// @brief 面をどのキューの使い方として切り替えるか。区間が書く面は区間のキューだけが触るので区間のキュー、それ以外は描画キュー。
    /// @note 区間が読むだけの面は、重なって走る描画キューのパスも読んでよい。両方のキューが読める状態 (ピクセルとそれ以外の読み取り) のまま切り替えない。
    /// @param[in] planeUse 面と使い方。
    /// @param[in] run 面を触るパスを含む区間。描画キューのパスなら nullptr。
    GraphQueue QueueOfUse(const PlaneUse& planeUse, const RenderGraphQueueRun* run) const
    {
        if (run == nullptr) {
            return GraphQueue::GRAPHICS;
        }
        const std::pair<uint32_t, GraphResourcePlane> key{planeUse.resource, planeUse.plane};
        const bool written = std::find(m_runWrittenPlanes.begin(), m_runWrittenPlanes.end(), key) != m_runWrittenPlanes.end();
        return written ? run->queue : GraphQueue::GRAPHICS;
    }

    /// @brief position の直前で、終わった区間を閉じ (QUEUE_END)、完了を待つ区間があれば 1 回だけ待つ (QUEUE_WAIT)。
    void AppendQueueReturn(size_t position, std::vector<RenderGraphBarrier>& out) const
    {
        for (const RenderGraphQueueRun& run : m_report.queueRuns) {
            if (run.lastPass + 1 == position) {
                out.push_back(UnboundBarrier(GraphBarrierKind::QUEUE_END, run.queue));
            }
        }
        // 同じ位置で待つ区間がいくつあっても、キューの中は投入順に終わるので、最後の区間のフェンスを 1 回待てば足りる。
        const auto waiting = std::find_if(m_report.queueRuns.rbegin(), m_report.queueRuns.rend(),
            [position](const RenderGraphQueueRun& run) { return run.waitPass == position; });
        if (waiting != m_report.queueRuns.rend()) {
            out.push_back(UnboundBarrier(GraphBarrierKind::QUEUE_WAIT, waiting->queue));
        }
    }

    /// @brief 区間が触る面を、区間の中で最初に使う使い方へ描画キューの側で切り替え、区間のキューへ受け渡す (QUEUE_BEGIN)。
    /// @note 一時資源の領域の引き継ぎ (aliasing と初期化) もここで描画キューが行う。区間の中のパスの直前には、区間の中で使い方が変わる面だけが残る。
    void AppendHandOff(const RenderGraphQueueRun& run, std::vector<RenderGraphBarrier>& out)
    {
        // 区間の最初のパスが前に構築した加速構造を読むなら、受け渡す前に構築の完了を待つ。
        if (UsesAt(run.firstPass).readsAcceleration && m_accelerationPending) {
            out.push_back(UnboundBarrier(GraphBarrierKind::AS_SYNC));
            m_accelerationPending = false;
        }
        // 区間の中で書く面を先に集める。書く面は区間のキューだけが触るので、区間のキューの使い方として切り替える。
        m_runWrittenPlanes.clear();
        for (size_t position = run.firstPass; position <= run.lastPass; ++position) {
            for (const PlaneUse& planeUse : UsesAt(position).planes) {
                if (planeUse.use != GraphResourceUse::SHADER_READ) {
                    m_runWrittenPlanes.emplace_back(planeUse.resource, planeUse.plane);
                }
            }
        }
        // 区間の中で最初に使う使い方へ、描画キューの側で切り替える (同じ面は 1 度だけ)。
        std::vector<std::pair<uint32_t, GraphResourcePlane>> handedOff;
        for (size_t position = run.firstPass; position <= run.lastPass; ++position) {
            for (const PlaneUse& planeUse : UsesAt(position).planes) {
                const std::pair<uint32_t, GraphResourcePlane> key{planeUse.resource, planeUse.plane};
                if (std::find(handedOff.begin(), handedOff.end(), key) != handedOff.end()) {
                    continue;
                }
                handedOff.push_back(key);
                AppendUse(planeUse, m_report.lifetimes[planeUse.resource], QueueOfUse(planeUse, &run), Cursor(planeUse), out);
            }
        }
        out.push_back(UnboundBarrier(GraphBarrierKind::QUEUE_BEGIN, run.queue));
    }

    /// @brief パス 1 つの使い方の切り替えと加速構造の同期を足す。
    /// @param[in] uses パスの面ごとの使い方。
    /// @param[in] run パスを含む区間。描画キューのパスなら nullptr。
    /// @param[in,out] out パスの直前に出す並び。
    void AppendPassUses(const PassUses& uses, const RenderGraphQueueRun* run, std::vector<RenderGraphBarrier>& out)
    {
        // 前のパスが構築した加速構造を読むなら、構築の完了を 1 本の同期で待つ (何本構築しても 1 本)。
        if (uses.readsAcceleration && m_accelerationPending) {
            out.push_back(UnboundBarrier(GraphBarrierKind::AS_SYNC));
            m_accelerationPending = false;
        }
        for (const PlaneUse& planeUse : uses.planes) {
            AppendUse(planeUse, m_report.lifetimes[planeUse.resource], QueueOfUse(planeUse, run), Cursor(planeUse), out);
        }
        m_accelerationPending = m_accelerationPending || uses.writesAcceleration;
    }

    /// @return 面の今の使い方。
    PlaneCursor& Cursor(const PlaneUse& planeUse) { return m_cursors[planeUse.resource][PlaneIndex(planeUse.plane)]; }

    const std::vector<RenderGraphPass>& m_passes; ///< 登録したパス。
    const RenderGraphExecutionReport& m_report; ///< 実行順・寿命・区間を読む計画。
    std::unordered_map<std::string_view, uint32_t> m_indexOf; ///< 資源名 → lifetimes の添字。
    PlaneCursors m_cursors; ///< 資源の添字 → 面ごとの今の使い方。最初はどの面もグラフの外の状態 (EXTERNAL)。
    std::vector<std::pair<uint32_t, GraphResourcePlane>> m_runWrittenPlanes; ///< 今たどっている区間の中で書く面 (資源の添字と面)。区間が始まるたびに集め直す。
    bool m_accelerationPending = false; ///< 構築したまま、読む前の同期を出していない加速構造があるか。
};

} // namespace

void RenderGraphPlanner::PlanBarriers(const RenderGraphDeclaration& declaration, RenderGraphExecutionReport& report)
{
    // 実行順と寿命が決まったあとに、各パスの直前に出すバリアの並びを申告から求める。
    // 描画先とテクスチャは面ごとに「前のパスが残した使い方 → このパスの使い方」の切り替えを、加速構造は構築と読みの間の同期を、
    // 別のキューの区間は受け渡し (QUEUE_BEGIN)・区間の終わり (QUEUE_END)・描画キューの待ち (QUEUE_WAIT) を並べる。
    // ヒープへ置いた資源は面の最初の使用で UNDEFINED から始め直す。
    BarrierSequence sequence(declaration, report);
    report.passBarriers.assign(declaration.Passes().size(), {});
    for (size_t position = 0; position < report.executionOrder.size(); ++position) {
        sequence.AppendBeforePass(position, report.passBarriers[report.executionOrder[position]]);
    }
    report.exitBarriers = sequence.MakeExit(report.heaps);
}

} // namespace fbzz::renderer
