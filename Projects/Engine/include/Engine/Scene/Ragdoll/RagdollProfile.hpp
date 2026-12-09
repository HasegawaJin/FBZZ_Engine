/// @file    RagdollProfile.hpp
/// @brief   骨の名前から、その骨の太さ・重さ・可動域・サーボ特性を決める規則
/// @author  Hasegawa Jin
/// @date    2026-09-02

/// @note 保存済みのモデル別定義を優先し、名前の規則は未設定モデルの初期値として使う。
/// @note ロボットと人間を同じ構造で持つのは、違いが可動域の広さ・ドライブの硬さ・トルク上限の 3 つだけで仕組みは同じため。プリセット差し替えだけで «機械が軋む» と «ふにゃふにゃの人間» を出し分けられる。
#pragma once
#include <Engine/Api.hpp>

#include <Physics/Solver/XPBD/XPBDJoint.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

/// @brief サーボの «効き» を骨格に依らない量で書く。実際の [N·m] と [rad/(N·m)] は `RagdollRig::Build` が «その関節から先の質量» から埋める。
/// @note 絶対値で持たないのは、適正トルクが骨の長さと質量で桁違いになるため (Boss_01 の脚 7m・8 トンに人型想定の 14,000 N·m を当てたら股関節が力負けした)。倍率なら «どれだけ余裕があるか» が骨格を替えても読める。
struct RagdollServo {
    bool enabled = false; ///< サーボを有効にするか。false の関節は脱力する。
    /// @note «その関節から先を、重力に対して真横へ伸ばした姿勢で支える» のに要るトルクへの倍率。1.0 でぎりぎり支え、上げるほど粘る。
    /// @note 真横の姿勢を基準にするのは、立ち姿勢はバインドポーズ次第で腕の長さがほぼ 0 になり得て、それを基準にすると必要トルクが 0 と出るため。姿勢に依らない «最悪の腕» を基準にすれば倍率がそのまま «どこまで傾けても耐えるか» になる。
    float torqueScale = 2.0f;
    /// @note トルク上限を出し切るところまで «たわむ» 角 [rad]。compliance をここから逆算する
    /// @note (α = 上限トルク / この角度 の逆数)。小さいほど硬い。
    float holdSag = 0.06f;
    float damping = 20.0f; ///< 相対角速度を削る割合 [1/s]。ここだけは骨格に依らないのでそのまま持つ。
};

/// @note 骨 1 本ぶんの物理設定。
struct RagdollBoneSettings {
    /// @note カプセルの半径を «骨の長さに対する比» で持つ。
    /// @note 絶対値 [m] にしないのは密度と同じ理由。節の長さは骨格ごとに数倍違うため、絶対値だと «長い骨が針金のように細い» が起きる (Boss_01 の脛は 2.7m あり、人型想定の 0.14m は当たり判定 0.38m の 1/3 だった)。
    float radiusRatio = 0.16f;
    float radiusMin = 0.03f; ///< 半径の下限 [m]。極端に短い節がほぼ点になるのを防ぐ。
    /// @note 密度 [kg/m^3]。質量はカプセルの体積から出す。
    /// @note 質量を直接持たないのは骨の長さが骨格ごとに違うため。質量を直に書くと骨格差し替えで «短い骨が重すぎる» が起きる。密度なら長さに追従する。
    float density = 900.0f;

    physics::XPBDJointLimits limits; ///< 関節の可動域。関節フレームの X 軸が骨の向き。
    RagdollServo             servo; ///< 関節のサーボ特性。
};

/// @brief 剛体の形状種別。
enum class RagdollBodyShape : int { CAPSULE, SPHERE, BOX };
/// @brief 駆動目標の参照空間。PARENT は親ボディ基準、WORLD はワールド空間。
enum class RagdollDriveSpace : int { PARENT, WORLD };

