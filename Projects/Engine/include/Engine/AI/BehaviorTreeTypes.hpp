/// @file    BehaviorTreeTypes.hpp
/// @brief   Behavior Tree の基本列挙と、ノード種別に対する述語。
/// @author  Hasegawa Jin
/// @date    2026-08-12

/// @see Docs/design/game-ai-layer.md
#pragma once
#include <Engine/Api.hpp>
#include <cstdint>

namespace fbzz::ai {

/// @brief ノードの実行結果。Running は「まだ終わっていない」= 次の tick で続きから再開する、を意味する。
enum class BTStatus : std::uint8_t { Success, Failure, Running };

/// @brief Decorator が Running 中のサブツリーを中断できる条件。
/// @note LowerPriority が無いと「巡回中にプレイヤーを発見しても現在のウェイポイントに着くまで反応しない」鈍い AI になる。BT が FSM に対して優位を持つ最大の理由がこの中断機構。
enum class AbortMode : std::uint8_t {
    None = 0,       ///< @note 中断しない
    Self,           ///< @note 自分のサブツリーが Running 中、条件が偽に落ちたら中断
    LowerPriority,  ///< @note 自分より右 (低優先度) が Running 中、条件が真に立ったら割り込む
    Both,
};

/// @brief ノード種別。
/// @note この数値は .behaviortree の TOML へ直接書かれるため末尾追加のみ許す。途中へ挿入すると既存アセットが別種別として読まれる。廃止時も値を詰めず未使用として残すこと。
enum class BTNodeType : std::uint16_t {
    /// @name Composite (子を複数持つ)
    /// @{
    Sequence = 0,     ///< @note 全子 Success で Success。1 つでも Failure で Failure
    Selector,         ///< @note 1 つでも Success で Success。全 Failure で Failure
    Parallel,         ///< @note 全子を同時実行。成功条件は successPolicy
    RandomSelector,   ///< @note 重み付きランダムで子を 1 つ選ぶ
    /// @}

    /// @name Decorator (子を 1 つ持つ)
    /// @{
    Inverter,             ///< @note Success <-> Failure を反転
    Succeeder,            ///< @note 子の結果に関わらず Success
    Repeat,               ///< @note 子を N 回 (0 = 無限) 繰り返す
    Cooldown,             ///< @note 直前の実行から N 秒経つまで Failure
    BlackboardCondition,  ///< @note Blackboard の条件を満たすときだけ子を実行
    TimeLimit,            ///< @note N 秒を超えたら Failure で打ち切る
    /// @}

    /// @name 葉ノードの行動
    /// @{
    MoveTo,
    Patrol,
    Wait,
    LookAt,
    PlayAnimation,
    PlayAudio,   ///< @note Windows SDK の PlaySound マクロとの衝突を避ける名前。列挙値の位置は変更しない。
    SetBlackboard,
    RunScript,
    /// @}

    /// @name 葉ノードの条件
    /// @{
    HasTarget,
    IsTargetInRange,
    IsHealthBelow,
    BlackboardCompare,
    HasLineOfSight,
    /// @}

    /// @name Leaf: テスト / 下書き用
    /// @{
    AlwaysSucceed,   ///< @note 未実装の枝を栓で塞いだまま木を組めるようにする。テストでの評価回数カウントにも使う。
    AlwaysFail,
    AlwaysRunning,
    /// @}

    Count
};

enum class BlackboardType : std::uint8_t { Bool = 0, Int, Float, Vector3, Entity, String };

enum class BTCompareOp : std::uint8_t {
    Equal = 0, NotEqual, Less, LessEqual, Greater, GreaterEqual
};

enum class BTParallelPolicy : std::uint8_t { RequireOne = 0, RequireAll };

/// @brief Blackboard のキー。BehaviorTreeAsset::blackboard の配列添字そのもの。
/// @note BT は毎 tick 数十回キーを引くため文字列ハッシュ比較はホットパスに乗せられない。コンパイル時に名前→添字へ解決し、実行時は直接添字アクセスで済ませる。
using BlackboardKey = std::uint16_t;

inline constexpr BlackboardKey kInvalidBlackboardKey = 0xFFFF;
inline constexpr std::uint16_t kInvalidNode          = 0xFFFF;

/// @name ノード種別の述語
/// @{

/// @brief ノード種別が子を順に評価する Composite か。
/// @param[in] type 判定する種別。
[[nodiscard]] FBZZ_ENGINE_API bool BTNodeIsComposite(BTNodeType type) noexcept;
/// @brief ノード種別が子を 1 つ包む Decorator か。
/// @param[in] type 判定する種別。
[[nodiscard]] FBZZ_ENGINE_API bool BTNodeIsDecorator(BTNodeType type) noexcept;

/// @brief 副作用を持たない条件ノードか。
/// @note observerAborts は Running 中に毎 tick 条件を再評価するため、副作用のあるノードを評価すると中断チェックのたびに世界が変わり木が非決定的になる。ValidateBehaviorTreeAsset がこの述語で abortMode の付与先を制限する。
[[nodiscard]] FBZZ_ENGINE_API bool BTNodeIsPureCondition(BTNodeType type) noexcept;

/// @brief ノード種別の表示名を返す。
/// @param[in] type 対象の種別。
[[nodiscard]] FBZZ_ENGINE_API const char* BTNodeTypeName(BTNodeType type) noexcept;

/// @brief 許容される子の数。0 = リーフ、1 = Decorator、-1 = 無制限 (Composite)。
[[nodiscard]] FBZZ_ENGINE_API int BTNodeMaxChildren(BTNodeType type) noexcept;
/// @}

/// @brief 評価結果の表示名を返す。
/// @param[in] status 対象の結果。
[[nodiscard]] FBZZ_ENGINE_API const char* BTStatusName(BTStatus status) noexcept;
/// @brief ブラックボードの値の型名を返す。
/// @param[in] type 対象の型。
[[nodiscard]] FBZZ_ENGINE_API const char* BlackboardTypeName(BlackboardType type) noexcept;
/// @brief 比較演算子の表示名を返す。
/// @param[in] op 対象の演算子。
[[nodiscard]] FBZZ_ENGINE_API const char* BTCompareOpName(BTCompareOp op) noexcept;

} // namespace fbzz::ai
