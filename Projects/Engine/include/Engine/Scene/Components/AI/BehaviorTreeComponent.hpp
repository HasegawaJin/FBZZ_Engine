/// @file    BehaviorTreeComponent.hpp
/// @brief   エージェント 1 体に Behavior Tree を持たせるコンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note 木の構造は共有・不変なので `shared_ptr<const BehaviorTreeRuntime>` でパス単位に共有し、
/// @note 本体は実行状態 (どのノードが Running か、Blackboard の中身) だけを持つ。
#pragma once
#include <Engine/AI/BehaviorTreeEvaluator.hpp>
#include <Engine/AI/BehaviorTreeRuntime.hpp>
#include <Engine/AI/Blackboard.hpp>
#include <Engine/Reflection/Reflection.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::scene {

/// @brief ビヘイビアツリーを評価して AI を動かすコンポーネント。評価の間引き・遠景の評価頻度・実行時状態を持つ。
struct BehaviorTreeComponent {
    /// @name 永続化されるフィールド (Reflect に載せる)
    /// @{
    std::string treePath;              ///< @note 参照パスの例は `Assets/AI/Guard.behaviortree`。
    bool  enabled     = true; ///< このコンポーネントを評価するか。
    /// @note 評価間隔 [s]。0 で毎フレーム。
    ///
    /// @note 既定 0.1 秒。人間の反応速度 (~200ms) に対し知覚上問題ない間引き。位相は個体ごとにずらす。
    float tickRate    = 0.1f;
    float farTickDistance = 0.0f; ///< すべての有効カメラからこの距離 [m] より遠い場合に適用する。0 で無効。
    float farTickRate = 0.5f; ///< 遠景での最小評価間隔 [s]。知覚・Blackboard の変更による wake は優先する。
    bool  startPaused = false; ///< true なら開始時に評価を止めておく。
    /// @}

    /// @name ランタイム状態 (Reflect に載せない)
    /// @{
    /// @note Reflect に載せると実行状態がシーンファイルへ書き出されてしまうため除外する
    /// @note (VFXGraphComponent が runtimeNodes を Reflect しないのと同じ流儀)。
    std::shared_ptr<const ai::BehaviorTreeRuntime> runtime; ///< 読み込んだツリーの実行用データ。ロード済みのツリーを共有する。
    std::string          loadedTreePath; ///< runtime を読み込んだときのツリーのパス。treePath と違えば読み直す。
    ai::Blackboard       blackboard; ///< 実行中の変数の値。
    ai::BTInstanceState  state; ///< ツリーの実行中の状態。
    float                tickTimer        = 0.0f; ///< 次の評価までの残り時間 [s]。
    float                tickElapsed      = 0.0f; ///< 前回の評価からの経過時間 [s]。
    bool                 evaluationRequested = false; ///< 次の更新で評価するよう要求されたか。
    bool                 patrolRequested = false; ///< 次の更新で巡回の再計算が要求されたか。
    std::uint64_t        evaluatedRevision = 0; ///< 最後に評価したときの Blackboard の版。変化があれば前倒しで評価する。
    float                elapsedTime      = 0.0f; ///< Blackboard の時間条件の基準
    bool                 initialized      = false; ///< ツリーが読み込み済みで実行できるか。
    bool                 reloadRequested  = false; ///< 次の更新でツリーを読み直すよう要求されたか。
    bool                 restartRequested = false; ///< 次の更新でツリーを最初からやり直すよう要求されたか。
    ai::BTStatus         lastRootStatus   = ai::BTStatus::Failure; ///< 前回の評価でルートが返した状態。
    std::uint32_t        tickCount        = 0; ///< これまでの評価回数。

    /// @note エディタの実行中ハイライト用。nodes と同サイズ。
    /// @note 0 = 未評価 / 1 = Success / 2 = Failure / 3 = Running
    std::vector<std::uint8_t> lastNodeStatus;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Behavior Tree"; }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);

        r.BeginField("treePath", "Tree");
        r.SetFileExtensions(".behaviortree");
        r.Field("treePath", treePath);
        r.EndField();

        r.BeginField("tickRate", "Tick Rate");
        r.FloatRange("tickRate", tickRate, 0.0f, 1.0f);
        r.Tooltip("Evaluation interval [s]. 0 evaluates every frame.\n"
                  "Phases are staggered per instance, so evaluation does not pile up even when many spawn at once.");
        r.EndField();

        r.FloatRange("farTickDistance", farTickDistance, 0.0f, 10000.0f);
        r.FloatRange("farTickRate", farTickRate, 0.0f, 10.0f);
        r.Field("startPaused", startPaused);
    }

    /// @note 木を最初から評価し直す (Blackboard は保持する)。
    void Restart() { restartRequested = true; }

    /// @brief ルートの直近の状態が実行中か返す。
    [[nodiscard]] bool IsRunning() const { return lastRootStatus == ai::BTStatus::Running; }
    /// @}
};

}