/// @note 周波数は Hz、減衰比は無次元、出力は N / N·m。周波数または上限が 0 の軸は駆動しない。
struct RagdollBodyDrive {
    bool enabled = false; ///< 姿勢ドライブを有効にするか。
    RagdollDriveSpace space = RagdollDriveSpace::PARENT; ///< 目標の参照空間。
    float linearFrequency = 0.0f; ///< 並進ばねの固有周波数 [Hz]。0 なら並進を駆動しない。
    float angularFrequency = 4.0f; ///< 回転ばねの固有周波数 [Hz]。0 なら回転を駆動しない。
    float linearDampingRatio = 1.0f; ///< 並進の減衰比 (無次元)。1 は臨界減衰。
    float angularDampingRatio = 1.0f; ///< 回転の減衰比 (無次元)。1 は臨界減衰。
    float maxForce = 0.0f; ///< 並進ドライブの力の上限 [N]。0 なら並進を駆動しない。
    float maxTorque = 100.0f; ///< 回転ドライブのトルク上限 [N·m]。0 なら回転を駆動しない。
    float targetVelocityMultiplier = 1.0f; ///< 目標の速度と角速度へ掛ける追従倍率。
};

/// @brief 通常駆動へ重ねる駆動設定の差分。値を持つ項目だけが上書きされる。
/// @note 未指定の項目は、その骨の通常駆動から継承する。明示した 0 と false は有効。
struct RagdollBodyDrivePatch {
    std::optional<bool> enabled; ///< 姿勢ドライブの有効化。
    std::optional<RagdollDriveSpace> space; ///< 目標の参照空間。
    std::optional<float> linearFrequency; ///< 並進ばねの固有周波数 [Hz]。
    std::optional<float> angularFrequency; ///< 回転ばねの固有周波数 [Hz]。
    std::optional<float> linearDampingRatio; ///< 並進の減衰比 (無次元)。
    std::optional<float> angularDampingRatio; ///< 回転の減衰比 (無次元)。
    std::optional<float> maxForce; ///< 並進ドライブの力の上限 [N]。
    std::optional<float> maxTorque; ///< 回転ドライブのトルク上限 [N·m]。
    std::optional<float> targetVelocityMultiplier; ///< 目標の速度と角速度へ掛ける追従倍率。
};

/// @brief 骨 1 本へ与える駆動設定の差分。
struct RagdollBodyDriveEntry {
    std::string bone; ///< 対象の骨名。
    RagdollBodyDrivePatch patch; ///< 通常駆動へ重ねる差分。
};

/// @note 形状中心・関節位置はボーンローカルの m、回転は同空間の単位 quaternion。寸法は半径・半高・半辺長。
struct RagdollBodyDefinition {
    std::string bone; ///< 剛体を置く骨の名前。
    RagdollBodyShape shape = RagdollBodyShape::CAPSULE; ///< 剛体の形状。CAPSULE は半径と半高、SPHERE は半径、BOX は半辺長を使う。
    math::Vector3 center = math::Vector3::ZERO; ///< 形状中心 (ボーンローカル [m])。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 形状の回転 (ボーンローカル、単位 Quaternion)。
    float radius = 0.05f; ///< カプセルと球の半径 [m]。
    float halfHeight = 0.10f; ///< カプセルの円柱部の半高 [m]。
    math::Vector3 halfExtents = { 0.05f, 0.10f, 0.05f }; ///< ボックスの半辺長 [m]。
    float mass = 0.0f; ///< mass=0 は密度から算出。inertia が全軸 0 なら形状から算出し、それ以外は kg·m² の正の対角成分。
    math::Vector3 inertia = math::Vector3::ZERO; ///< 慣性テンソルの対角成分 [kg·m²]。全軸 0 なら形状から算出する。
    math::Vector3 jointAnchor = math::Vector3::ZERO; ///< 関節位置 (ボーンローカル [m])。骨のスケールが掛かる。
    math::Quaternion jointRotation = math::Quaternion::Identity(); ///< 関節フレームの回転 (ボーンローカル、単位 Quaternion)。未定義の骨は骨の向きから決める。
    RagdollBoneSettings settings; ///< 骨の物理設定 (密度・可動域・サーボ)。
    RagdollBodyDrive drive; ///< 通常のドライブ設定。
};

