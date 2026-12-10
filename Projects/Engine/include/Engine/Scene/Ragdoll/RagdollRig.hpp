/// @file    RagdollRig.hpp
/// @brief   骨の並びから剛体と関節を組み、姿勢を往復させる
/// @author  Hasegawa Jin
/// @date    2026-09-02

/// @note Skeleton/GameObject を知らない形にするのは、«骨の姿勢の配列» と «剛体の姿勢» の変換だけに閉じるため。切り離せば、スケルトンを用意せずに単体テストで «捕獲して書き戻したら元の姿勢に戻るか» を確かめられる (Skeleton から配列を作るのは RagdollSystem の仕事)。
/// @note 剛体を «骨と骨の間» に置くのは、骨の位置に置くと剛体の中心が関節と重なり慣性が実際と食い違う (腕を振っても反動が出ない) ため。骨 i から最初の子までを 1 本のカプセルにしその中点を重心にすると、長い骨ほど回りにくい ─ ロボットの «重い» はここから出る。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Scene/Ragdoll/RagdollProfile.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Shapes/CapsuleCollider.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/Solver/ContactPoint.hpp>
#include <Physics/Dynamics/PhysicsMaterial.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Solver/XPBD/XPBDContact.hpp>
#include <Physics/Solver/XPBD/XPBDBodyDrive.hpp>
#include <Physics/Solver/XPBD/XPBDJoint.hpp>
#include <Physics/Solver/XPBD/XPBDPlaneContact.hpp>
#include <Physics/Solver/XPBD/XPBDPoseAnchor.hpp>
#include <Physics/Solver/XPBD/XPBDSolver.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace fbzz::physics { class World; }

namespace fbzz::scene {
class RagdollControls;
class RagdollContacts;
class RagdollStandingControl;

/// @note 接触の作り方。どれを切っても «関節だけの関節体» まで素直に縮退する。
struct RagdollContactSettings {
    bool  world    = true; ///< 世界のコライダーと当たる。地形・壁・階段。
    bool  dynamic  = true; ///< World の剛体とも当たり、姿勢を再積分せず、反作用を substep 境界で速度へ返す。
    bool  self     = true; ///< 自分の骨どうしが当たる。腕や脚が胴を貫通しなくなる。
    /// @note 関節グラフ上でこの段数以内の先祖・子孫とは当てない。
    /// @note 関節で繋がった剛体は必ず重なるため。除外しないと、関節が寄せた端から接触が押し返してその場で震え続ける。1 で親子、2 で祖父–孫まで。
    int   selfSkip = 2;
    float margin   = 0.08f; ///< 探索半径の余裕 [m]。速く動く骨がすり抜けないよう少し広めに拾う。
    physics::PhysicsMaterial surface; ///< 骨の表面。世界側のマテリアルと PhysicsMaterial の規則で合成される。
    bool allowRest = true; ///< 支持された低速の関節体を休止させる。摩擦検証や常時応答が必要な場合は false。
};

/// @brief デバッグ表示用のワイヤー 1 本。色は描き手が kind から決める。
/// @note Physics の ColliderDebugGeometry と同じ理由で、Renderer を知らない層が «何を描くか» まで決めると、描画 API が変わるたびにシミュレーション側が壊れる。
struct RagdollDebugLine {
    enum class Kind : std::uint8_t {
        Body = 0,        ///< @note 剛体のカプセル
        Joint,           ///< @note 関節の可動域 (まだ余裕がある)
        JointSaturated,  ///< @note 関節の可動域 (トルク上限に張り付いている ＝ 力負け)
        Contact,         ///< @note 接触点と押し返す向き
    };

    math::Vector3 from; ///< 線分の始点 [world m]。
    math::Vector3 to; ///< 線分の終点 [world m]。
    Kind          kind = Kind::Body; ///< 線の種類。色は描き手がここから決める。
};

/// @note 骨 1 本のワールド姿勢。**親は必ず子より前に並んでいること。**
struct RagdollBonePose {
    int              parent = -1; ///< 同じ配列内の親の添字。-1 なら根。
    std::string      name; ///< 骨の名前。プロファイルの規則と個別ドライブの指定先を引く鍵。
    math::Vector3    position = math::Vector3::ZERO; ///< 骨原点のワールド位置 [m]。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 骨のワールド回転 (単位 Quaternion)。
    math::Vector3 scale = math::Vector3::ONE; ///< 骨のワールドスケール。
};

/// @note Guardで運ぶ所有者のworld姿勢。位置はm、回転は単位Quaternionで、骨アニメーションを含めない。
struct RagdollOwnerPose {
    math::Vector3 position = math::Vector3::ZERO; ///< 所有者のワールド位置 [m]。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 所有者のワールド回転 (単位 Quaternion)。
};

/// @note 剛体・コライダー・関節を所有し、ソルバへ載せる。

/// @note 内部で非所有ポインタ (ソルバ → 剛体、関節 → 剛体) が絡むので、コピーもムーブも禁止する。
/// @note **コンポーネントから持つときは `std::unique_ptr<RagdollRig>` で保持すること** ─
/// @note コンポーネントは配列の再確保で動くことがある。
class RagdollRig {
public:
    /// @brief 空の Rig を作る。
    FBZZ_ENGINE_API RagdollRig();
    /// @brief 掴み・外力などの操作口を返す。寿命は RagdollRig と同じ。
    [[nodiscard]] RagdollControls& Controls() { return *m_controls; }
    /// @brief 掴み・外力などの操作口を返す (const 版)。
    [[nodiscard]] const RagdollControls& Controls() const { return *m_controls; }
    /// @brief Rig と所有するボディ・ジョイントを破棄する。
    FBZZ_ENGINE_API ~RagdollRig();

