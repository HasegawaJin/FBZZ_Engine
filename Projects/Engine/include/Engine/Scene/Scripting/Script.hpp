/// @file    Script.hpp
/// @brief   ユーザースクリプト基底クラスとリフレクション補助。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note GameObject にアタッチされる振る舞いの共通ライフサイクルを定義する。
/// @note engine 側の Component とは分け、ScriptComponent が所有する。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/References/ObjectReference.hpp>
#include <Engine/Reflection/References/PrefabRef.hpp>
/// @note DataAsset (純共有 ScriptableObject) 参照スロット。
#include <Engine/Reflection/References/DataAssetRef.hpp>
#include <Engine/Reflection/References/ScriptAssetRef.hpp>
#include <Engine/Scene/Scripting/ScriptCallbackKind.hpp>
/// @note Script::Reflect が使う IReflector 基盤。
#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Scene/Physics/CollisionInfo.hpp>
/// @note 型安全オブジェクト参照ハンドル `Ref<T>`。
#include <Engine/Reflection/References/Ref.hpp>
/// @note Script 個体が状態を持つ 2 つのプロキシ (assets / gizmo) だけを完全型で取り込む。それ以外のプロキシは使う側が個別ヘッダーを include し、`ScriptProxyFor<ScriptXxxProxy>(script)` で都度構築する。
#include <Engine/Scene/ScriptProxy/Assets/ScriptAssetProxy.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/GizmoProxy.hpp>
/// @note Ref<T> の解決 (Script.hpp 末尾の定義) が ScriptSceneProxy の完全型を要るため取り込む。軽量ヘッダー。
#include <Engine/Scene/ScriptProxy/Scene/ScriptSceneProxy.hpp>
/// @note FBZZ_EVENT マクロ (SequenceEvent) の定義元。
#include <Engine/Scene/Scripting/ScriptEvent.hpp>
#include <Engine/Input/KeyCode.hpp>
/// @note ユーザースクリプトは Script.hpp のみ include する前提のため、パッド入力に要る列挙をここで供給する。
/// @note GamepadButton.hpp は Windows.h 非依存の軽量ヘッダなのでコストは小さい。
#include <Engine/Input/GamepadButton.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
/// @note Script.hpp は全ユーザースクリプトの共通プレリュードを兼ねる。ゲームスクリプトがほぼ必ず使う標準ヘッダーをここへ集約し、各スクリプトが個別に include する定型を不要にする。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::scene {

class ScriptProfiler;

/// @note Script の private メンバーへ届く friend 用の前方宣言。完全型は各プロキシヘッダーにある。
struct ScriptInputProxy;
struct ScriptTimeProxy;
struct ScriptColliderProxy;
struct ScriptAudioProxy;
struct ScriptCameraProxy;
struct ScriptMaterialProxy;
struct ScriptParticleProxy;
struct ScriptFlowFieldProxy;
struct ScriptPatrolProxy;
struct ScriptTrailProxy;
struct ScriptMeshTrailProxy;
struct ScriptSceneProxy;
struct ScriptAnimatorProxy;
struct ScriptUIProxy;
struct ScriptNavigationProxy;
struct ScriptMeshProxy;
struct ScriptIKProxy;
struct ScriptWaterProxy;
struct ScriptTerrainProxy;
struct ScriptMotionWarpProxy;
struct ScriptSequenceProxy;
struct ScriptSpringBoneProxy;
struct ScriptJointProxy;

struct ColliderComponent;
struct Transform;
class GameObject;
class Scene;
struct IReflector;

} // namespace fbzz::scene

namespace fbzz::physics {
class World;
}

namespace fbzz::audio {
struct VoiceLifetime;
}

namespace fbzz::renderer {
struct ShaderDescriptor;
struct PostProcessSettings;
}

