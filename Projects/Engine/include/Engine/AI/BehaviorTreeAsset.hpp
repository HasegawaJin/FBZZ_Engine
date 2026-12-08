/// @file    BehaviorTreeAsset.hpp
/// @brief   .behaviortree のオーサリング表現 (編集用)。
/// @author  Hasegawa Jin
/// @date    2026-08-12

/// @note ランタイムは DFS pre-order のフラット配列が最速だが、エディタは安定 ID と自由な親子付け替えを要求するため、id/parentId/order で木を表現し `CompileBehaviorTree()` がロード時に一度だけフラット化する。
/// @note パラメータをバイト列プールへ詰めると TOML 化・Inspector 表示ができないため、全種別のパラメータを平置きで持つ。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/AI/BehaviorTreeTypes.hpp>
#include <Engine/AI/Blackboard.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <string>
#include <vector>

namespace fbzz::ai {

struct BTNodeDef {
    int id       = 0; ///< 安定 ID。エディタの選択・Undo・親子解決の鍵。0 は無効値として使う。
    int parentId = 0; ///< 0 = ルート (親を持たない)。
    int order    = 0; ///< 同一親内の左→右順。これが優先度そのもの。

    BTNodeType  type = BTNodeType::Sequence; ///< ノードの種別。
    std::string name; ///< 表示名 (空ならノード種別名を使う)

    float editorX = 0.0f; ///< エディタのグラフ上の X 座標。
    float editorY = 0.0f; ///< エディタのグラフ上の Y 座標。

    /// @name Decorator 共通
    /// @{
    AbortMode abortMode = AbortMode::None; ///< Validate が純粋条件でないノードへの付与を拒否する。
    /// @}

    /// @name 繰り返し（Repeat）
    /// @{
    int  repeatCount        = 0; ///< 0 = 無限
    bool repeatUntilFailure = false; ///< true なら子が失敗するまで繰り返す。
    /// @}

    /// @name 再実行間隔・制限時間・待機
    /// @{
    float duration = 1.0f;
    float durationRandom = 0.0f; ///< ±この秒数をランダムに加える。同時スポーンした敵の待機が同期して見えるのを崩す。
    /// @}

    /// @name 並行実行（Parallel）
    /// @{
    BTParallelPolicy successPolicy = BTParallelPolicy::RequireAll;
    /// @}

    std::vector<float> childWeights; ///< RandomSelector: 子ごとの重み (order 順に対応)

    /// @name Blackboard 参照 (BlackboardCondition / BlackboardCompare / SetBlackboard)
    /// @{
    std::string    keyName; ///< Compile 時に添字へ解決
    BTCompareOp    compareOp = BTCompareOp::Equal; ///< 比較演算子。
    BlackboardType valueType = BlackboardType::Bool; ///< 比較する値の型。
    bool           valueBool    = false; ///< valueType が Bool のときの値。
    int            valueInt     = 0; ///< valueType が Int のときの値。
    float          valueFloat   = 0.0f; ///< valueType が Float のときの値。
    math::Vector3  valueVector3 = math::Vector3::ZERO; ///< valueType が Vector3 のときの値。
    std::string    valueString; ///< valueType が String のときの値。
    float withinSeconds = 0.0f; ///< 「N 秒以内に書かれた値か」も条件に加える。0 = 時間条件なし。
    /// @}

    /// @name 目標地点への移動（MoveTo）
    /// @{
    std::string moveTargetKey; ///< Vector3 か Entity のキー。空なら valueVector3 を使う
    float       acceptanceRadius = 0.5f; ///< 目標に到着したとみなす距離 [m]。
    bool        chaseEntity      = false; ///< true なら SetTarget で追跡し続ける。false なら SetDestination で一度だけ向かう。
    float       repathInterval   = 0.4f; ///< 経路を引き直す間隔 [s]。
    /// @}

    /// @name 対象への注視と距離判定
    /// @{
    float range        = 5.0f;
    float turnSpeedDeg = 360.0f; ///< 注視の旋回速度 [deg/s]。
    /// @}

    /// @name アニメーション再生（PlayAnimation）
    /// @{
    std::string animatorTrigger;
    bool        waitForAnimation = false; ///< true ならアニメーションの終了まで Running を返す。
    /// @}