    /// @brief コピーは禁止する。ボディ・ソルバーの所有が重複するため。
    RagdollRig(const RagdollRig&)            = delete;
    /// @brief 代入は禁止する。ボディ・ソルバーの所有が重複するため。
    RagdollRig& operator=(const RagdollRig&) = delete;
    /// @brief ムーブは禁止する。ボディがソルバーと内部参照を持つため。
    RagdollRig(RagdollRig&&)                 = delete;
    /// @brief ムーブ代入は禁止する。ボディがソルバーと内部参照を持つため。
    RagdollRig& operator=(RagdollRig&&)      = delete;

    /// @note 骨の並びから剛体と関節を組む。**この姿勢が «たわみ 0» の基準になる**ので、
    /// @note 可動域はここからの角度で測られる。バインドポーズ相当で呼ぶのが望ましい。
    FBZZ_ENGINE_API void Build(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile);
    /// @brief 剛体・関節・接触・休止状態を破棄して Build 前に戻す。
    FBZZ_ENGINE_API void Clear();

    /// @note 剛体を今の骨の姿勢へ置き直し、速度を 0 に戻す。物理へ渡す境目。
    FBZZ_ENGINE_API void Capture(const std::vector<RagdollBonePose>& bones);

    /// @note Active: 各関節のドライブ目標を今の骨の姿勢から取り直す。
    /// @note 無負荷ならこの姿勢が釣り合い点になるので、絵はクリップそのままになる。
    /// @note ownerPoseを指定したGuardでは所有者の移動だけを剛体へ運び、腰のボブ・回旋は駆動目標として扱う。
    /// @note ownerPose省略時は従来どおり各物理根の姿勢から移動を求める。Capture後の初回は所有者姿勢の基準を保存する。
    /// @note 正のsampleDtは描画サンプルの間隔で、Step内のsubstep時刻へ補間する。0は現在の物理時刻へ即時設定して履歴を捨てる。
    /// @note 負または非有限のsampleDtは姿勢・目標・履歴を変更しない。
    FBZZ_ENGINE_API void UpdateDriveTargets(const std::vector<RagdollBonePose>& bones, float sampleDt = 0.0f,
        const RagdollOwnerPose* ownerPose = nullptr);
    /// @brief 物理形状の底面を地面へ置く足首姿勢と高さを求める。world normal.y > 0.25、距離は world m。
    /// @note 形状の +Y を soleNormal (null は normal) へ合わせ、実面 normal に対する支持高さを求める。soleNormal は有限かつ長さ > 0。
    /// @note 失敗時は出力を変更しない。Rig の姿勢・目標は変更しない。
    [[nodiscard]] FBZZ_ENGINE_API bool TryGetFootPlacement(std::string_view bone,
        const math::Quaternion& boneRotation, const math::Vector3& normal,
        math::Quaternion& outRotation, float& outHeight,
        const math::Vector3* soleNormal = nullptr) const;
    /// @note Active の骨位置・支持点 [world m] と支持法線 [world unit]。自己接触・Passive は false、失敗時は出力を変えない。
    /// @note outCollider は同じ Scene 更新内でだけ参照する非所有の支持形状。
    [[nodiscard]] FBZZ_ENGINE_API bool TryGetBoneSupport(std::string_view bone, math::Vector3& outPosition,
        math::Vector3& outPoint, math::Vector3& outNormal, const physics::Collider*& outCollider) const;
    /// @return 剛体が存在し設定が有効なとき true。失敗時は変更しない。
    [[nodiscard]] FBZZ_ENGINE_API bool SetBodyDrive(std::string_view bone, const RagdollBodyDrive& settings);
    /// @brief ボディの個別の駆動上書きを解除する。
    /// @param[in] bone ボーン名。
    /// @return 解除できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool ClearBodyDrive(std::string_view bone);
    /// @brief 駆動プロファイルを一括で適用する。
    /// @param[in] entries 骨ごとの駆動の指定。
    /// @note 選択中のプロファイル全体を更新する。未指定の骨・項目は通常駆動へ戻り、個別上書きを優先する。
    /// @param[in] transitionSeconds 固定物理時間 [s]。0 は即時。再指示はその時点のプロファイル値から開始する。
    /// @return 不正な骨・重複・値が含まれる場合は false。駆動と進行中の補間は未変更。
    [[nodiscard]] FBZZ_ENGINE_API bool ApplyDriveProfile(
        std::span<const RagdollBodyDriveEntry> entries, float transitionSeconds);

    /// @brief サーボの効き方をまとめて決める。プロファイルの値へ倍率として掛かるので、骨格ごとの «どこが強いか» を保ったまま全体の力み具合だけを動かせる。
    /// @param[in] enabled false で完全に脱力する (Passive)。
    /// @param[in] scale トルク上限に掛かる倍率。下げるほど早く力負けする。compliance は逆数側へ掛かるので同時に柔らかくなる。
    /// @param[in] falloff 根から 1 関節ごとに scale へ掛かる倍率。1 で一律、下げると体幹が支えて末端だけが流れる。
    /// @param[in] damping 減衰に掛かる倍率。下げるほど押された後に揺れ戻る。
    FBZZ_ENGINE_API void SetDrive(bool enabled, float scale, float falloff, float damping);

    /// @brief 根の剛体をアニメーションへ繋ぎ止める強さ。**Active では必須**。
    /// @note 関節は隣の骨との相対しか拘束せず、根は何にも繋がっていない。切ったまま立たせると、サーボが形を保ったまま全体が重力で落ちていく。
    /// @param[in] scale 自重を支えるのに要る力への倍率。1.0 でぎりぎり、下げると胴が沈む。
    /// @param[in] sag 上限の力を出し切るまでに沈む距離 [m]。押されたときの «遊び»。
    /// @param[in] tilt 上限のトルクを出し切るまでに傾く角 [rad]。
    FBZZ_ENGINE_API void SetRootAnchor(float scale, float sag, float tilt);

