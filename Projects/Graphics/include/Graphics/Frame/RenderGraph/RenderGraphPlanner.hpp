/// @file    RenderGraphPlanner.hpp
/// @brief   グラフの計画: 依存解析・不要パスの除外・実行順の決定・資源寿命とヒープ配置の解析・検査・計画の文字列化。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実行順は «申告された依存» から導く。登録順は 2 つの役目しか持たない。
/// @note   1. 同じリソースへ複数のパスが書くときの世代の順序 (Sky は Geometry の上に描く)
/// @note   2. 依存が何も言っていないときのタイブレーク (RenderGraphScheduleMode::RegistrationOrder)
/// @note どちらも «意図» であって偶然ではないので、そこだけは登録順に従う。それ以外の順序は
/// @note 依存が決めるため、生産者を消費者より後ろに登録しても正しく並ぶ。
/// @note パスは実行しない (RenderGraphExecutor の仕事)。宣言 (RenderGraphDeclaration) を読むだけで、書き換えない。
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 宣言から実行計画 (実行順・除外・資源寿命) を作る。
class RenderGraphPlanner {
public:
    /// @brief 実行計画を作れない理由を受け取るデバッグフック。
    using DebugLogFn = std::function<void(const char*)>;

    /// @brief 実行順の決め方を切り替える。次の Plan から効く。
    /// @param[in] mode 実行順の方針。
    void SetScheduleMode(RenderGraphScheduleMode mode) { m_mode = mode; }

    /// @brief 現在の実行順の方針。
    [[nodiscard]] RenderGraphScheduleMode GetScheduleMode() const { return m_mode; }

    /// @brief 資源が置く大きさ・位置の単位・ヒープの種類を答える関数を設定する。次の Plan から効く。
    /// @param[in] fn 資源の形から答える関数。空なら GPU を使わない見積もり (EstimateAllocation) に戻る。
    /// @note 実デバイスのテクスチャは GetResourceAllocationInfo の結果でなければ置けないため、描画器が問い合わせる関数を渡す。
    void SetAllocationFn(RenderGraphAllocationFn fn) { m_allocation = std::move(fn); }

    /// @brief 描画キュー以外のキュー (非同期コンピュート) を使えるかを設定する。次の Plan から効く。
    /// @param[in] available コンピュートキューがあり、設定 (asyncCompute) で使うと決めたなら true。
    /// @note 組み立てで 1 回だけ能力と設定から決めて渡す。false なら、ASYNC_COMPUTE を望んだパスもすべて描画キューで走り、計画は望まなかったときと同じになる。
    void SetAsyncComputeQueue(bool available) { m_asyncComputeQueue = available; }

    /// @brief 描画キュー以外のキューを使える設定か。
    [[nodiscard]] bool GetAsyncComputeQueue() const { return m_asyncComputeQueue; }

    /// @brief Plan 失敗時にどのリソース依存が壊れているかを報告するフックを設定する。
    /// @param[in] fn 診断文字列を受け取る関数。空なら報告しない。
    void SetDebugLogHook(DebugLogFn fn) { m_debugLog = std::move(fn); }

    /// @brief 実行順だけを求め、計画が成り立つかを返す (除外と寿命は残さない)。
    /// @param[in] declaration 解析する宣言。
    /// @return 依存が満たせれば true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Validate(const RenderGraphDeclaration& declaration) const;

    /// @brief パスを実行せずに、依存解決・カリング・ライフタイム解析を行う。
    /// @param[in] declaration 解析する宣言。
    /// @param[out] report 実行順・除外・寿命を書く。先に空へ戻す。失敗時は途中までの結果 (除外) が残る。
    /// @return 計画が成り立てば true。出力の書き手が居ない・生きるパスの読みに書き手が居ない・依存が循環する場合は false。
    /// @note TransientRTPool が Execute より前に資源割り当てを確定できるよう、何が実行されどの資源がどのパス間で生きているかを事前に知る必要がある。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Plan(const RenderGraphDeclaration& declaration,
                                              RenderGraphExecutionReport& report) const;

    /// @brief 計画の結果を «差分の取れる» テキストにする。
    /// @param[in] declaration 計画の元になった宣言 (パス名の解決に使う)。
    /// @param[in] report Plan の結果。
    /// @return policy・実行順・除外・資源寿命の各行。計測値は入れない (毎フレーム変わり差分が意味を失う)。
    /// @note 実行順やヒープ配置が変わったことは絵を見ても分からない。パスを作り替える改修で «絵は同じだが順序が変わった» を捕まえる手掛かり。
    [[nodiscard]] FBZZ_GRAPHICS_API std::string Describe(const RenderGraphDeclaration& declaration,
                                                         const RenderGraphExecutionReport& report) const;

    /// @brief 形式の表示名。
    [[nodiscard]] FBZZ_GRAPHICS_API static const char* DescribeFormat(Format format);

    /// @brief 資源種別の表示名。
    [[nodiscard]] FBZZ_GRAPHICS_API static const char* DescribeKind(RenderGraphResourceKind kind);