namespace fbzz::scene {
/// @brief AnimationClip の Event Track から Script へ渡す DLL 安全な値型。
struct AnimationEventInfo {
    const char* name = ""; ///< イベントを受け手で振り分ける名前の非所有文字列。
    int32_t intParam = 0; ///< イベントと一緒に渡す整数の値。
    float floatParam = 0.0f; ///< イベントと一緒に渡す浮動小数点の値。
    float clipTime = 0.0f; ///< クリップ開始からイベントが配置された時刻 [s]。
};

/// @brief `.sequence` の EventTrack から Script へ渡す DLL 安全な値型。
/// @note AnimationEventInfo と同じ形にするのは、受け手が覚えることを増やさないため。どちらも時間軸上の点で飛んでくる名前付きの合図で扱いは変わらない。
struct SequenceEventInfo {
    const char* name         = ""; ///< イベントを受け手で振り分ける名前の非所有文字列。
    int32_t     intParam     = 0; ///< イベントと一緒に渡す整数の値。
    float       floatParam   = 0.0f; ///< イベントと一緒に渡す浮動小数点の値。
    float       sequenceTime = 0.0f; ///< シーケンス開始からイベントが配置された時刻 [s]。
    const char* sequenceName = ""; ///< 発火元シーケンスの名前の非所有文字列。
};

/// @brief binding を持たない EventTrack が ScriptEventBus へ流す合図。
/// @note 「ボス自身に効く合図」はターゲットへ直接届けたいが、「盤面全体に効く合図」の受け手は演出の当事者ではない。binding で縛ると演出のたびに全シーケンスへバインドして回る。
struct SequenceEvent {
    FBZZ_EVENT(SequenceEvent);
    const char* name         = ""; ///< イベントを受け手で振り分ける名前の非所有文字列。
    int32_t     intParam     = 0; ///< イベントと一緒に渡す整数の値。
    float       floatParam   = 0.0f; ///< イベントと一緒に渡す浮動小数点の値。
    float       sequenceTime = 0.0f; ///< シーケンス開始からイベントが配置された時刻 [s]。
    const char* sequenceName = ""; ///< 発火元シーケンスの名前の非所有文字列。
};

/// @brief OnAnimatorMove へ渡すルートモーション 1 フレーム分の移動量。
/// @note AnimatorSystem は Phase::LateUpdate なので、ポーリングだと Phase::Script は常に 1 フレーム遅れた delta を読む。抽出直後に同期コールバックを飛ばす。
struct RootMotionInfo {
    math::Vector3    deltaPosition = math::Vector3::ZERO; ///< Animator 所有 GameObject のローカル空間 (親回転を掛ける前) での移動量。
    math::Quaternion deltaRotation = math::Quaternion::Identity(); ///< Animator のローカル空間で抽出した 1 フレーム分の回転差。
    math::Vector3    worldDeltaPosition = math::Vector3::ZERO; ///< deltaPosition をワールド空間へ変換した値。速度制御へそのまま渡せる。
    math::Vector3    worldVelocity = math::Vector3::ZERO; ///< worldDeltaPosition / deltaTime。dt が 0 のフレームではゼロ。
    float            deltaTime = 0.0f; ///< この delta を生成したフレーム時間。Time::deltaTime では Animator が実際に進めた時間とずれるため明示的に渡す。
    bool             appliedByEngine = false; ///< エンジンが既に Transform / RigidBody へ適用済みなら true。ExtractOnly のときだけ false になり、移動の適用は Script の責任になる。
};

/// @brief オブジェクトの生存期間だけ有効な観測 ID。コピー先には新しい ID を発行する。
struct ScriptInspectionIdentity {
    /// @brief 新しい観測 ID を発行する。
    FBZZ_ENGINE_API ScriptInspectionIdentity();
    /// @brief コピー先には元の ID を引き継がず、新しい ID を発行する。
    FBZZ_ENGINE_API ScriptInspectionIdentity(const ScriptInspectionIdentity&);
    /// @brief 何もコピーしない。自身の観測 ID を保つ。
    /// @return 自身への参照。
    ScriptInspectionIdentity& operator=(const ScriptInspectionIdentity&) { return *this; }
    std::string value; ///< この Script 個体の生存期間にだけ有効な観測識別子。
};

/// @brief ゲームスクリプトの基底クラス。GameObject に取り付けられ、ライフサイクルとイベントのコールバックを受ける。
/// @note スレッド制約: Scene を所有するスレッドからだけ呼ぶ。
class Script {
public:
    /// @brief Inspector や診断が Script 個体を識別する観測 ID。個体の生存期間だけ有効。
    [[nodiscard]] const std::string& InspectionId() const { return m_inspectionIdentity.value; }
    /// @brief 実行中の障害で停止された Script か。
    [[nodiscard]] bool IsRuntimeFaulted() const { return m_runtimeFaulted; }
    /// @brief 仮想デストラクター。
    FBZZ_ENGINE_API virtual ~Script();