    /// @brief 接触の作り方を差し替える。
    /// @param[in] settings 世界・剛体・自己衝突の有効化と探索余裕。
    FBZZ_ENGINE_API void SetContactSettings(const RagdollContactSettings& settings);

    /// @note このフレームの接触を作り直す。**Step の前に毎フレーム呼ぶ。**

    /// @note 形状判定は既存の `PhysicsSolver::NarrowPhase` へ丸投げする ─ カプセル vs
    /// @note 三角メッシュも地形も、こちらで書き直す理由が無い。

    /// @brief このフレームの接触を作り直す。
    /// @param[in] world null で «世界と当たらない» (自己衝突と接地面だけになる)。
    /// @note world は次の Step が返るまで生存すること。Step 中も各 substep の接触更新に参照する。
    FBZZ_ENGINE_API void RefreshContacts(physics::World* world);
    /// @note World の相手へ未反映の力積を返す。内部の substep 境界と、最終 substep を処理する Step 後に呼ぶ。
    FBZZ_ENGINE_API void ApplyContactReactions();
    /// @note 当てないコライダー。自分の GameObject が持っているものを渡す ─
    /// @note «倒れたラグドールが自分の当たり判定と押し合う» を防ぐ。
    FBZZ_ENGINE_API void SetIgnoredColliders(std::vector<const physics::Collider*> colliders);
    /// @brief 接触の相手から除外する剛体。自分の GameObject の剛体を渡す。
    /// @param[in] body 除外する剛体。非所有で、null なら除外しない。
    FBZZ_ENGINE_API void SetIgnoredBody(physics::RigidBody* body);
    /// @brief 直近の RefreshContacts が作った接触の数。
    [[nodiscard]] FBZZ_ENGINE_API int GetContactCount() const;

    /// @note 接地面 [m] と摩擦係数。世界にコライダーが無い場所での抜け止め。

    /// @note M3 で本物の接触が入ったので、通常は世界側が先に受け止める。この面は
    /// @note «取りこぼしたときに床下へ消えない» ためだけに残してある。
    FBZZ_ENGINE_API void SetGround(float height, float friction);
    /// @note 抜け止めの面を «届かない所» へ下げる。世界の接触だけで受け止めたいときに使う。
    FBZZ_ENGINE_API void DisableGround();
    /// @note 与えられた姿勢で、一番低い接触点が来る高さ [m]。
    /// @note 床をここより上に置くとアニメーション姿勢が床を破り、足が震える。
    [[nodiscard]] FBZZ_ENGINE_API float LowestContactHeight(const std::vector<RagdollBonePose>& bones) const;

    /// @note 全剛体へ速度を足す。radius が 0 より大きければ、origin からの距離で減衰させる。
    FBZZ_ENGINE_API void ApplyImpulse(const math::Vector3& origin,
                      const math::Vector3& velocity,
                      float                radius);
    /// @note ワールド空間の角速度 [rad/s]。radius > 0 なら距離で減衰する。
    FBZZ_ENGINE_API void ApplyAngularVelocity(const math::Vector3& origin, const math::Vector3& angularVelocity, float radius);

    /// @note 重力を変えるとサーボの実トルクも変わる ─ トルクは «自重を支えられるか» で
    /// @note 決めているので、重力が 2 倍になれば必要トルクも 2 倍になる。
    /// @brief 重力加速度 [m/s^2] を設定し、トルク上限を作り直す。
    /// @param[in] gravity ワールド空間の重力加速度 [m/s^2]。値が変わると休止状態を解除する。
    void SetGravity(const math::Vector3& gravity)
    {
        if ((m_solver.GetGravity() - gravity).LengthSq() > 0.0f) {
            ResetRest();
        }
        m_solver.SetGravity(gravity);
        ApplyDrive();
    }
    /// @brief ソルバの 1 Step あたりの substep 数を設定する。
    /// @param[in] substeps substep 数。多いほど硬い拘束が安定するが重くなる。
    void SetSubsteps(int substeps) { m_solver.SetSubsteps(substeps); }
    /// @note 速度の減衰 [1/s]。空気抵抗ではなく «関節のこすれ» の代用。
    FBZZ_ENGINE_API void SetDrag(float linear, float angular);

    /// @brief 剛体を dt [s] 進める。非有限または 0 以下の dt では何もしない。
    /// @param[in] dt 固定物理時間 [s]。
    FBZZ_ENGINE_API void Step(float dt);
    /// @note アニメーションの根位置と骨長を保持する立位制限。距離は m、角度は rad。
    FBZZ_ENGINE_API void SetStandingGuard(bool enabled, float maxDistance, float maxRadians);

    /// @note 剛体の姿勢を骨のワールド姿勢へ戻す。
    /// @note 剛体を持たない骨 (葉など) は、fallback の «親からの相対» を保って埋める。
    FBZZ_ENGINE_API void WritePose(const std::vector<RagdollBonePose>& fallback,
                   std::vector<math::Vector3>&         outPositions,
                   std::vector<math::Quaternion>&      outRotations) const;

    /// @note 与えられた姿勢から一番離れた剛体の距離 [m]。«どれだけ効いているか» の物差し。
    [[nodiscard]] FBZZ_ENGINE_API float MeasureDeviation(const std::vector<RagdollBonePose>& bones) const;
    /// @note トルク上限に張り付いている関節の数。0 でない ＝ どこかが力負けしている。
    [[nodiscard]] FBZZ_ENGINE_API int CountSaturatedJoints() const;
    /// @note 可動域に食い込んで押し戻されている関節の数。
    /// @note 0 でない ＝ クリップが «曲げてよいことになっていない» 所まで曲げている。
    [[nodiscard]] FBZZ_ENGINE_API int CountLimitedJoints() const;