private:
    /// @brief パス 1 つの申告を、読み・書き・任意読みへ分けたもの。
    struct PassInfo {
        std::vector<std::string> reads; ///< 読む資源名 (Read と ReadWrite)。
        std::vector<std::string> writes; ///< 書く資源名 (Write と ReadWrite)。
        std::unordered_set<std::string> optionalReads; ///< 書き手が無くてもよい読み。ブラックボードの任意読みが入る。
    };

    [[nodiscard]] static std::vector<PassInfo> BuildPassInfos(const std::vector<RenderGraphPass>& passes);

    /// @note 依存グラフを «登録順から独立に» 組み、実行順を導く。
    /// @note 同じリソースへ複数のパスが書く場合、その «世代» の順序だけは登録順が決める。
    /// @note これは事故ではなく仕様そのもの (Sky は Geometry の上に描く) なので動かさない。
    /// @note 動かせるのは «世代が競合しないパス同士» の相対順序で、そこはスケジューラーが決める。
    [[nodiscard]] bool BuildExecutionOrder(const RenderGraphDeclaration& declaration,
                                           std::vector<size_t>* culledPasses,
                                           std::vector<size_t>* outOrder) const;

    /// @brief 書き手と読み手の結び付け (依存解析の中間結果)。
    struct ReadBinding {
        std::unordered_map<std::string, std::vector<size_t>> writersOf; ///< 資源名 → 書くパスを登録順に並べたもの (添字 + 1 が世代)。
        std::vector<std::vector<size_t>> rawDeps; ///< パス → 読むデータを作った書き手 (先に実行すべきパス)。
        std::unordered_map<std::string, std::vector<std::vector<size_t>>> readersOfGeneration; ///< 資源名 → 世代ごとの読み手 (世代 0 はフレーム開始時の中身)。
        std::vector<std::pair<size_t, std::string>> unresolvedReads; ///< 書き手が居ない読み (パス, 資源名)。生きたパスのものだけ失敗にする。
    };

    /// @brief 生きたパスの辺 (先 → 後) と、各パスが待つ依存元の数。
    struct ScheduleGraph {
        std::vector<std::vector<size_t>> edges; ///< パス → その後に実行できるようになるパス (登録順に整列済み)。
        std::vector<size_t> indegree; ///< パス → まだ終わっていない依存元の数。
    };

    /// @brief MinimizeLifetimes が使う、資源の残り使用回数と生存状態の帳簿。
    struct LifetimeBook {
        std::unordered_map<std::string, size_t> remainingUses; ///< 資源名 → 残りの使用パス数。0 で解放。
        std::vector<std::vector<std::string>> touches; ///< パス → 触る資源名 (ブラックボードを除く、整列済み)。
        std::unordered_set<std::string> aliveResources; ///< 確保済みで未解放の資源名。
    };

    [[nodiscard]] static ReadBinding BindReads(const RenderGraphDeclaration& declaration, const std::vector<PassInfo>& infos);
    [[nodiscard]] bool MarkLivePasses(const RenderGraphDeclaration& declaration, const ReadBinding& binding, std::vector<bool>& live) const;
    [[nodiscard]] bool CheckUnresolvedReads(const std::vector<RenderGraphPass>& passes, const ReadBinding& binding, const std::vector<bool>& live) const;
    [[nodiscard]] static ScheduleGraph BuildScheduleGraph(const ReadBinding& binding, const std::vector<bool>& live);
    [[nodiscard]] static LifetimeBook BuildLifetimeBook(const std::vector<PassInfo>& infos, const std::vector<bool>& live);
    /// @brief 実行できるパス (ready) から次に並べるパスを選び、ready の添字を返す。
    /// @param[in] ready 依存元がすべて並んだパス。
    /// @param[in] leaders 先に並べたいパス (別のキューのパス) の印 (MarkQueueLeaders)。印のあるパスが ready にあれば、その中から選ぶ。
    /// @param[in,out] book MinimizeLifetimes の帳簿。
    [[nodiscard]] size_t PickReadyIndex(const std::vector<size_t>& ready, const std::vector<bool>& leaders, LifetimeBook& book) const;
    [[nodiscard]] bool OrderPasses(const std::vector<PassInfo>& infos, const std::vector<bool>& live, const std::vector<bool>& leaders,
                                   ScheduleGraph& graph, std::vector<size_t>* outOrder) const;
    /// @brief 描画キュー以外で走るパスに印を付ける (RenderGraphQueues.cpp)。
    /// @param[in] declaration 望むキューを読む宣言。
    /// @param[in] live パスが生きているか。
    /// @return パスの添字 → 実行できるようになりしだい先に並べるか。描画キュー以外を使えなければすべて false (実行順は変わらない)。
    /// @note 別のキューへ渡すパスを早く出すほど、依存の無い描画キューのパスと重なる時間が延びる。描画キューのパスは今までどおり登録順の若いものから並べる。
    [[nodiscard]] std::vector<bool> MarkQueueLeaders(const RenderGraphDeclaration& declaration, const std::vector<bool>& live) const;

    /// @note ブラックボードのキーは資源名 "bb:<キー名>" で依存解析へ載る。GPU 資源ではないので寿命解析からは外す。
    [[nodiscard]] static bool IsBlackboardName(const std::string& name);

    /// @brief 各パスを走らせるキュー (passQueues) と、描画キュー以外で走る区間とその完了を待つ位置 (queueRuns) を決める (RenderGraphQueues.cpp)。
    /// @param[in] declaration 望むキューと申告を読む宣言。
    /// @param[in,out] report executionOrder を読み、passQueues と queueRuns を書く。
    void PlanQueues(const RenderGraphDeclaration& declaration, RenderGraphExecutionReport& report) const;
    /// @brief パスが望むキューを、能力と申告から実際に使うキューへ落とす。
    [[nodiscard]] GraphQueue ResolveQueue(const RenderGraphDeclaration& declaration, const RenderGraphPass& pass) const;

    /// @note 寿命の解析 (CollectLifetimes)、キューの重なりの反映 (ExtendLifetimesOverQueueRuns)、ヒープ上の置き場所の決定 (PlaceLifetimes) を続けて行う。
    [[nodiscard]] std::vector<RenderGraphResourceLifetime> AnalyzeLifetimes(
        const RenderGraphDeclaration& declaration, const std::vector<size_t>& order,
        const std::vector<RenderGraphQueueRun>& queueRuns, std::vector<RenderGraphHeapLayout>& heaps) const;
    [[nodiscard]] static std::vector<RenderGraphResourceLifetime> CollectLifetimes(
        const RenderGraphDeclaration& declaration, const std::vector<size_t>& order);
    /// @brief 別のキューの区間が触る資源を、描画キューが区間の完了を待つ位置まで生きているものとして寿命を延ばす (RenderGraphQueues.cpp)。
    /// @param[in] declaration 申告を読む宣言。
    /// @param[in] order 実行順。
    /// @param[in] queueRuns 区間とその完了を待つ位置。
    /// @param[in,out] lifetimes 延ばす寿命の一覧。
    /// @note 区間の資源は、重なって走る描画キューのパスの資源と同じ領域へ置いてはならない。延ばした寿命で詰めれば、重なる間は領域を共有しない。
    static void ExtendLifetimesOverQueueRuns(const RenderGraphDeclaration& declaration, const std::vector<size_t>& order,
        const std::vector<RenderGraphQueueRun>& queueRuns, std::vector<RenderGraphResourceLifetime>& lifetimes);

    /// @note 置く資源の大きさを問い合わせ、寿命が重ならない資源どうしが領域を共有するよう位置を決める (RenderGraphPacking.hpp)。
    void PlaceLifetimes(std::vector<RenderGraphResourceLifetime>& lifetimes, std::vector<RenderGraphHeapLayout>& heaps) const;
    /// @brief 実行順・寿命・置き場所から、パスごとに出すバリアの並び (passBarriers) と最後に出すバリア (exitBarriers) を求める (RenderGraphBarriers.cpp)。
    /// @param[in] declaration 申告を読む宣言。
    /// @param[in,out] report executionOrder・lifetimes・heaps を読み、passBarriers と exitBarriers を書く。
    static void PlanBarriers(const RenderGraphDeclaration& declaration, RenderGraphExecutionReport& report);

    RenderGraphAllocationFn m_allocation; ///< 資源の置く大きさの問い合わせ。空なら EstimateAllocation の見積もり。
    DebugLogFn m_debugLog; ///< 実行計画を作れない場合に診断を受け取るフック。
    RenderGraphScheduleMode m_mode = RenderGraphScheduleMode::RegistrationOrder; ///< 依存条件を満たす候補から次のパスを選ぶ方針。
    bool m_asyncComputeQueue = false; ///< 描画キュー以外のキュー (非同期コンピュート) を使えるか。
};

} // namespace fbzz::renderer
