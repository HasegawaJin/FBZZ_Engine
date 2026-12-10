/// @file    RenderGraph.hpp
/// @brief   描画パスのグラフ。宣言・計画・実行・ブラックボードの 4 つのクラスを持ち、計画と実行の手順をつなぐ最小の型。
/// @author  Hasegawa Jin
/// @date    2026-05-26
/// @note 4 つの役割は別のクラス・ヘッダーにある。呼び出し側は必要な相手を直接使う。
/// @note   宣言           RenderGraphDeclaration (パス・出力・資源の登録。パス側の申告は PassBuilder)
/// @note   計画           RenderGraphPlanner     (依存解析・カリング・実行順・資源寿命・検査・計画の文字列化)
/// @note   実行           RenderGraphExecutor    (実行順でのパス呼び出しと計測。資源の束縛は PassResources)
/// @note   ブラックボード RenderBlackboard       (パス間の小さな値の保持)
/// @note このクラスが持つ手順は、計画結果 (RenderGraphExecutionReport) の保持と、Plan 済みを保証して実行する Execute だけ。
/// @note 実行順は «申告された依存» から導く。登録順は 2 つの役目しか持たない (詳細は RenderGraphPlanner.hpp)。
#pragma once

#include <Core/Util/FunctionRef.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphExecutor.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <functional>
#include <string>

namespace fbzz::renderer {

class RenderGraph {
public:
    /// @brief 宣言 (パス・出力・資源) と前回の計画結果を捨てる。ブラックボード・フック・方針は残す。
    FBZZ_GRAPHICS_API void Clear();

    /// @brief 依存が満たせて実行順が決まるかだけを検査する。
    [[nodiscard]] bool Validate() const { return m_planner.Validate(m_declaration); }

    /// @note Plan: パス実行なしで依存解決・カリング・ライフタイム解析だけを行う。
    /// @note TransientRTPool が Execute() より前にリソース割り当てを確定できるよう、何が実行され
    /// @note       どのリソースがどのパス間で生きているかを事前に知る必要がある。Plan() → プール再構築
    /// @note       → Execute() の 2 フェーズにすることで、Execute 時にはトランジェント RT が確保済みになる。
    [[nodiscard]] bool Plan() { return m_planner.Plan(m_declaration, m_report); }

    /// @note Execute: Plan() 済みの実行順でパスコールバックを呼ぶ。
    /// @note Plan() が未呼び出しの場合は内部で Plan() を実行してから進む。
    /// @note executePass は呼び出しの間だけ借りる (util::FunctionRef)。毎フレーム作るラムダでも確保が起きない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Execute(const util::FunctionRef<void(size_t)>& executePass = {});

    /// @brief 直前の Plan の結果を «差分の取れる» テキストにする (RenderGraphPlanner::Describe)。
    [[nodiscard]] std::string DescribeLastPlan() const { return m_planner.Describe(m_declaration, m_report); }

    /// @brief 直近の計画と実行の結果。
    [[nodiscard]] const RenderGraphExecutionReport& GetLastReport() const { return m_report; }

    /// @brief パス・出力・資源の宣言。
    [[nodiscard]] RenderGraphDeclaration& Declaration() { return m_declaration; }
    [[nodiscard]] const RenderGraphDeclaration& Declaration() const { return m_declaration; }

    /// @brief 計画の解析器。方針とデバッグフックを持つ。
    [[nodiscard]] RenderGraphPlanner& Planner() { return m_planner; }
    [[nodiscard]] const RenderGraphPlanner& Planner() const { return m_planner; }

    /// @brief 実行器。計測フックを持つ。
    [[nodiscard]] RenderGraphExecutor& Executor() { return m_executor; }
    [[nodiscard]] const RenderGraphExecutor& Executor() const { return m_executor; }

    /// @brief パス間の値のブラックボード。Clear() では空にならない (持ち主が BeginBuild で空にする)。
    [[nodiscard]] RenderBlackboard& Blackboard() { return m_blackboard; }
    [[nodiscard]] const RenderBlackboard& Blackboard() const { return m_blackboard; }

private:
    RenderGraphDeclaration m_declaration; ///< 登録したパス・出力・資源の宣言。
    RenderGraphPlanner m_planner; ///< 宣言から実行計画を作る解析器。
    RenderGraphExecutor m_executor; ///< 実行順でパスを呼ぶ実行器。
    RenderBlackboard m_blackboard; ///< パス間で受け渡す値の保持。
    RenderGraphExecutionReport m_report; ///< 直近の依存解決とパス実行の結果。
};

} // namespace fbzz::renderer