    /// @brief クリップが要求する関節角を測り、可動域をそこまで広げる。広げるだけで狭めない («クリップが使う範囲は必ず可動域の内側» を保証する)。
    /// @note 可動域の基準はバインドポーズで、クリップがそこからどれだけ動かすかは骨格とモーション次第。プロファイルの «狭い可動域» がクリップの動きより狭いと、サーボが目標へ行けず絵が崩れる (物理ではなく «物理が許していない» だけ)。実際に使う範囲を測れば可動域の符号も自動で決まる。
    /// @param[in] margin 測った範囲へ足す余裕 [rad]。押されて少し越える分を吸収する。
    FBZZ_ENGINE_API void SetLimitLearning(bool enabled, float margin);

    /// @brief どの規則にも当たらず fallback になった骨の名前。Build() が埋める。
    /// @note «剛体は組めたが可動域が全部 fallback の球関節» は画面では «なんとなく柔らかい» としか見えず、原因に辿り着けない。骨格を差し替えるたびに起きる失敗なので、どの骨が漏れたかを名指しできる形で残す。
    [[nodiscard]] const std::vector<std::string>& UnmatchedBones() const
    {
        return m_unmatchedBones;
    }

    /// @brief Build 済みで剛体を 1 個以上持つか。
    [[nodiscard]] bool IsBuilt() const { return !m_bodies.empty(); }
    /// @brief 剛体の数。
    [[nodiscard]] int  GetBodyCount()  const { return static_cast<int>(m_bodies.size()); }
    /// @brief 関節の数。
    [[nodiscard]] int  GetJointCount() const { return static_cast<int>(m_joints.size()); }
    /// @note 骨の添字 → 剛体の添字。-1 なら剛体を持たない骨。
    [[nodiscard]] FBZZ_ENGINE_API int  BodyIndexOfBone(int boneIndex) const;
    /// @note 剛体を直接触る口。範囲外で nullptr。

    /// @note «この骨だけ固定する» (m_isStatic) が要る場面 ─ 掴んでぶら下がる (M6)、
    /// @note 腰を吊る演出、片持ち梁としての試験 ─ は、拘束を足すのではなく剛体側を
    /// @note 止める方が素直に書ける。
    [[nodiscard]] FBZZ_ENGINE_API physics::RigidBody* GetBody(int bodyIndex) const;

    /// @brief 内部の XPBD ソルバを返す。拘束の所有は RagdollRig。
    [[nodiscard]] physics::XPBDSolver& Solver() { return m_solver; }

    /// @note 剛体・可動域・接触をワイヤーで書き出す。
    /// @note コライダーの表示を解決後の剛体姿勢に合わせ、接触探索用の形状状態は変更しない。
    FBZZ_ENGINE_API void BuildDebugLines(std::vector<RagdollDebugLine>& out) const;

private:
    friend class RagdollControls;
    friend class RagdollContacts;
    friend class RagdollStandingControl;
    std::unique_ptr<RagdollControls> m_controls; ///< 掴み・外力などの操作口。Rig の生存期間中は常に有効。
    std::unique_ptr<RagdollContacts> m_contact; ///< 接触の探索・生成と反作用。状態はすべてここが持つ。
    std::unique_ptr<RagdollStandingControl> m_standing; ///< 立位制限。目標姿勢と所有者姿勢の記憶はここが持つ。
    float m_controlSubstep = 0.0f; ///< 1 substep の時間 [s]。Step が dt / substep 数で更新し、準備コールバックで使う。
    /// @note 剛体 1 個と、それが代表する骨との対応。
    struct BodyLink {
        int                                      boneIndex = -1; ///< 対応する骨の添字。
        std::unique_ptr<physics::RigidBody>      body; ///< この骨を代表する剛体。
        std::unique_ptr<physics::Collider> collider; ///< 剛体に付けるカプセル/ボックス等の形状。
        RagdollBodyShape shape = RagdollBodyShape::CAPSULE; ///< 剛体の形状種別。
        float radius = 0.0f; ///< カプセルの半径 [m]。
        float halfHeight = 0.0f; ///< カプセルの円柱部の半長 [m]。
        math::Vector3 halfExtents = math::Vector3::ZERO; ///< ボックス形状の半寸法 [m]。
        std::size_t instanceIndex = 0; ///< 接触探索用の形状インスタンス配列での添字。
        /// @brief カプセル両端の球。
        /// @note NarrowPhase が返す接触点は形状の組ごとに 1 個で、寝かせた胴が «1 点で床に触れている» 状態になりそこを軸にくるくる回るため、両端でも取って 3 点で押さえる。球はカプセルの内側にあるので、カプセルより深い接触を報告することはない。
        std::unique_ptr<physics::SphereCollider> caps[2];
        int                                      parentBody = -1; ///< 親の剛体。自己衝突の «関節グラフ上の距離» を測るのに使う。-1 で根。
        math::Vector3    boneOffset = math::Vector3::ZERO; ///< 骨 = 剛体 × これ。捕獲と書き戻しはこの 2 つで往復する。
        math::Quaternion boneRotation = math::Quaternion::Identity(); ///< 剛体 → 骨の回転オフセット。boneOffset と対で往復に使う。
        math::Vector3    previousPosition = math::Vector3::ZERO; ///< Step 開始時の剛体位置 [m]。休止判定の移動量に使う。
        math::Quaternion previousRotation = math::Quaternion::Identity(); ///< Step 開始時の剛体回転。
        float            mass = 1.0f; ///< 剛体質量 [kg]。
        std::string name; ///< 骨の名前。
        physics::XPBDBodyDrive* drive = nullptr; ///< この剛体へ付けた姿勢ドライブ。所有は m_solver 側。
        bool authoredDrive = false; ///< 骨格定義が個別のドライブを与えているか。true ならルート繋ぎ止めを無効にする。
        bool customDrive = false; ///< SetBodyDrive による個別上書きか。true の間はプロファイル更新で上書きしない。
        RagdollBodyDrive baseDrive; ///< 上書き前の基準ドライブ設定。
        RagdollBodyDrive activeDrive; ///< 現在ソルバへ反映している有効なドライブ設定。
        std::optional<RagdollBodyDrive> profileDrive; ///< ApplyDriveProfile が与えた設定。未指定なら通常駆動。
        bool targetHistory = false; ///< ドライブ目標の履歴を持つか。false の間は速度を区間微分で求めない。
        /// @brief ボディの中心から形状の最も遠い点までの距離 [m]。ボックスは半対角、カプセルは半長と半径の和。
        [[nodiscard]] float Reach() const { return shape == RagdollBodyShape::BOX ? halfExtents.Length() : halfHeight + radius; }
        /// @brief 指定したボディ姿勢での形状の最下点の高さを返す。
        /// @param[in] p ボディのワールド位置 [m]。
        /// @param[in] q ボディのワールド回転。
        /// @return ワールド Y 方向の最下点の高さ [m]。
        [[nodiscard]] float Bottom(const math::Vector3& p, const math::Quaternion& q) const;
    };

