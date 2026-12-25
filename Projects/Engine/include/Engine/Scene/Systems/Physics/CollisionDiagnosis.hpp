/// @file    CollisionDiagnosis.hpp
/// @brief   2 つの GameObject が、当たる・当たらない理由を 1 つに絞って調べる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Engine/Api.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <cstdint>
#include <optional>

namespace fbzz::scene {

class GameObject;
class Scene;

/// @brief 当たる・当たらない理由。
enum class CollisionVerdict : uint8_t {
    TOUCHING, ///< 触れている。押し返す接触になる。
    OVERLAPPING_TRIGGER, ///< 重なっている。片方がトリガーなので、知らせるだけで押し返さない。
    NO_COLLIDER, ///< コライダーが無い。
    INACTIVE, ///< GameObject か、その親が非アクティブ。
    COLLIDER_DISABLED, ///< コライダーが全て無効。
    SHAPE_NOT_READY, ///< 形を作れない。元になるメッシュや地形が読めていない。
    LAYERS_IGNORED, ///< レイヤー衝突表が、この 2 つのレイヤーをぶつけない設定になっている。
    SAME_BODY, ///< 同じ剛体に属している。
    BOTH_FIXED, ///< どちらも動かない。片方に、動く剛体が要る。
    SHAPES_NOT_SUPPORTED, ///< この形の組には判定が無い (三角形メッシュ同士など)。
    APART, ///< 離れている。
    NEAR_MISS, ///< 形を囲む箱は重なっているが、形は触れていない。
};

/// @brief 調べるときの条件。
struct CollisionDiagnosisOptions {
    LayerCollisionMatrix layers; ///< プロジェクトのレイヤー衝突表。
    bool simulating = false; ///< 物理が動いているか。false なら、調べる前に形と姿勢を今の設定に合わせる。
    float stepSeconds = 0.0f; ///< 物理が 1 回に進める時間 [秒]。0 なら、すり抜けの恐れを調べない。
};

/// @brief 調べた結果。いちばん当たりに近い、コライダー 1 組について答える。
struct CollisionDiagnosis {
    CollisionVerdict verdict = CollisionVerdict::NO_COLLIDER; ///< 当たる・当たらない理由。
    /// @name 調べた 2 つの物
    /// @note 選んだ物の子にコライダーがあるときは、その子を指す。Scene を変えるまで有効。
    /// @{
    GameObject* objectA = nullptr; ///< 1 番目の物。
    GameObject* objectB = nullptr; ///< 2 番目の物。
    /// @}
    GameObject* culprit = nullptr; ///< 理由が片方だけにあるときの、その物。両方の関係か、両方に同じ理由があるときは nullptr。
    std::optional<physics::ColliderType> shapeA; ///< 1 番目の形。使えるコライダーが無く、組を調べられなかったときは空。
    std::optional<physics::ColliderType> shapeB; ///< 2 番目の形。使えるコライダーが無く、組を調べられなかったときは空。
    float gap = 0.0f; ///< APART のとき、形を囲む箱どうしの間隔 [m]。
    float depth = 0.0f; ///< TOUCHING か OVERLAPPING_TRIGGER のとき、いちばん深い食い込み [m]。
    bool hasTrigger = false; ///< どちらかがトリガーか。触れても押し返さない。
    bool resting = false; ///< 休止しているため、物理が今は判定を省いているか。
    float travelPerStep = 0.0f; ///< すり抜ける恐れがあるとき、1 回の計算で近づく距離 [m]。恐れが無ければ 0。
};

/// @brief 2 つの物が、当たる・当たらない理由を調べる。
/// @param[in,out] scene 2 つの物が属する Scene。止まっている間は、コライダーの形と姿勢を同期する。
/// @param[in] a 1 番目の物。子のコライダーも含める。
/// @param[in] b 2 番目の物。子のコライダーも含める。
/// @param[in] options レイヤー衝突表と、物理が動いているか。
/// @pre a と b は同じ scene に属し、別の物であること。
/// @note 判定は物理と同じ規則・同じ関数で行う。規則を写して持つと、物理を直したときに答えだけが古くなる。
/// @see Docs/design/collider-visualization.md
[[nodiscard]] FBZZ_ENGINE_API CollisionDiagnosis DiagnoseCollision(Scene& scene, GameObject& a, GameObject& b,
                                                                 const CollisionDiagnosisOptions& options);

} // namespace fbzz::scene
