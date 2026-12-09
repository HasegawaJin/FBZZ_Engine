/// @file    ScriptRagdollProxy.hpp
/// @brief   Script から RagdollComponent を起動・停止し、衝撃を与えるプロキシ
/// @author  Hasegawa Jin
/// @date    2026-09-01

/// @note Begin() は «倒れる数秒» のための一時状態 ── 今の姿勢を捕獲し、脱力して崩れる。
/// @note BeginActive() は立ったまま走らせる ── 筋力が毎フレームのアニメーション姿勢へ
/// @note 引き戻し続けるので、無負荷ならクリップそのままの絵で、押されたぶんだけ動く。
/// @note どちらも End() でアニメーションへ戻る。
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>

#include <string>
#include <vector>

namespace fbzz::scene {

class Script;
enum class ScriptRagdollProfile { Mech, Humanoid };

/// @brief Script から RagdollComponent を起動・停止し、衝撃を与えるプロキシ。
struct ScriptRagdollProxy {
    Script* script = nullptr; ///< ラグドール操作で実行スコープを照合する、非所有の Script 参照。

    /// @note 今の姿勢を捕獲して落とし始める。RagdollComponent が無ければ追加する。

    /// @param[in] holdSeconds  0 より大きければその秒数で自動的にブレンドアウトへ入る。
    /// @param[in] maxWeight    Hold 中の適用率 [0,1]。1 で完全に物理、0.4 なら
    /// @note «再生中のクリップの上に押された分だけ乗る» (よろめき)。
    /// @param[in] gravityScale この起動での重力倍率。よろめきは 0 に近い値にしないと、
    /// @note 押された動きではなく «崩れ落ちて戻る» 動きになる。
    FBZZ_ENGINE_API void Begin(float holdSeconds = 0.0f,
               float maxWeight = 1.0f,
               float gravityScale = 1.0f) const;
    /// @note 立ったまま物理を効かせ始める (アクティブラグドール)。

    /// @note 各関節のサーボは毎フレームのアニメーション姿勢を目標に取り直して引き戻される。
    /// @note 押されていない間は目標と一致するので絵はクリップそのまま ── 適用率は 1 でよい。

    /// @param[in] holdSeconds 0 より大きければその秒数で自動的にブレンドアウトへ入る。
    /// @note 0 なら End() を呼ぶまで、あるいは支え切れずに崩れるまで続く。
    FBZZ_ENGINE_API void BeginActive(float holdSeconds = 0.0f) const;
    /// @note アニメーションへ戻し始める。blendOut 秒かけて FK ポーズへ寄る。
    FBZZ_ENGINE_API void End() const;

    /// @brief 落とす部分木の根をまとめて差し替える。RagdollComponent が無ければ追加する。
    /// @note 繋がっていない骨を並べてよい (壊れた脚だけ脱力等)。空の並びで骨格の根 1 本に戻る。
    /// @note 1 回で全部渡す設計: 1 本ずつ足すと根が変わるたびリグを組み直すことになる。
    /// @note 走行中に呼んでも、組み直した剛体はその時の姿勢で捕獲されるため、既に垂れている
    /// @note 部分木が跳ね上がることはない。
    /// @param[in] maxDepth 各根から何段まで剛体にするか。0 で葉まで。
    FBZZ_ENGINE_API void SetRoots(const std::vector<std::string>& rootBoneNames, int maxDepth = 0) const;
    /// @note 今 落とす対象になっている根の数。0 なら骨格の根から (＝全身)。
    [[nodiscard]] FBZZ_ENGINE_API int GetRootCount() const;

    /// @note 全ての剛体へ一律に速度を足す [m/s]。倒す «向き» はここで決める。
    FBZZ_ENGINE_API void Push(const math::Vector3& velocity) const;
    /// @note origin から radius の内側だけに、距離で減衰させた速度を足す。
    FBZZ_ENGINE_API void PushAt(const math::Vector3& origin,
                const math::Vector3& velocity,
                float radius) const;
    /// @note ワールド空間の角速度を加算する [rad/s]。並進速度は変更しない。
    FBZZ_ENGINE_API void PushAngular(const math::Vector3& angularVelocity) const;
    /// @brief 原点からの距離に応じて角速度を加算する。
    /// @param[in] origin 影響の中心。
    /// @param[in] angularVelocity 加算する角速度 [rad/s]。
    /// @param[in] radius 影響が及ぶ半径 [m]。
    FBZZ_ENGINE_API void PushAngularAt(const math::Vector3& origin, const math::Vector3& angularVelocity, float radius) const;

    /// @brief ラグドールが有効に動作中か返す。
    [[nodiscard]] FBZZ_ENGINE_API bool  IsActive() const;
    /// @note 筋力で支えている最中か。押されて崩れた瞬間に false へ落ちる。
    [[nodiscard]] FBZZ_ENGINE_API bool  IsStanding() const;
    /// @note 適用率 [0,1]。0 で完全にアニメーション、1 で完全に物理。
    [[nodiscard]] FBZZ_ENGINE_API float GetWeight() const;
    /// @note アニメーション姿勢から一番離れた骨の距離 [m]。«どれだけ効いているか»。
    [[nodiscard]] FBZZ_ENGINE_API float GetDeviation() const;