    /// @brief ApplyDriveProfile が始めた、1 ボディ分の駆動設定の補間。
    struct DriveProfileTransition {
        std::size_t bodyIndex; ///< 対象剛体の m_bodies の添字。
        RagdollBodyDrive from; ///< 遷移開始時のドライブ設定。
        std::optional<RagdollBodyDrive> to; ///< 遷移先の設定。未指定なら通常駆動へ戻す。
    };
    std::vector<DriveProfileTransition> m_driveProfileTransitions; ///< 進行中のプロファイル遷移。
    double m_driveProfileElapsed = 0.0; ///< 遷移の経過時間 [s]。
    double m_driveProfileDuration = 0.0; ///< 遷移の所要時間 [s]。0 なら即時。
    /// @brief ボディへ有効な駆動設定を書き込む。
    /// @param[in,out] link 書き込み先のボディ。
    /// @param[in] settings 有効にする駆動設定。
    static void SetEffectiveDrive(BodyLink& link, const RagdollBodyDrive& settings);
    /// @brief プロファイル遷移を dt だけ進め、補間した駆動設定をボディへ反映する。
    /// @param[in] dt 固定物理時間 [s]。
    void AdvanceDriveProfile(float dt);

    /// @note 関節と、それが繋いでいる剛体の添字。所有は m_solver 側。
    struct JointLink {
        physics::XPBDJoint* joint      = nullptr; ///< 関節本体。所有は m_solver 側。
        int                 parentBody = -1; ///< 親側の剛体の m_bodies の添字。
        int                 childBody  = -1; ///< 子側の剛体の m_bodies の添字。
        int                 depth      = 0; ///< 根から何関節目か。ドライブの落とし方に使う。
        /// @note プロファイルが与えた素の設定。倍率はここへ掛ける ─ 現在値へ掛け続けると
        /// @note 毎フレーム縮んでいき、力み具合が «時間とともに» 変わってしまう。
        RagdollServo        baseServo;
        /// @note «この関節から先を、重力に対して真横へ伸ばした姿勢で支える» のに要る
        /// @note トルクの素 [kg·m]。実トルクは これ × |g| で、重力を変えれば追従する。
        float               holdMoment = 0.0f;
    };

    /// @note 骨 i の «剛体としての» ワールド姿勢を、与えられた骨の姿勢から作る。
    FBZZ_ENGINE_API void BodyPoseFromBone(int bodyIndex, const RagdollBonePose& bone,
                          math::Vector3& outPosition, math::Quaternion& outRotation) const;
    /// @note 今の倍率を全関節のドライブへ反映する。
    FBZZ_ENGINE_API void ApplyDrive();
    /// @brief ボディごとの駆動を、現在の倍率・減衰・プロファイルに合わせてソルバーへ反映する。
    void ApplyBodyDriveSettings();
    /// @brief 根の繋ぎ止めの力とトルクの上限を、重力の大きさと根ごとの質量から作り直す。
    /// @param[in] gravityMagnitude 重力加速度の大きさ [m/s^2]。
    void ApplyRootAnchorSettings(float gravityMagnitude);
    /// @brief 関節のサーボのトルク上限を、重力の大きさと保持モーメントから作り直す。
    /// @param[in] gravityMagnitude 重力加速度の大きさ [m/s^2]。
    void ApplyJointServoSettings(float gravityMagnitude);
    /// @brief 描画サンプルの骨姿勢を保持し、物理 substep の時刻へ補間して駆動目標と速度を供給する履歴。
    class DriveTargetHistory {
    public:
        /// @brief 直前と今回のサンプル間の区間。
        struct PoseInterval {
            const std::vector<RagdollBonePose>& before; ///< 区間の始点のワールド姿勢。
            const std::vector<RagdollBonePose>& after; ///< 区間の終点のワールド姿勢。
        };
        /// @brief 物理時刻で補間した骨姿勢。
        struct SampledPose {
            const std::vector<RagdollBonePose>& bones; ///< 補間したワールド姿勢。次の履歴更新まで有効。
            bool hasVelocities; ///< 骨ごとの速度 (SampledLinearVelocity / SampledAngularVelocity) が有効か。サンプルが 1 つだけなら false。
        };

