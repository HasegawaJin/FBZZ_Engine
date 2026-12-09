/// @file    JointComponent.hpp
/// @brief   physics::Constraint (ロープ・鎖・ヒンジ等) を Scene から張るコンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-09-12
///
/// @note Physics 側の制約は実装済みだったが Scene からの入口が無く、吊り下げ物も鎖も
/// @note スクリプトから組み立てるしかなかった。ここが «シーンに置いて保存できる» 唯一の入口。
///
/// @note ConstraintComponents.hpp の SocketAttachment / TransformConstraint とは別物
/// @note (骨追従・Transform 拘束の Animation カテゴリで、剛体の関節ではない)。
/// @note Physics カテゴリは 1 型 1 ファイルの既存の分け方に揃える。
#pragma once
#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/World/BodyHandle.hpp>
#include <vector>

namespace fbzz::scene {

/// @note 関節の種別。値は .scene に残るので既存の並びを崩さず末尾へ足す。
enum class JointType : int {
    Fixed    = 0,  ///< @note 相対位置と相対回転を固定する (溶接)
    Distance = 1,  ///< @note 距離を保つ (伸び縮みしない棒)
    Rope     = 2,  ///< @note 最大距離だけを拘束する (たるむ)
    Spring   = 3,  ///< @note 剛性と減衰を持つバネ
    Hinge    = 4,  ///< @note アンカーを共有し 1 軸で回る (蝶番)
    Slider   = 5,  ///< @note 1 軸方向にだけ動く
    Chain    = 6,  ///< @note 自分 + chainBodies を節間距離で数珠つなぎにする
};

/// @note 同じ GameObject の RigidBodyComponent と相手の剛体を physics::Constraint で繋ぐ。
///
/// @note 制約の実体は physics::World が所有し、このコンポーネントはハンドルだけを持つ。
/// @note 張り直し・解除は JointSync が RigidBody と同じ寿命規約 (毎フレーム申告) で行う。
struct JointComponent {
    bool      enabled = true; ///< この制約を物理ワールドの更新対象にする。
    JointType type    = JointType::Fixed; ///< 剛体を結ぶ際の可動範囲と応答方式の種類。

    /// @note 相手の剛体を持つ GameObject。Chain 以外で使う。
    ///
    /// @note EntityRef は既存の流儀 (SocketAttachmentComponent::target 等) に揃える。
    /// @note 保存は instanceId なので GameObject を改名しても参照が切れない。
    EntityRef connectedBody; ///< Chain 以外で相手となる剛体のオブジェクト参照。
    /// @note connectedBody が空のとき、祖先方向で最初に見つかった剛体を相手にする。
    ///
    /// @note EntityRef はシーン内参照なので Prefab に保存できない。必須にすると
    /// @note «鎖 1 節の Prefab» が作れなくなる。
    bool connectToParent = true; ///< connectedBody が未設定なら階層をさかのぼって最初の剛体につなぐ。

    std::vector<EntityRef> chainBodies; ///< Chain の連なり。先頭は常にこの GameObject 自身で、ここには 2 節目以降を並べる。
    int solverIterations = 4; ///< Chain の反復回数。多いほど伸びにくく、そのぶん重い。

    /// @note 張った瞬間の相手との間隔を距離として採る。
    ///
    /// @note 吊り下げ物は «置いた位置のまま垂れる» のが期待で、数値を手で合わせると
    /// @note 配置を動かすたびに古くなるため既定 true。
    bool  autoDistance = true; ///< 距離を使う種類で、接続時の剛体間隔を設定値の代わりに使う。
    float distance = 1.0f; ///< Distance = 保つ距離 / Rope = 最大距離 / Spring = 自然長 / Chain = 節間距離 [m]。
    float spring  = 10.0f; ///< Spring の剛性 (N/m) と減衰。
    float damping = 0.5f; ///< ばねの伸縮に伴う相対運動を抑える減衰係数。

    math::Vector3 axis = math::Vector3::UP; ///< Hinge の回転軸 / Slider の移動軸 (ワールド基準)。
    math::Vector3 anchor          = math::Vector3::ZERO; ///< Hinge のアンカー。自分側と相手側のローカル座標で、この 2 点を重ねる。
    math::Vector3 connectedAnchor = math::Vector3::ZERO; ///< ヒンジで自身の anchor に重ねる、相手側ローカルの接続点。

    bool  useLimits  = false; ///< Hinge = 角度 [degrees] / Slider = 軸方向の距離 [m] の可動域。
    float lowerLimit = 0.0f; ///< 可動範囲の下限。Hinge は角度（度）、Slider は軸方向の距離（m）。
    float upperLimit = 0.0f; ///< 可動範囲の上限。Hinge は角度（度）、Slider は軸方向の距離（m）。

    bool  useMotor        = false; ///< Hinge のモーター。目標角速度 [degrees/s] と上限トルク。
    float motorSpeed      = 0.0f; ///< ヒンジモーターが目標とする角速度（度/秒）。
    float motorMaxTorque  = 0.0f; ///< ヒンジモーターが軸へ掛けられるトルクの上限（N·m）。