    /// @note 前回の更新で何をしたか。骨が動かないときに理由を名指しする
    /// @note ("NoAnimator" / "NoSkinnedMesh" / "NoParticles" / "NoBones" / "Running" など)。
    /// @note 戻り値は静的な文字列なので寿命を気にしなくてよい。
    [[nodiscard]] FBZZ_ENGINE_API const char* GetStatus() const;
    /// @note 組めた剛体の数。0 なら根ボーンが見つかっていない。
    [[nodiscard]] FBZZ_ENGINE_API int GetParticleCount() const;
    /// @note サーボのトルク上限に張り付いている関節の数。

    /// @note 0 でない ＝ どこかが «力負けしている»。押しても動かないなら Muscle が強すぎ、
    /// @note 常に 0 でないなら弱すぎる ─ ロボット感の調整はこの数を見ながら詰める。
    [[nodiscard]] FBZZ_ENGINE_API int GetSaturatedJointCount() const;
    /// @note 可動域に食い込んでいる関節の数。

    /// @note «アニメーションが崩れる» の原因を切り分ける値。0 でないなら、崩しているのは
    /// @note 物理ではなく «物理が許していない» 方 ── クリップが可動域の外まで曲げている。
    [[nodiscard]] FBZZ_ENGINE_API int GetLimitedJointCount() const;
    /// @note このフレームに解いた接触の数。落ちていくのに 0 のままなら、世界に床コライダーが無い。
    [[nodiscard]] FBZZ_ENGINE_API int GetContactCount() const;
    /// @note プロファイルのどの規則にも当たらなかった骨の数。

    /// @note 0 でないなら、その骨は可動域も太さも fallback のまま ＝ «膝が逆に折れない» の
    /// @note ような設定が効いていない。骨の名前は組み直したときにログへ出る。
    [[nodiscard]] FBZZ_ENGINE_API int GetUnmatchedBoneCount() const;

    /// @note 落とし始める骨と、そこから何段まで落とすか (0 で葉まで)。
    FBZZ_ENGINE_API void SetRoot(const char* rootBoneName, int maxDepth = 0) const;
    /// @brief ラグドールの重力の大きさを設定する。
    /// @param[in] gravity 重力加速度 [m/s^2]。
    FBZZ_ENGINE_API void SetGravity(float gravity) const;
    /// @brief アニメーションと物理の切り替えのブレンド時間を設定する。
    /// @param[in] blendIn 物理へ移るブレンド時間 [s]。
    /// @param[in] blendOut アニメーションへ戻るブレンド時間 [s]。
    FBZZ_ENGINE_API void SetBlend(float blendIn, float blendOut) const;

    /// @note サーボの効き方。**どれもプロファイルが与えた値への «倍率»** で、1 が既定。

    /// @param[in] stiffness トルク上限と剛性に掛かる倍率。下げるほど早く力負けする。
    /// @param[in] falloff   根から 1 関節下がるごとの倍率 [0,1]。下げるほど末端が流れる。
    /// @param[in] damping   サーボの減衰に掛かる倍率。下げるほど押された後に揺れ戻る。
    FBZZ_ENGINE_API void SetMuscle(float stiffness, float falloff, float damping) const;
    /// @note 押された瞬間の力み具合。

    /// @param[in] impactSlack     衝撃で抜けるサーボ出力の割合 [0,1]。0 で «押されても硬い»。
    /// @param[in] recoverySeconds 抜けた力みが戻るまでの秒数 ＝ こらえ直す時間。
    FBZZ_ENGINE_API void SetRecovery(float impactSlack, float recoverySeconds) const;
    /// @note 姿勢差がこの距離 [m] を超えたら脱力へ落ちる。0 は自動脱力のみ無効化する。
    FBZZ_ENGINE_API void SetCollapse(float distance) const;
    /// @note 根位置・骨長を保持し、目標からの変位[m]・回転[度]を制限する。他の設定は変更しない。
    FBZZ_ENGINE_API void SetStandingGuard(bool enabled, float maxDistance, float maxDegrees) const;
    /// @brief ラグドールのプロファイルを切り替える。
    /// @param[in] profile 使うプロファイル。
    FBZZ_ENGINE_API void SetProfile(ScriptRagdollProfile profile) const;
    /// @brief ラグドール化から除外する枝を設定する。
    /// @param[in] rootBoneNames 除外する枝の根のボーン名。
    FBZZ_ENGINE_API void SetExcludedBranches(const std::vector<std::string>& rootBoneNames) const;
    /// @note 自重比の支持倍率、たわみ[m]、傾き[度]。
    FBZZ_ENGINE_API void SetRootAnchor(float scale, float sag, float tiltDegrees) const;
    /// @brief 接触の対象を設定する。
    /// @param[in] world 世界の静的な形状と接触するか。
    /// @param[in] dynamic 動的な剛体と接触するか。
    /// @param[in] self 自己接触するか。
    /// @param[in] whileActive 有効に動作している間も接触するか。
    FBZZ_ENGINE_API void SetContacts(bool world, bool dynamic, bool self, bool whileActive) const;
    /// @brief 接地用の平面を設定する。
    /// @param[in] enabled true なら平面を使う。
    /// @param[in] offset 平面の高さの補正 [m]。
    FBZZ_ENGINE_API void SetGroundPlane(bool enabled, float offset = 0.0f) const;

    /// @brief ラグドールを有効・無効にする。
    /// @param[in] enabled true なら有効にする。
    FBZZ_ENGINE_API void SetEnabled(bool enabled) const;
};

} // namespace fbzz::scene