    /// @name 効果音の再生（PlaySound）
    /// @{
    std::string soundPath;
    float       volume = 1.0f; ///< 再生音量。1.0 が原音。
    /// @}

    /// @name スクリプトの実行（RunScript）
    /// @{
    std::string scriptMethod;
    /// @}

    /// @name 体力のしきい値判定（IsHealthBelow）
    /// @{
    float threshold01 = 0.3f;
    /// @}
};

struct BehaviorTreeAsset {
    int         version = 1; ///< アセット形式の版番号。
    std::string name    = "Behavior Tree"; ///< ビヘイビアツリーの表示名。
    std::string description; ///< 説明文。

    std::vector<BTNodeDef> nodes; ///< 順不同。木構造は parentId / order が持つ。

    std::vector<BlackboardDef> blackboard; ///< [0, bb::ReservedCount) は予約キー。EnsureReservedBlackboardKeys() が保証する。

    int nextNodeId = 1; ///< エディタの ID 発番カウンタ。次に作るノードの id。

    /// @brief ID でノードを探す。
    /// @param[in] id 探すノードの ID。
    /// @return 見つかったノード。無ければ nullptr。
    [[nodiscard]] FBZZ_ENGINE_API const BTNodeDef* FindNode(int id) const;
    /// @brief ID でノードを探す (変更可能)。
    /// @param[in] id 探すノードの ID。
    /// @return 見つかったノード。無ければ nullptr。
    [[nodiscard]] FBZZ_ENGINE_API BTNodeDef*       FindNode(int id);
    /// @brief 親を持たないノード (parentId == 0) を全部返す。正常な木なら 1 個。
    [[nodiscard]] FBZZ_ENGINE_API std::vector<int> FindRootIds() const;
};

/// @brief 予約キーが欠けていれば先頭へ差し込み、順序を bb:: の添字に合わせて正す。既存のユーザー定義キーは予約キーの後ろへ寄せられる。
/// @note 手書きの .behaviortree や古いアセットでも bb::Self 等の固定添字が必ず成立することを保証する。
FBZZ_ENGINE_API void EnsureReservedBlackboardKeys(BehaviorTreeAsset& asset);

/// @name 読み書き
/// @{

/// @brief 検証込みで読み込む。
/// @return Validate に落ちたら false。
[[nodiscard]] FBZZ_ENGINE_API bool LoadBehaviorTreeAsset(const std::string& path, BehaviorTreeAsset& out,
                                         std::string* outError = nullptr);
/// @brief 検証せず構造だけ返す。壊れたアセットをエディタで開いて直すために使う。
[[nodiscard]] FBZZ_ENGINE_API bool ParseBehaviorTreeAsset(const std::string& path, BehaviorTreeAsset& out,
                                          std::string* outError = nullptr);
/// @brief アセットをファイルへ保存する。
/// @param[in] path 保存先のパス。
/// @param[in] asset 保存するアセット。
/// @param[out] outError 失敗の理由。null なら受け取らない。
/// @return 保存できたら true。
[[nodiscard]] FBZZ_ENGINE_API bool SaveBehaviorTreeAsset(const std::string& path, const BehaviorTreeAsset& asset,
                                         std::string* outError = nullptr);
/// @}

/// @brief 保存を拒否すべき致命的な不整合を検出する。
/// @note ルートが 0 個/2 個以上、親子関係の循環/存在しない親、BTNodeMaxChildren() 超過、純粋条件でないノードに abortMode != None のいずれか。
[[nodiscard]] FBZZ_ENGINE_API bool ValidateBehaviorTreeAsset(const BehaviorTreeAsset& asset,
                                             std::string* outError = nullptr);

/// @brief 保存は通すが可視化したい問題。
struct BTWarning {
    int         nodeId = 0; ///< 警告の対象ノードの ID。
    std::string code; ///< 警告の種別を示すコード。
    std::string message; ///< 利用者に見せる警告文。
};
/// @brief 保存は通るが可視化したい問題を集める。
/// @param[in] asset 調べるアセット。
[[nodiscard]] FBZZ_ENGINE_API std::vector<BTWarning> CollectBehaviorTreeWarnings(const BehaviorTreeAsset& asset);

} // namespace fbzz::ai