    /// @name ランタイム専用 (シリアライズしない)
    /// @{
    /// @note physics::World が持つ制約への世代付き参照。所有は World 側。
    physics::ConstraintHandle constraintHandle; ///< 物理ワールドが所有する実行時の制約への世代付き参照。
    bool  connected = false; ///< 実際に物理へ張れているか。相手が見つからない・剛体が無いときは false。
    float resolvedDistance = 0.0f; ///< autoDistance で採った実効距離。Inspector が «結局いくつで張ったか» を出す。

    /// @brief 既定の状態で作る。
    JointComponent() = default;
    /// @brief 破棄する。
    ~JointComponent() = default;
    /// @note 複製 (Copy Component / GameObject の複製) でハンドルを引き継ぐと、同じスロットを
    /// @note 2 つのコンポーネントが指し、片方を消すともう片方の関節が黙って消える。
    JointComponent(const JointComponent& o) { CopyAuthoredFrom(o); }
    /// @brief 設定値をコピーする。関節のハンドルは引き継がない。
    /// @param[in] o コピー元。
    /// @return 自身への参照。
    JointComponent& operator=(const JointComponent& o)
    {
        if (this != &o) {
            CopyAuthoredFrom(o);
        }
        return *this;
    }
    /// @brief 別のオブジェクトの内容を引き取る。
    JointComponent(JointComponent&&)            = default;
    /// @brief 別のオブジェクトの内容を引き取り、現在の内容を捨てる。
    JointComponent& operator=(JointComponent&&) = default;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Joint"; }

    /// @note 相手を 1 体だけ取る種別か (Chain は連なりで受ける)。
    [[nodiscard]] bool IsPairJoint() const { return type != JointType::Chain; }
    /// @note distance を使う種別か。
    [[nodiscard]] bool UsesDistance() const
    {
        return type == JointType::Distance || type == JointType::Rope
            || type == JointType::Spring   || type == JointType::Chain;
    }
    /// @note axis を使う種別か。
    [[nodiscard]] bool UsesAxis() const
    {
        return type == JointType::Hinge || type == JointType::Slider;
    }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        {
            static constexpr const char* kTypeLabels[] = {
                "Fixed", "Distance", "Rope", "Spring", "Hinge", "Slider", "Chain"
            };
            int typeIndex = static_cast<int>(type);
            r.Enum("type", typeIndex, kTypeLabels);
            constexpr int kLastType = static_cast<int>(JointType::Chain);
            type = static_cast<JointType>(typeIndex < 0 || typeIndex > kLastType ? 0 : typeIndex);
        }

        const bool pair  = IsPairJoint();
        const bool chain = type == JointType::Chain;
        const bool hinge = type == JointType::Hinge;

        r.BeginField("connectedBody", "connectedBody");
        r.SetFieldVisible(pair);
        r.RefField("connectedBody", connectedBody, "RigidBodyComponent");
        r.EndField();
        r.FieldIf("connectToParent", connectToParent, pair,
                  "When empty, walks up the ancestors and uses the first rigid body as the partner");

        r.BeginField("chainBodies", "chainBodies");
        r.SetFieldVisible(chain);
        r.RefListField("chainBodies", chainBodies, "RigidBodyComponent");
        r.EndField();
        r.FieldIf("solverIterations", solverIterations, chain);

        r.FieldIf("autoDistance", autoDistance, UsesDistance(),
                  "Uses the spacing at the moment of connection as the distance");
        r.FieldIf("distance", distance, UsesDistance());
        r.FieldIf("spring", spring, type == JointType::Spring);
        r.FieldIf("damping", damping, type == JointType::Spring);

        r.FieldIf("axis", axis, UsesAxis());
        r.FieldIf("anchor", anchor, hinge);
        r.FieldIf("connectedAnchor", connectedAnchor, hinge);

        r.FieldIf("useLimits", useLimits, UsesAxis());
        r.FieldIf("lowerLimit", lowerLimit, UsesAxis());
        r.FieldIf("upperLimit", upperLimit, UsesAxis());

        r.FieldIf("useMotor", useMotor, hinge);
        r.FieldIf("motorSpeed", motorSpeed, hinge);
        r.FieldIf("motorMaxTorque", motorMaxTorque, hinge);
    }
    /// @}

private:
    /// @brief 保存対象の設定値だけをコピーする。実行時のハンドルは引き継がない。
    /// @param[in] o コピー元。
    void CopyAuthoredFrom(const JointComponent& o)
    {
        enabled          = o.enabled;
        type             = o.type;
        connectedBody    = o.connectedBody;
        connectToParent  = o.connectToParent;
        chainBodies      = o.chainBodies;
        solverIterations = o.solverIterations;
        autoDistance     = o.autoDistance;
        distance         = o.distance;
        spring           = o.spring;
        damping          = o.damping;
        axis             = o.axis;
        anchor           = o.anchor;
        connectedAnchor  = o.connectedAnchor;
        useLimits        = o.useLimits;
        lowerLimit       = o.lowerLimit;
        upperLimit       = o.upperLimit;
        useMotor         = o.useMotor;
        motorSpeed       = o.motorSpeed;
        motorMaxTorque   = o.motorMaxTorque;
        constraintHandle = {};
        connected        = false;
        resolvedDistance = 0.0f;
    }
};

}