    /// @brief 同じ GameObject から T 型のコンポーネントを取得する。
    /// @return 無ければ nullptr。
    template<typename T>
    T* GetComponent() const;

    /// @brief 最初の実行可能な更新で 1 回だけ、OnStart より先に呼ばれる。
    virtual void OnAwake() {}
    /// @brief 全スクリプトの OnAwake の後、最初の更新の前に 1 回だけ呼ばれる。
    virtual void OnStart() {}
    /// @brief 実効的に有効になった (Script と GameObject の階層が共に有効) ときに呼ばれる。
    virtual void OnEnable() {}
    /// @brief 実効的に無効になったときに呼ばれる。
    virtual void OnDisable() {}
    /// @brief 描画フレームごと (可変 dt) に呼ばれる。
    virtual void OnUpdate() {}
    /// @brief OnUpdate の後、同じフレーム内で呼ばれる。
    virtual void OnLateUpdate() {}
    /// @brief Script が破棄されるときに呼ばれる。
    virtual void OnDestroy() {}
    /// @brief Scene View のギズモ描画時に呼ばれる。描画は gizmo 経由で行う。
    virtual void OnDrawGizmos() {}
    /// @brief 衝突が始まったフレームに呼ばれる。
    /// @param[in] info 衝突の相手と接触点。
    virtual void OnCollisionEnter(const CollisionInfo&) {}
    /// @brief 衝突が続いている間、呼ばれる。
    /// @param[in] info 衝突の相手と接触点。
    virtual void OnCollisionStay(const CollisionInfo&) {}
    /// @brief 衝突が終わったフレームに呼ばれる。
    /// @param[in] info 衝突の相手と接触点。
    virtual void OnCollisionExit(const CollisionInfo&) {}
    /// @brief トリガーへの侵入が始まったフレームに呼ばれる。
    /// @param[in] info トリガーの相手と接触点。
    virtual void OnTriggerEnter(const CollisionInfo&) {}
    /// @brief トリガー内にいる間、呼ばれる。
    /// @param[in] info トリガーの相手と接触点。
    virtual void OnTriggerStay(const CollisionInfo&) {}
    /// @brief トリガーから出たフレームに呼ばれる。
    /// @param[in] info トリガーの相手と接触点。
    virtual void OnTriggerExit(const CollisionInfo&) {}
    /// @brief NavMeshAgentComponent が目的地に到達したときに呼ばれる。
    virtual void OnNavMeshDestinationReached() {} ///< @note NavMeshAgentComponent が目的地に到達したとき
    /// @brief 目的地までのパスが見つからなかったときに呼ばれる。
    virtual void OnNavMeshPathFailed() {}          ///< @note 目的地までのパスが見つからなかったとき
    /// @brief NavMeshSensorComponent が対象を視界内に検知したときに呼ばれる。
    virtual void OnNavMeshTargetSpotted() {}       ///< @note NavMeshSensorComponent が対象を視界内に検知したとき
    /// @brief 検知していた対象を見失ったときに呼ばれる。
    virtual void OnNavMeshTargetLost() {}          ///< @note 検知していた対象を見失ったとき
    /// @brief AnimationClip の Event Track のイベントが発火したときに呼ばれる。
    /// @param[in] info イベント名・パラメーター・クリップ内の時刻。
    virtual void OnAnimationEvent(const AnimationEventInfo&) {}
    /// @note AnimatorComponent がルートモーションを抽出した直後に、同じフレーム内で呼ばれる。
    /// @note rootMotion.mode が None 以外なら毎フレーム発火する (delta がゼロでも呼ばれる)。
    /// @note ExtractOnly のときはエンジンが何も動かさないため、ここで移動を適用する。
    virtual void OnAnimatorMove(const RootMotionInfo&) {}
    /// @name エディター編集とシリアライズのコールバック
    /// @{
    virtual void Reset() {}
    /// @brief エディターで値が変更されたときに呼ばれる。
    virtual void OnValidate() {}
    /// @brief シリアライズの直前に呼ばれる。
    virtual void OnBeforeSerialize() {}
    /// @brief デシリアライズの直後に呼ばれる。
    virtual void OnAfterDeserialize() {}
    /// @}
    virtual void Reflect(IReflector&) {}
    /// @brief スクリプトの型名を返す。
    virtual const char* GetTypeName() const { return "Script"; }

