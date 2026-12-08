/// @file    BehaviorTreeRuntime.hpp
/// @brief   コンパイル済みの木 (共有・不変)。
/// @author  Hasegawa Jin
/// @date    2026-08-12

/// @note 走査中に触るのは type/子の範囲だけで、パラメータは実行時にしか要らないため2本の並列配列に分ける。8 バイトの BTNode だけを DFS pre-order で並べると走査順とメモリ順が一致しプリフェッチが効く。重いパラメータ構造体を混ぜると1ノードが数百バイトになりキャッシュラインを食い潰す。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/AI/BehaviorTreeAsset.hpp>
#include <Engine/AI/BehaviorTreeTypes.hpp>
#include <Engine/AI/Blackboard.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::ai {

/// @brief 走査時に触る最小限。8 バイト。
struct BTNode {
    BTNodeType     type       = BTNodeType::Sequence;  ///< @note 16 ビットの符号なし整数。
    std::uint16_t  firstChild = 0; ///< 最初の直接の子。次の兄弟は subtreeEnd[child]。
    std::uint16_t  childCount = 0; ///< 直接の子の数。
    std::uint16_t  paramIndex = 0; ///< params[] への添字
};

/// @brief ノードが実行されるときだけ引くパラメータ。BTNodeDef からキー解決済み。
struct BTNodeParams {
    AbortMode      abortMode = AbortMode::None; ///< 条件の中断モード。
    BlackboardKey  key       = kInvalidBlackboardKey; ///< keyName の解決結果
    BlackboardKey  moveKey   = kInvalidBlackboardKey; ///< moveTargetKey の解決結果
    BTCompareOp    compareOp = BTCompareOp::Equal; ///< 比較演算子。
    BlackboardType valueType = BlackboardType::Bool; ///< 比較する値の型。
    BTParallelPolicy successPolicy = BTParallelPolicy::RequireAll; ///< Parallel の成功条件。

    int   repeatCount        = 0; ///< 繰り返し回数。0 は無限。
    bool  repeatUntilFailure = false; ///< true なら子が失敗するまで繰り返す。
    float duration           = 1.0f; ///< 待機や制限時間 [s]。
    float durationRandom     = 0.0f; ///< duration に加えるランダム幅 [s]。
    float acceptanceRadius   = 0.5f; ///< 到着とみなす距離 [m]。
    bool  chaseEntity        = false; ///< true なら対象を追い続ける。
    float repathInterval     = 0.4f; ///< 経路を引き直す間隔 [s]。
    float range              = 5.0f; ///< 距離判定の範囲 [m]。
    float turnSpeedDeg       = 360.0f; ///< 注視の旋回速度 [deg/s]。
    float threshold01        = 0.3f; ///< 体力のしきい値 (0..1 の割合)。
    float withinSeconds      = 0.0f; ///< この秒数以内に書かれた値だけを有効とする [s]。0 は時間条件なし。
    float volume             = 1.0f; ///< 再生音量。
    bool  waitForAnimation   = false; ///< true ならアニメーション終了まで待つ。

    bool          valueBool    = false; ///< Bool の比較値。
    int           valueInt     = 0; ///< Int の比較値。
    float         valueFloat   = 0.0f; ///< Float の比較値。
    math::Vector3 valueVector3 = math::Vector3::ZERO; ///< Vector3 の比較値。
    std::string   valueString; ///< SetBlackboard(String) の値

    std::string   text; ///< animatorTrigger/soundPath/scriptMethod を別フィールドにすると未使用の std::string が残るため、種別ごとに1つしか使わない文字列をここへまとめる。

    std::vector<float> childWeights; ///< RandomSelector の子ごとの重み。

    int authoringId = 0; ///< エディタの実行中ハイライトを逆引きするための元 ID。
};

/// @brief observerAborts の中断候補。コンパイル時に事前計算する。
/// @note 木を DFS pre-order で並べると「index が小さいほど左=高優先度」が成立し、任意の部分木が [i, subtreeEnd[i]) という連続区間になる。これにより「Running 中のリーフが自分の配下か/自分より右か」の判定が2回の整数比較で済む。
struct BTAbortCandidate {
    std::uint16_t node = 0; ///< 中断を評価するノードの添字。
    AbortMode     mode = AbortMode::None; ///< 中断モード。

    std::uint16_t selfLo = 0; ///< 自分のサブツリー [selfLo, selfHi)
    std::uint16_t selfHi = 0; ///< 自分のサブツリーの終端 (含まない)。

    std::uint16_t lowLo = 0; ///< 自分より低優先度の領域 [lowLo, lowHi)
    std::uint16_t lowHi = 0; ///< 低優先度の領域の終端 (含まない)。
};

struct BehaviorTreeRuntime {
    std::string sourcePath; ///< コンパイル元のアセットのパス。

    std::vector<BTNode>       nodes; ///< DFS pre-order。nodes[0] がルート
    std::vector<BTNodeParams> params; ///< ノードの実行時パラメータ。BTNode::paramIndex で引く。

    std::vector<std::uint16_t> parent;      ///< @note 根の親を表す parent[0] には kInvalidNode を入れる。
    std::vector<std::uint16_t> subtreeEnd; ///< 部分木は [i, subtreeEnd[i])

    std::vector<BlackboardDef> blackboard; ///< ブラックボード定義。
    std::vector<std::string> keyNames; ///< ScriptAIProxy が文字列でキーを引くためだけの表。tick ループには乗らない。

    std::vector<BTAbortCandidate> abortCandidates; ///< node index 昇順 = 優先度の高い順。

    std::vector<int> authoringIdOf;   ///< @note ノードの配列添字 nodeIndex から BTNodeDef::id を引く。

    std::vector<std::string> compileWarnings; ///< コンパイル時に解決できなかった keyName など。保存は通っているが実行時に効かない。

    /// @brief ノードを 1 つも持たないか。
    [[nodiscard]] bool Empty() const { return nodes.empty(); }
    /// @brief ノードの数を返す。
    [[nodiscard]] std::size_t NodeCount() const { return nodes.size(); }

};

/// @brief アセットをランタイム表現へ変換する。
/// @return 失敗するのは構造が壊れている場合のみ (ルートが無い / 循環)。
/// @note keyName の解決失敗は失敗にせず compileWarnings に積みノードの key を kInvalidBlackboardKey にする。打ち間違い1つで木全体が止まるより該当ノードだけ Failure を返し続ける方が原因を追いやすい。
[[nodiscard]] FBZZ_ENGINE_API bool CompileBehaviorTree(const BehaviorTreeAsset& asset,
                                       BehaviorTreeRuntime& out,
                                       std::string* outError = nullptr);

} // namespace fbzz::ai