        /// @brief サンプルと姿勢をすべて破棄する。
        void Clear();
        /// @brief 履歴を捨てて、与えた姿勢を唯一のサンプルとして開始する。
        /// @param[in] bones 開始時の骨のワールド姿勢。
        /// @param[in] simulationTime このサンプルの物理時刻 [s]。
        void Reset(const std::vector<RagdollBonePose>& bones, double simulationTime);
        /// @brief 未消費のサンプルの骨配列を再利用用の置き場へ移し、サンプルを空にする。
        void RecycleSamples();
        /// @brief 未消費のサンプルがあるか。
        [[nodiscard]] bool HasSamples() const { return !m_samples.empty(); }
        /// @brief 最新のサンプルが物理時刻に対して古く、基準を取り直す必要があるか。
        /// @param[in] simulationTime 現在の物理時刻 [s]。
        [[nodiscard]] bool NeedsRebase(double simulationTime) const;
        /// @brief 最後に受け取った骨のワールド姿勢を返す。
        [[nodiscard]] const std::vector<RagdollBonePose>& LatestPose() const { return m_latestPose; }
        /// @pre サンプルがあり、bones は直前のサンプルと同じ骨格で、sampleDt は正の秒数。
        /// @note 戻り値は次の履歴更新まで有効。
        [[nodiscard]] PoseInterval Append(const std::vector<RagdollBonePose>& bones, float sampleDt);
        /// @pre HasSamples() が true であること。
        /// @note 戻り値は次の履歴更新まで有効。速度はワールド空間。
        [[nodiscard]] SampledPose Sample(double simulationTime);
        /// @note 待機中のワールド空間の根だけを運び、親ローカルの目標に共通移動を再加算しない。
        void TransportRoot(std::size_t rootBoneIndex, const math::Vector3& previousOrigin,
            const math::Vector3& currentOrigin, const math::Quaternion& rotationDelta);
        /// @brief Sample が求めた骨のワールド線速度を返す。
        /// @param[in] boneIndex 骨の添字。範囲内であること。
        /// @return 線速度 [m/s]。
        [[nodiscard]] const math::Vector3& SampledLinearVelocity(std::size_t boneIndex) const
        {
            return m_sampledLinearVelocities[boneIndex];
        }
        /// @brief Sample が求めた骨のワールド角速度を返す。
        /// @param[in] boneIndex 骨の添字。範囲内であること。
        /// @return 角速度 [rad/s]。
        [[nodiscard]] const math::Vector3& SampledAngularVelocity(std::size_t boneIndex) const
        {
            return m_sampledAngularVelocities[boneIndex];
        }

    private:
        /// @note 根はワールド空間、子は親ローカル。速度は直前サンプルからの区間微分で、始点は 0。
        struct BoneSample {
            math::Vector3 position; ///< 位置 [m]。根はワールド空間、子は親ローカル。
            math::Quaternion rotation = math::Quaternion::Identity(); ///< 回転。根はワールド空間、子は親ローカル。
            math::Vector3 velocity = math::Vector3::ZERO; ///< 直前サンプルからの区間微分で求めた線速度 [m/s]。
            math::Vector3 angularVelocity = math::Vector3::ZERO; ///< 直前サンプルからの区間微分で求めた角速度 [rad/s]。
        };
        /// @brief ある時刻の骨サンプル一式。
        struct TimedPose {
            double time = 0.0; ///< このサンプルの物理時刻 [s]。
            std::vector<BoneSample> bones; ///< 骨ごとのサンプル。骨の並びは RagdollBonePose の配列と同じ。
        };

        /// @brief 骨姿勢を新しいサンプルとして末尾へ保存し、速度を直前サンプルとの差から求める。
        /// @param[in] bones 保存する骨のワールド姿勢。
        void Store(const std::vector<RagdollBonePose>& bones);
        /// @brief サンプルの親ローカル値を親から順に合成して、ワールド姿勢へ戻す。
        /// @param[in] sample 合成するサンプル。
        /// @param[out] worldPose ワールド姿勢の出力先。
        void ComposeWorldPose(const TimedPose& sample, std::vector<RagdollBonePose>& worldPose) const;

        std::vector<TimedPose> m_samples; ///< 未消費の描画サンプルを保持し、固定刻みの backlog で将来の姿勢へ飛ばさない。
        std::size_t m_firstPendingSample = 0; ///< m_samples のうち未消費の先頭の添字。これより前は再利用待ちで、補間に使わない。
        std::vector<std::vector<BoneSample>> m_recycledBoneSamples; ///< 消費済みサンプルの骨配列。再確保を避けて次のサンプルで使い回す。
        double m_latestSampleTime = 0.0; ///< 最後に追加したサンプルの物理時刻 [s]。
        std::vector<RagdollBonePose> m_latestPose; ///< 最後に受け取った骨のワールド姿勢。LatestPose が返す。
        std::vector<RagdollBonePose> m_sampledWorldPose; ///< Sample が補間して返すワールド姿勢の作業領域。
        std::vector<RagdollBonePose> m_intervalStartPose; ///< Append が返す区間の始点のワールド姿勢の作業領域。
        std::vector<RagdollBonePose> m_intervalEndPose; ///< Append が返す区間の終点のワールド姿勢の作業領域。
        std::vector<math::Vector3> m_sampledLinearVelocities; ///< Sample が求めた骨ごとのワールド線速度 [m/s]。
        std::vector<math::Vector3> m_sampledAngularVelocities; ///< Sample が求めた骨ごとのワールド角速度 [rad/s]。
    };