    /// @note 型名から、その型の部分オブジェクトを指すポインタを返す。無ければ nullptr。
    /// @note GetScript<T>() / FindObjectsOfType<T>() が基底型やインターフェースで引けるのはこれによる。
    /// @note bool ではなく void* を返す。多重継承では派生の先頭番地と基底の番地が一致せず、
    /// @note 補正できるのは自分の型を知っている派生側だけなので、調整済みのポインタを返させる。
    /// @note 対象型が型名と基底ポインタ補正を明示できる場合だけ照合する。
    virtual void* FbzzAsType(std::string_view typeName) const
    {
        return typeName == "Script" ? const_cast<Script*>(this) : nullptr;
    }

    /// @note 型名による is-a 判定。継承鎖とインターフェースを辿り、1 つでも一致すれば true。
    [[nodiscard]] bool IsA(std::string_view typeName) const
    {
        return FbzzAsType(typeName) != nullptr;
    }

    /// @name 固定ステップ更新
    /// @{
    /// @note Phase::Physics と同じ固定タイムステップ (既定 60Hz) で、物理の直前に呼ばれる。
    /// @note フレームレートに関わらず 1 秒あたりの呼び出し回数が一定なので、力の加算や
    /// @note 移動量の積分はここへ置くと PC 性能で挙動が変わらない。
    /// @note 経過時間は time.DeltaTime() ではなく time.FixedDeltaTime() を使うこと。
    /// @note OnUpdate は描画フレームごと (可変 dt) なので、物理に効く処理を書くと環境で結果がずれる。
    virtual void OnFixedUpdate() {}
    /// @}

    /// @name 実行の前提
    /// @{
    /// @note このスクリプトが成立するために同じ GameObject へ必要なコンポーネント型名。
    /// @note ManagedScriptAdapter が managed `RequireComponentAttribute` の型名を返す。
    /// @note 返す名前は ComponentRegistry の serializedName (= 型名そのもの) と同じ綴り。

    /// @brief 同じ GameObject に必要なコンポーネント型名の一覧。
    /// @return ComponentRegistry の serializedName と同じ綴り。既定は空。
    virtual std::span<const std::string> RequiredComponents() const { return {}; }

    /// @note true を返すと Play 中でなくても ScriptSystem が回す。ManagedScriptAdapter が managed `ExecuteAlwaysAttribute` を反映する。
    /// @note 既定は false。編集中の実行はシーンの中身を書き換えるので、ゲームロジックが走ると
    /// @note 保存したシーンに遊んだ後の状態が入る。見た目を組み立てる用途だけ opt-in する。
    virtual bool ExecuteInEditMode() const { return false; }
    /// @}