/// @brief 互いに衝突させない剛体の組。
struct RagdollCollisionExclusion {
    std::string bodyA; ///< 一方の骨名。
    std::string bodyB; ///< もう一方の骨名。
};

/// @note 明示定義を優先し、未指定の骨だけ名前の規則を使う。definitionsOnly では明示定義の骨だけを剛体にする。
struct RagdollProfile {
    /// @brief 骨名の規則 1 件。pattern に一致した骨へ settings を使う。
    struct Rule {
        std::string         pattern; ///< 骨名に含まれていれば一致 (大文字小文字を無視)。
        RagdollBoneSettings settings; ///< 一致した骨に使う物理設定。
    };

    RagdollBoneSettings fallback; ///< どの規則にも当たらなかった骨に使う。
    std::vector<Rule>   rules; ///< 骨名の規則。先に一致したものを使う。
    bool definitionsOnly = false; ///< true なら bodies に明示した骨だけを剛体にする。
    std::vector<RagdollBodyDefinition> bodies; ///< 骨ごとの明示的な剛体定義。名前の規則より優先する。
    std::vector<RagdollCollisionExclusion> collisionExclusions; ///< 互いに衝突させない剛体の組。
    /// @brief 骨名に対応する明示的な剛体定義を探す。
    /// @param[in] boneName 骨名。
    /// @return 見つかった定義。無ければ nullptr。寿命はこのプロファイルと同じ。
    [[nodiscard]] FBZZ_ENGINE_API const RagdollBodyDefinition* FindBody(std::string_view boneName) const;

    /// @note この名前を含む骨から先は、ラグドールに含めない (枝ごと落とす)。
    /// @note Boss_01 は足指 3 本と踵が骨として生えており、そのまま拾うと脚 1 本につき剛体が 8 個増える。足指が動いても絵には出ないので、解く数だけが増える。
    std::vector<std::string> excludePatterns;
    std::vector<std::string> excludeNames; ///< 完全一致で枝ごと除外する骨名 (大文字小文字を無視)。短い略称を部分一致させないために使う。
    /// @brief 骨が除外パターンまたは除外名に一致するか返す。
    /// @param[in] boneName 骨名。
    [[nodiscard]] FBZZ_ENGINE_API bool IsExcluded(std::string_view boneName) const;

    /// @note この名前を含む骨には剛体を作らない (**枝は辿る**)。
    /// @note excludePatterns と分けるのは、Root/Armature が原点付近の «入れ物» で最初の子まで数 m 離れることがあるため。枝ごと落とすと下の骨まで消えるが、そのまま拾うと原点へ伸びる棒が 1 本できる (Boss_01 は Root→Body が 4.5m)。剛体だけ作らないのが正しい扱い。
    std::vector<std::string> noBodyPatterns;
    /// @brief 骨に剛体を作らない指定に一致するか返す。
    /// @param[in] boneName 骨名。
    [[nodiscard]] FBZZ_ENGINE_API bool IsBodyless(std::string_view boneName) const;

    /// @param[out] outMatched null でなければ «規則に当たったか» を返す。false は fallback。
    /// @note 当たらなくても settings は返るので、骨名が合っていないことは «なんとなく動くが可動域が全部球関節» としてしか現れない (Boss_01 で `Body`/`Hock` を実際に取りこぼしていた)。当たったかを別に返すのはこの取りこぼしを検出するため。
    [[nodiscard]] FBZZ_ENGINE_API const RagdollBoneSettings& Resolve(std::string_view boneName,
                                                     bool* outMatched = nullptr) const;

    /// @note 重機・ロボット。狭い可動域、硬いドライブ、有限のサーボトルク。
    [[nodiscard]] FBZZ_ENGINE_API static RagdollProfile Mech();
    /// @note 人型。広い可動域、柔らかいドライブ。
    [[nodiscard]] FBZZ_ENGINE_API static RagdollProfile Humanoid();
};

}