    /// @brief 駆動目標の履歴を捨てて、与えた姿勢から取り直す。
    /// @param[in] bones 取り直しの基準になる骨のワールド姿勢。
    void ResetDriveTargetHistory(const std::vector<RagdollBonePose>& bones);
    /// @brief 現在の物理時刻で履歴を補間し、駆動目標へ反映する。
    /// @param[in] simulationTime 補間する物理時刻 [s]。
    void SampleDriveTargets(double simulationTime);
    /// @brief 骨姿勢を、ボディの駆動・根の繋ぎ止め・関節の駆動の目標へ反映する。
    /// @param[in] bones 目標にする骨のワールド姿勢。
    /// @param[in] before 補間区間の始点の姿勢。null なら bones だけを使う。
    /// @param[in] after 補間区間の終点の姿勢。null なら bones だけを使う。
    /// @param[in] sampleDt 区間の長さ [s]。0 以下なら速度を 0 とする。
    /// @param[in] useSampledVelocities true なら履歴が求めた骨の速度を使い、false なら区間の差から求める。
    void ApplyTargetPose(const std::vector<RagdollBonePose>& bones,
        const std::vector<RagdollBonePose>* before, const std::vector<RagdollBonePose>* after, float sampleDt,
        bool useSampledVelocities = false);
    /// @note 補間時の骨原点のワールド速度を重心・親剛体空間へ変換し、Controls の上書きを最後に適用する。
    /// @see https://modernrobotics.northwestern.edu/nu-gm-book-resource/3-3-2-twists-part-1-of-2/ Modern Robotics §3.3.2 原点と座標系による速度の変換。
    void ApplyBodyDriveTargets(const std::vector<RagdollBonePose>& bones,
        const std::vector<RagdollBonePose>* before, const std::vector<RagdollBonePose>* after, float sampleDt,
        bool useSampledVelocities);
    /// @brief 根の繋ぎ止めの目標位置・回転を骨姿勢から更新する。
    /// @param[in] bones 目標にする骨のワールド姿勢。
    void ApplyRootAnchorTargets(const std::vector<RagdollBonePose>& bones);
    /// @brief 関節のサーボの目標回転を骨姿勢から更新する。
    /// @param[in] bones 目標にする骨のワールド姿勢。
    void ApplyJointDriveTargets(const std::vector<RagdollBonePose>& bones);

    DriveTargetHistory m_driveTargetHistory; ///< 描画サンプルを保持し、substep 時刻へ補間する履歴。
    double m_simulationTime = 0.0; ///< これまで Step で進めた物理時間 [s]。
    double m_substepTargetTime = 0.0; ///< 現在の substep が目標姿勢を取る物理時間 [s]。
    /// @note この剛体は自分のものか。NarrowPhase が返した接触の «どちら側» かを判定する。
    [[nodiscard]] FBZZ_ENGINE_API int OwnBodyIndex(const physics::RigidBody* body) const;
    /// @brief 各剛体の現在の位置と回転を、前回の姿勢として記録する。
    FBZZ_ENGINE_API void CaptureContactPoses();
    /// @brief 接触の状況から休止の判定を進める。
    /// @param[in] dt 経過時間 [s]。
    FBZZ_ENGINE_API void UpdateRest(float dt);
    /// @brief 休止状態と休止までの経過時間を解除する。
    void ResetRest()
    {
        m_resting = false;
        m_restTime = 0.0f;
    }

    /// @brief 休止の判定に使う、接触の支持状況。
    struct RestSupport {
        bool supported = false; ///< 静的な面または地面に支えられているか。
        bool dynamicContact = false; ///< World の動的な剛体と接触しているか。
    };
    /// @brief 休止の判定に使う、剛体の動きの集計。
    struct RestMotion {
        float motion = 0.0f; ///< 質量で重み付けした表面速度の 2 乗の合計。
        float peakMotion = 0.0f; ///< 表面速度の 2 乗の最大値。
        float mass = 0.0f; ///< 剛体の質量の合計 [kg]。
        bool moved = false; ///< 前回の姿勢から目に見えて動いたか。
    };
    /// @brief 接触と地面から、休止の判定に使う支持状況を調べる。
    [[nodiscard]] RestSupport ScanRestSupport() const;
    /// @brief 前回の姿勢からの動きを、休止の判定用に集計する。
    /// @param[in] dt 経過時間 [s]。
    [[nodiscard]] RestMotion MeasureRestMotion(float dt) const;
    /// @brief 休止中の剛体を前回の姿勢へ戻して止める。
    void FreezeBodies();
    /// @brief 存在する骨ごとに剛体を作って m_bodies へ並べる。定義が無く短い骨や «入れ物» の骨は飛ばす。
    /// @param[in] bones 骨のバインド姿勢。
    /// @param[in] profile 骨ごとの設定と定義。
    /// @param[in] firstChild 骨ごとの最初の子の添字。無ければ -1。
    void CreateBodies(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile,
                      const std::vector<int>& firstChild);
    /// @brief 骨 1 本ぶんの BodyLink を作る。形状・コライダー・剛体まで用意し、姿勢は PlaceBody が決める。
    /// @param[in] bone 対象の骨の姿勢。
    /// @param[in] boneIndex 骨の添字。
    /// @param[in] definition 骨の定義。無ければ nullptr。
    /// @param[in] length 骨の長さ [m]。
    /// @param[in] settings 骨に合ったプロファイルの設定。
    [[nodiscard]] static BodyLink MakeBodyLink(const RagdollBonePose& bone, int boneIndex,
                                               const RagdollBodyDefinition* definition, float length,
                                               const RagdollBoneSettings& settings);
    /// @brief 剛体の位置・回転・質量・慣性を決め、骨との往復に使うオフセットを求める。
    /// @param[in,out] link 姿勢を決める BodyLink。
    /// @param[in] bone 対象の骨の姿勢。
    /// @param[in] definition 骨の定義。無ければ nullptr。
    /// @param[in] segment 骨から子の骨までのベクトル。
    /// @param[in] settings 骨に合ったプロファイルの設定。
    static void PlaceBody(BodyLink& link, const RagdollBonePose& bone, const RagdollBodyDefinition* definition,
                          const math::Vector3& segment, const RagdollBoneSettings& settings);
    /// @brief 骨の親を遡って最初に見つかった剛体を、各剛体の親側の剛体にする。
    void LinkParentBodies(const std::vector<RagdollBonePose>& bones);
    /// @brief 全剛体に駆動の拘束を足す。構造関節より先に解く。
    void AddDriveConstraints();
    /// @brief 親の関節を持たない剛体を、アニメーションへ繋ぎ止める拘束を足す。
    void AddRootAnchors();
    /// @brief 親を持つ剛体ごとに、骨の位置へ関節を立てる。
    void CreateJoints(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile,
                      const std::vector<int>& firstChild);
    /// @brief body が root の部分木に属するか。親を遡って root に当たれば true。
    [[nodiscard]] bool IsInSubtree(std::size_t body, int root) const;
    /// @brief 各関節が «その先を支える» のに要るモーメントを求める。
    void MeasureHoldMoments();
    /// @brief 根 1 本ごとに、その根がぶら下げている部分木の質量とモーメントを求める。
    void MeasureAnchorMasses();
    /// @brief 関節の速度射影の拘束を足す。
    void AddVelocityProjection();
    /// @brief 剛体の接地点ごとに、地面との接触拘束を足す。関節より後に解くため最後に足す。
    void AddGroundContacts();
    /// @brief プロファイルの定義に対応する骨が無いものを m_unmatchedBones へ記録する。
    void RecordUnmatchedDefinitions(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile);
    /// @brief 剛体の描画線を足す。
    void AppendBodyDebugLines(std::vector<RagdollDebugLine>& out) const;
    /// @brief 関節の軸と可動域の描画線を足す。
    void AppendJointDebugLines(std::vector<RagdollDebugLine>& out) const;