    /// @name .sequence のコールバック
    /// @{
    /// @note EventTrack のキーを跨いだフレームで、時刻昇順に呼ばれる。逆再生と
    /// @note エディタのスクラブでは発火しない (演出の合図は巻き戻せないため)。

    /// @brief EventTrack のキーを跨いだときに呼ばれる。
    /// @param[in] info イベント名・パラメーター・シーケンスの時刻。
    virtual void OnSequenceEvent(const SequenceEventInfo&) {}
    /// @note wrapMode が Once のシーケンスが終端へ達し、復帰まで終えた直後に呼ばれる。
    virtual void OnSequenceFinished(const char*) {}

    /// @brief エディターで自分 (または祖先) が選択されているときだけ、OnDrawGizmos の後に呼ばれる。
    /// @note 描くのは gizmo 経由。Scene View の «Script Gizmos» が点いているときだけ呼ばれる。
    virtual void OnDrawGizmosSelected() {}

    /// @note 小さい値を先に配送し、同値は従来の個体順を保つ。teardown や物理通知の順序は変えない。
    virtual int ExecutionOrder() const { return 0; }

    bool enabled = true; ///< Script を実行してよいか。

    /// @note 状態を持たないプロキシは Script のメンバーにしない。`ScriptProxyFor<ScriptUIProxy>(script)` のように使う側が都度構築する (Script* だけを保持するため、構築は無料で挙動も同じ)。
    /// @note 以下の 2 つは Script 個体と同じ寿命で状態を持つので、メンバーとして残す。
    ScriptAssetProxy assets { this }; ///< 要求台帳の解放をデストラクターで Script の破棄時に行うため、メンバーに残す。
    GizmoProxy       gizmo;           ///< エンジンが OnDrawGizmos の前後に renderer を注入する状態を持つため、メンバーに残す。


    /// @note シェーダー記述子の取得。
    FBZZ_ENGINE_API const renderer::ShaderDescriptor* GetShaderDescriptor(std::string_view shaderPath) const;

    /// @note Engine の実行時コールバック共通経路
    FBZZ_ENGINE_API void SetContext(Scene* scene, GameObject* gameObject);
    /// @brief GameObject の階層有効状態も含めた実効 enabled を更新し、OnEnable / OnDisable を通知する。
    /// @note Script 自身の enabled だけを見ると、GameObject を無効化してもコールバックが動き続ける。
    FBZZ_ENGINE_API void SynchronizeEnabledState(bool gameObjectActive = true);
    /// @return Script 自体と Engine の要件検証で有効な場合は true。
    [[nodiscard]] bool IsContextEnabled() const { return enabled && !m_requirementsBlocked; }
    /// @brief Script 内の空参照によるアクセス違反を Editor プロセスへ伝播させない共通入口。
    /// @note C++ の nullptr 参照は例外ではなく通常の try/catch では保護できない。すべての実行時コールバックをここへ通し、問題の Script だけを停止する。
    FBZZ_ENGINE_API bool ExecuteCallback(void (Script::*callback)(), const char* callbackName);
    /// @brief 衝突情報を渡す callback を、障害を捕捉して実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡す衝突情報。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。障害が起きたら false で、この Script だけを停止する。
    FBZZ_ENGINE_API bool ExecuteCallback(void (Script::*callback)(const CollisionInfo&),
                         const CollisionInfo& info,
                         const char* callbackName);
    /// @brief アニメーションイベントを渡す callback を、障害を捕捉して実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡すイベント情報。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteCallback(void (Script::*callback)(const AnimationEventInfo&),
                         const AnimationEventInfo& info);
    /// @brief ルートモーションを渡す callback を、障害を捕捉して実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡す移動量。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteCallback(void (Script::*callback)(const RootMotionInfo&),
                         const RootMotionInfo& info);
    /// @brief シーケンスイベントを渡す callback を、障害を捕捉して実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡すイベント情報。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteCallback(void (Script::*callback)(const SequenceEventInfo&),
                         const SequenceEventInfo& info);
    /// @brief 文字列引数を渡す callback を、障害を捕捉して実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] argument callback へ渡す文字列。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteCallback(void (Script::*callback)(const char*),
                         const char* argument,
                         const char* callbackName);
    /// @brief 任意の関数を、障害を捕捉して実行する。
    /// @param[in] function 実行する関数。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteCallback(const std::function<void()>& function, const char* callbackName);
    /// @note 既知 callback は明示 kind を渡す。互換入口は UNKNOWN として記録する。
    /// @see https://eel.is/c++draft/expr.eq#5.3 仮想メンバー関数ポインターの等値比較は unspecified。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(void (Script::*callback)(), ScriptCallbackKind kind, const char* callbackName);
    /// @brief 衝突情報を渡す callback を、計測しながら実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡す衝突情報。
    /// @param[in] kind 計測の種別。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(void (Script::*callback)(const CollisionInfo&), const CollisionInfo& info, ScriptCallbackKind kind, const char* callbackName);
    /// @brief アニメーションイベントを渡す callback を、計測しながら実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡すイベント情報。
    /// @param[in] kind 計測の種別。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(void (Script::*callback)(const AnimationEventInfo&), const AnimationEventInfo& info, ScriptCallbackKind kind, const char* callbackName);
    /// @brief シーケンスイベントを渡す callback を、計測しながら実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡すイベント情報。
    /// @param[in] kind 計測の種別。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(void (Script::*callback)(const SequenceEventInfo&), const SequenceEventInfo& info, ScriptCallbackKind kind, const char* callbackName);
    /// @brief 文字列引数を渡す callback を、計測しながら実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] argument callback へ渡す文字列。
    /// @param[in] kind 計測の種別。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(void (Script::*callback)(const char*), const char* argument, ScriptCallbackKind kind, const char* callbackName);
    /// @brief ルートモーションを渡す callback を、計測しながら実行する。
    /// @param[in] callback 実行する Script のメンバー関数。
    /// @param[in] info callback へ渡す移動量。
    /// @param[in] kind 計測の種別。
    /// @param[in] callbackName 診断に使う callback 名。
    /// @return 正常に完了したら true。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(void (Script::*callback)(const RootMotionInfo&), const RootMotionInfo& info, ScriptCallbackKind kind, const char* callbackName);
    /// @note 明示した種別を一度だけ計測し、障害を受信側 Script に帰属させる。
    FBZZ_ENGINE_API bool ExecuteProfiledCallback(const std::function<void()>& function, ScriptCallbackKind kind, const char* callbackName);
    /// @brief OnAwake 前と同じ状態へ戻す。Play の開始・停止をまたぐときに ScriptSystem が呼ぶ。
    /// @note 編集中に積んだ OnEnable 済みフラグを Play へ持ち越すと、Play 開始直後に「前のセッションの続き」が発火する。
    FBZZ_ENGINE_API void ResetLifecycleState();
    /// @note 必須設定不足の停止は enabled を戻すだけでは解除しない。再生し直して検証する。
    void BlockForMissingRequirements()
    {
        m_requirementsBlocked = true;
        enabled = false;
    }
    /// @brief 必須設定の不足で停止されているか。
    [[nodiscard]] bool RequirementsBlocked() const { return m_requirementsBlocked; }
    /// @brief 物理 World への非所有参照を設定する。GetPhysicsWorld が返す。
    /// @param[in] world 非所有。Play の物理 World が無ければ nullptr。
    FBZZ_ENGINE_API static void SetPhysicsWorld(physics::World* world);
    /// @note 実行主体が設定した非所有参照。Play の物理 World が未接続なら nullptr。
    [[nodiscard]] FBZZ_ENGINE_API static physics::World* GetPhysicsWorld();
    /// @brief 今のスクリプト実行が Play セッション中か。`app.IsPlaying()` の実体。
    /// @note 静的なのは、編集中も走るスクリプトは自分がどちらのモードに居るか知る必要があるが Script は SceneManager を知らないため。実行主体である ScriptSystem が毎フレーム書く。
    FBZZ_ENGINE_API static void SetInPlayMode(bool inPlayMode);
    /// @brief 今のスクリプト実行が Play セッション中か。
    [[nodiscard]] FBZZ_ENGINE_API static bool IsInPlayMode();

    using PrefabInstantiateFn = std::function<bool(Scene&, const std::string&, std::vector<EntityID>&)>;
    /// @brief Prefab 生成を実装へ橋渡しするコールバックを登録する。
    /// @param[in] fn 登録する関数。
    FBZZ_ENGINE_API static void SetPrefabInstantiationCallback(PrefabInstantiateFn fn);
    /// @note 注入経路の任意の Scene 変更を、連続生成の索引再利用から保護するための判定。
    [[nodiscard]] FBZZ_ENGINE_API static bool HasPrefabInstantiationCallback();
    /// @brief Prefab を Scene へ生成する。
    /// @param[in] scene 生成先の Scene。
    /// @param[in] path Prefab のパス。
    /// @param[out] roots 生成された根 Entity。
    /// @return 生成に成功したら true。
    FBZZ_ENGINE_API static bool InstantiatePrefab(Scene& scene, const std::string& path, std::vector<EntityID>& roots);
    /// @}