    std::vector<BodyLink>  m_bodies; ///< 剛体 1 個ごとの対応表。添字が剛体の添字。
    std::vector<JointLink> m_joints; ///< 関節ごとの対応表。添字が関節の添字。
    std::vector<physics::XPBDPlaneContact*> m_ground; ///< 接地拘束。剛体 1 個につきカプセルの両端の 2 個。所有は m_solver 側。
    /// @note 親の関節を持たない剛体を、アニメーションへ繋ぎ止める。所有は m_solver 側。
    /// @note 添字は m_anchorBody と対。
    std::vector<physics::XPBDPoseAnchor*>   m_anchors; ///< 親の関節を持たない剛体をアニメーションへ繋ぎ止める拘束。所有は m_solver 側。
    std::vector<int>                        m_anchorBody; ///< m_anchors の各要素が繋ぐ剛体の m_bodies の添字。
    /// @brief 根 1 本ごとの «その先の» 総質量 [kg] と質量モーメント [kg·m]。繋ぎ止める力の素。添字は m_anchors と対。
    /// @note 骨の並びは 1 本の木とは限らない。繋がっていない部分木を同じソルバへ載せる構成 (壊れた脚だけを落とす等) で全身の合計を配ると、部分木 1 つの繋ぎ止めが «全部を支える力» になってしまうため、根ごとに持つ。
    std::vector<float> m_anchorMass; ///< 根ごとの、その先の総質量 [kg]。添字は m_anchors と対。
    std::vector<float> m_anchorMoment; ///< 根ごとの、その先の質量モーメント [kg·m]。添字は m_anchors と対。
    float m_totalMass  = 0.0f; ///< 全剛体の質量の合計 [kg]。
    bool  m_learnLimits = false; ///< SetLimitLearning が有効にした、クリップに合わせた可動域の学習が有効か。
    float m_limitMargin = 0.09f; ///< 学習した可動域へ足す余裕 [rad]。
    float m_anchorScale = 3.0f; ///< 根の繋ぎ止めの力に掛かる倍率。1.0 で自重をぎりぎり支える。
    float m_anchorSag   = 0.04f; ///< 根の繋ぎ止めが上限の力を出し切るまでに沈む距離 [m]。
    float m_anchorTilt  = 0.05f; ///< 根の繋ぎ止めが上限のトルクを出し切るまでに傾く角 [rad]。
    std::vector<int>                 m_boneToBody; ///< 骨の添字 → m_bodies の添字。-1 で剛体なし。
    physics::XPBDSolver              m_solver; ///< 剛体・関節・接触拘束を所有して解くソルバー。

    bool                                  m_resting = false; ///< 休止中か。true の間は剛体を積分しない。
    float                                 m_restTime = 0.0f; ///< 休止の条件を満たし続けた時間 [s]。一定時間を超えると休止する。
    std::vector<std::string>               m_unmatchedBones; ///< プロファイルのどの規則にも当たらなかった骨。Build() が集める。
    bool  m_driveEnabled  = true; ///< プロファイルが有効にした関節を «全体として» 切るための master スイッチ。
    float m_driveScale    = 1.0f; ///< サーボのトルク上限へ掛かる全体の倍率。SetDrive の scale。
    float m_driveFalloff  = 1.0f; ///< 根から 1 関節ごとに m_driveScale へ掛かる倍率。SetDrive の falloff。
    float m_driveDamping  = 1.0f; ///< 減衰へ掛かる倍率。SetDrive の damping。
    float m_groundHeight  = -1.0e9f; ///< SetGround を呼ぶまでは «届かない所» に置く。詳細は RagdollRig.cpp の kNoGround。
    float m_groundFriction = 0.9f; ///< 抜け止めの接地面の摩擦係数。SetGround が設定する。
};

}