protected:

    Scene*      m_scene      = nullptr; ///< 実行中の Script が操作するシーンの非所有参照。
    GameObject* m_gameObject = nullptr; ///< この Script を所有する GameObject の非所有参照。
    bool        m_runtimeFaulted = false; ///< アクセス違反後は同じ Script を毎フレーム呼ばず、Play を継続できるようにする。

private:
    /// @brief この Script が開始した音声のループを停止して解放する。
    FBZZ_ENGINE_API void ReleaseOwnedAudioLoops();
    /// @brief ScriptEventBus の購読をこの Script 単位で一括解除する。
    void CancelEventSubscriptions();
    /// @note 引数型ごとの入口を保ち、SEH の後に managed 障害ラッチを確認して一度だけ計測を確定する。
    template<typename Argument, typename Callback>
    bool ExecuteProfiledCallbackWithArgument(Callback callback, const Argument& argument,
                                             ScriptCallbackKind kind, const char* callbackName);
    std::vector<std::weak_ptr<audio::VoiceLifetime>> m_ownedAudioLoops; ///< Script の停止時に解除するループ音声の生存状態への弱参照列。
    ScriptInspectionIdentity m_inspectionIdentity; ///< Script の生存期間に一致する Inspector・診断用の識別子。
    bool m_requirementsBlocked = false; ///< 前提コンポーネント等が不足し、実行の開始を止めているか。
    friend class ScriptProfiler;
    friend struct ScriptInputProxy;
    friend struct ScriptTimeProxy;
    friend struct ScriptColliderProxy;
    friend struct ScriptAudioProxy;
    friend struct ScriptCameraProxy;
    friend struct ScriptMaterialProxy;
    friend class MaterialInstance;
    friend struct ScriptParticleProxy;
    friend struct ScriptFlowFieldProxy;
    friend struct ScriptPatrolProxy;
    friend struct ScriptTrailProxy;
    friend struct ScriptMeshTrailProxy;
    friend struct ScriptSceneProxy;
    friend struct ScriptAnimatorProxy;
    friend struct ScriptUIProxy;
    friend struct ScriptNavigationProxy;
    friend struct ScriptMeshProxy;
    friend struct ScriptIKProxy;
    friend struct ScriptWaterProxy;
    friend struct ScriptTerrainProxy;
    friend struct ScriptMotionWarpProxy;
    friend struct ScriptSequenceProxy;
    friend struct ScriptSpringBoneProxy;
    friend struct ScriptJointProxy;

    bool m_enableStateInitialized = false; ///< 有効状態の最初の通知または記録を済ませたか。
    bool m_lastEnabled = true; ///< 前回の有効状態。状態の変化を検出するために保持する。
    static physics::World*     s_physicsWorld; ///< 物理クエリーなどが使う現在の World の非所有参照。
    FBZZ_ENGINE_API static bool                s_inPlayMode; ///< Script が Play セッションで実行中か。
    FBZZ_ENGINE_API static PrefabInstantiateFn s_instantiateFn; ///< 現在のホストから登録されたプレファブ生成処理。
};

/// @brief 状態を持たないプロキシを Script から都度構築する。`ScriptProxyFor<ScriptUIProxy>(script).SetText(...)` のように使う。
/// @tparam Proxy `Script*` だけを保持するプロキシ型 (ScriptUIProxy など)。使う側が個別ヘッダーを include する。
/// @note プロキシは Script* しか持たないので、構築は無料で Script のメンバーだったころと挙動が同じ。状態を持つ debug / memory / assets / gizmo は Script のメンバーのまま使う。
/// @note const な Script からも使えるよう const_cast する。元のメンバーも内部で非 const の Script* を保持していたため、権限は広がらない。
/// @{
template<typename Proxy>
[[nodiscard]] inline Proxy ScriptProxyFor(Script& script) { return Proxy{&script}; }
/// @brief const な Script からプロキシを作る。
/// @tparam Proxy 作るプロキシの型。
/// @param[in] script 対象の Script。
template<typename Proxy>
[[nodiscard]] inline Proxy ScriptProxyFor(const Script& script) { return Proxy{const_cast<Script*>(&script)}; }
/// @brief ポインターからプロキシを作る。
/// @tparam Proxy 作るプロキシの型。
/// @param[in] script 対象の Script。
template<typename Proxy>
[[nodiscard]] inline Proxy ScriptProxyFor(Script* script) { return Proxy{script}; }
/// @brief const なポインターからプロキシを作る。
/// @tparam Proxy 作るプロキシの型。
/// @param[in] script 対象の Script。
template<typename Proxy>
[[nodiscard]] inline Proxy ScriptProxyFor(const Script* script) { return Proxy{const_cast<Script*>(script)}; }
/// @}

/// @brief Script / ScriptSceneProxy が完全型になったここで定義する。
/// @note `object()` は `ScriptProxyFor<ScriptSceneProxy>(owner)` (Script* だけを持つ都度構築のプロキシ)、`Get()` は `GetScript<T>` のテンプレート定義 (Scene.hpp 末尾) を必要とするため、宣言と分けてここへ置く。
template<typename T>
inline GameObject* Ref<T>::object() const
{
    if (!owner) {
        return nullptr;
    }
    // スクリプトのシーン参照から EntityRef を解決する。
    return ref.Resolve(ScriptProxyFor<ScriptSceneProxy>(owner));
}

template<typename T>
inline T* Ref<T>::Get() const
{
    GameObject* go = object();
    if (!go) {
        return nullptr;
    }
    if constexpr (std::is_same_v<T, GameObject>) {
        return go;
    }
    else if constexpr (detail::kIsScriptQueryable<T>)
        // Script 派生と横断インターフェースは同じ取得経路を使う。
        return ScriptProxyFor<ScriptSceneProxy>(owner).template GetScript<T>(go);
    else
        // それ以外はコンポーネント。GameObject を完全型にしないで済むよう
        // プロキシ経由で引く (Script.hpp は GameObject.hpp を include していない)。
        return ScriptProxyFor<ScriptSceneProxy>(owner).template GetComponent<T>(go);
}

} // namespace fbzz::scene
