/// @file    ManagedScriptAdapter.hpp
/// @brief   既存 Script の lifecycle と反射を managed 個体へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <string>
#include <vector>

namespace fbzz::scene {

class ManagedScriptRuntime;

/// @brief managed Script のフィールド 1 つの定義 (Inspector と保存の記述)。
struct ManagedFieldDescriptor {
    std::string name; ///< Inspector と保存データのフィールドを識別するキー。
    ManagedValueKind kind = ManagedValueKind::NONE; ///< フィールドの値を橋渡し ABI で表す型の分類。
    uint32_t flags = 0; ///< Inspector・保存・再読み込みで扱うフィールド属性のビット集合。
    std::string label; ///< Inspector に表示するフィールドの表示名。
    std::string schemaJson; ///< 複合フィールドの構成や型を渡す JSON スキーマ。
    std::vector<std::string> previousKeys; ///< 既存保存データの読み替えに使う以前のフィールドキー。
    float minimum = 0; ///< 範囲付きのフィールドが受け付ける下限。
    float maximum = 0; ///< 範囲付きのフィールドが受け付ける上限。
};

/// @brief managed Script のフィールド 1 つの現在値。
struct ManagedFieldValue {
    std::string name; ///< Inspector と保存データのフィールドを識別するキー。
    ManagedBridgeReply value; ///< Managed Host が返したフィールドの型と値のパケット。
    std::string text; ///< ABI パケットに直接収まらないフィールドの文字列表現。
};

/// @brief managed (C#) の Script 個体を、ネイティブの Script として扱うための橋渡し。各コールバックを managed 側へ転送する。
class ManagedScriptAdapter final : public Script {
public:
    /// @brief managed 個体に対応するアダプターを作る。
    /// @param[in,out] runtime 呼び出し先のランタイム。アダプターより長く生存すること。
    /// @param[in] typeName managed の型名。
    /// @param[in] generation 個体を作ったときのランタイム世代。
    /// @param[in] instanceId managed 側の個体 ID。
    /// @param[in] ownerId 所有する GameObject の ID。
    /// @param[in] executeAlways 編集中も OnUpdate などを呼ぶか。
    /// @param[in] savedScriptId 保存 ID。
    FBZZ_ENGINE_API ManagedScriptAdapter(ManagedScriptRuntime& runtime, std::string typeName, uint64_t generation,
                         uint64_t instanceId, uint64_t ownerId, bool executeAlways, std::string savedScriptId);
    /// @brief managed 個体を退役させ、アダプターを破棄する。
    FBZZ_ENGINE_API ~ManagedScriptAdapter() override;
    /// @brief managed の型名を返す。
    const char* GetTypeName() const override { return m_typeName.c_str(); }
    /// @brief 編集モードでも更新するかを返す。
    bool ExecuteInEditMode() const override { return m_executeAlways; }
    /// @brief 実行順を返す。小さいほど先に実行する。
    int ExecutionOrder() const override { return m_executionOrder; }
    /// @brief 依存するコンポーネントの型名を返す。
    std::span<const std::string> RequiredComponents() const override { return m_requiredComponents; }
    /// @brief managed 側の OnAwake を呼ぶ。生成の直後に 1 度だけ呼ばれる。
    FBZZ_ENGINE_API void OnAwake() override;
    /// @brief managed 側の OnStart を呼ぶ。最初の更新の前に 1 度に呼ばれる。
    FBZZ_ENGINE_API void OnStart() override;
    /// @brief managed 側の OnEnable を呼ぶ。有効になったときに呼ばれる。
    FBZZ_ENGINE_API void OnEnable() override;
    /// @brief managed 側の OnDisable を呼ぶ。無効になったときに呼ばれる。
    FBZZ_ENGINE_API void OnDisable() override;
    /// @brief managed 側の OnUpdate を呼ぶ。毎フレームに呼ばれる。
    FBZZ_ENGINE_API void OnUpdate() override;
    /// @brief managed 側の OnFixedUpdate を呼ぶ。固定刻みの物理更新ごとに呼ばれる。
    FBZZ_ENGINE_API void OnFixedUpdate() override;
    /// @brief managed 側の OnLateUpdate を呼ぶ。通常の更新の後に呼ばれる。
    FBZZ_ENGINE_API void OnLateUpdate() override;
    /// @brief managed 側の OnDestroy を呼ぶ。破棄されるときに呼ばれる。
    FBZZ_ENGINE_API void OnDestroy() override;
    /// @brief managed 側の Reset を呼ぶ。リセットされたときに呼ばれる。
    FBZZ_ENGINE_API void Reset() override;
    /// @brief managed 側の OnValidate を呼ぶ。値が検証されるときに呼ばれる。
    FBZZ_ENGINE_API void OnValidate() override;
    /// @brief managed 側の OnBeforeSerialize を呼ぶ。保存の直前に呼ばれる。
    FBZZ_ENGINE_API void OnBeforeSerialize() override;
    /// @brief managed 側の OnAfterDeserialize を呼ぶ。読み込みの直後に呼ばれる。
    FBZZ_ENGINE_API void OnAfterDeserialize() override;
    /// @brief managed 側の OnDrawGizmos を呼ぶ。ギズモの描画時に呼ばれる。
    FBZZ_ENGINE_API void OnDrawGizmos() override;
    /// @brief managed 側の OnDrawGizmosSelected を呼ぶ。選択中のギズモの描画時に呼ばれる。
    FBZZ_ENGINE_API void OnDrawGizmosSelected() override;
    /// @brief managed 側の OnCollisionEnter を呼ぶ。
    /// @param[in] collision 衝突の開始の情報。
    FBZZ_ENGINE_API void OnCollisionEnter(const CollisionInfo& collision) override;
    /// @brief managed 側の OnCollisionStay を呼ぶ。
    /// @param[in] collision 衝突の継続の情報。
    FBZZ_ENGINE_API void OnCollisionStay(const CollisionInfo& collision) override;
    /// @brief managed 側の OnCollisionExit を呼ぶ。
    /// @param[in] collision 衝突の終了の情報。
    FBZZ_ENGINE_API void OnCollisionExit(const CollisionInfo& collision) override;
    /// @brief managed 側の OnTriggerEnter を呼ぶ。
    /// @param[in] collision トリガーへの進入の情報。
    FBZZ_ENGINE_API void OnTriggerEnter(const CollisionInfo& collision) override;
    /// @brief managed 側の OnTriggerStay を呼ぶ。
    /// @param[in] collision トリガー内の滞在の情報。
    FBZZ_ENGINE_API void OnTriggerStay(const CollisionInfo& collision) override;
    /// @brief managed 側の OnTriggerExit を呼ぶ。
    /// @param[in] collision トリガーからの退出の情報。
    FBZZ_ENGINE_API void OnTriggerExit(const CollisionInfo& collision) override;
    /// @brief managed 側の OnAnimationEvent を呼ぶ。
    /// @param[in] info アニメーションイベントの情報。
    FBZZ_ENGINE_API void OnAnimationEvent(const AnimationEventInfo& info) override;
    /// @brief managed 側の OnAnimatorMove を呼ぶ。
    /// @param[in] info ルートモーションの情報。
    FBZZ_ENGINE_API void OnAnimatorMove(const RootMotionInfo& info) override;
    /// @brief managed 側の OnSequenceEvent を呼ぶ。
    /// @param[in] info シーケンスイベントの情報。
    FBZZ_ENGINE_API void OnSequenceEvent(const SequenceEventInfo& info) override;
    /// @brief managed 側の OnSequenceFinished を呼ぶ。
    /// @param[in] sequenceName 終了したシーケンスの名前。
    FBZZ_ENGINE_API void OnSequenceFinished(const char* sequenceName) override;
    /// @brief managed 側の OnNavMeshDestinationReached を呼ぶ。目的地に着いたときに呼ばれる。
    FBZZ_ENGINE_API void OnNavMeshDestinationReached() override;
    /// @brief managed 側の OnNavMeshPathFailed を呼ぶ。経路探索に失敗したときに呼ばれる。
    FBZZ_ENGINE_API void OnNavMeshPathFailed() override;
    /// @brief managed 側の OnNavMeshTargetSpotted を呼ぶ。対象を見つけたときに呼ばれる。
    FBZZ_ENGINE_API void OnNavMeshTargetSpotted() override;
    /// @brief managed 側の OnNavMeshTargetLost を呼ぶ。対象を見失ったときに呼ばれる。
    FBZZ_ENGINE_API void OnNavMeshTargetLost() override;
    /// @brief 設定フィールドを Reflector へ登録する。保存と Inspector の値は managed 個体との間で受け渡す。
    /// @param[in,out] reflector 項目を登録する Reflector。
    FBZZ_ENGINE_API void Reflect(IReflector& reflector) override;
    /// @brief 設定フィールドの値を読み取り専用で Reflector へ投影する。
    /// @param[in,out] reflector 値を受け取る相手。
    /// @note FieldInfo の値だけを投影し、Inspector の変更を managed 個体へ書き戻さない。
    FBZZ_ENGINE_API void ReflectReadOnly(IReflector& reflector);
    /// @brief 保存のために設定フィールドを Reflector へ書き出す。
    /// @param[in,out] reflector 書き出し先。
    /// @param[out] diagnostic 失敗の診断。
    /// @param[in] invokeCallbacks true なら保存コールバックを呼ぶ。
    /// @note 保存 callback・設定の検証・取得に失敗した場合は false と診断を返す。既に停止した個体の callback は再実行しない。
    FBZZ_ENGINE_API bool ReflectForSerialization(IReflector& reflector, std::string& diagnostic, bool invokeCallbacks = true);

    /// @brief Managed ホスト上の読み込み世代を返す。
    [[nodiscard]] uint64_t Generation() const { return m_generation; }
    /// @brief Managed 側の実体の世代内識別子を返す。
    [[nodiscard]] uint64_t InstanceId() const { return m_instanceId; }
    /// @brief Managed ホストのスコープで照合する所有者 ID を返す。
    [[nodiscard]] uint64_t OwnerId() const { return m_ownerId; }
    /// @brief シーン保存で Script を識別する ID を返す。
    [[nodiscard]] const std::string& SavedScriptId() const { return m_savedScriptId; }
    /// @brief 保存参照の寿命を識別する値を返す。
    [[nodiscard]] const std::string& ReferenceBirth() const { return m_referenceBirth; }
    /// @brief この Script 型の設定フィールドの記述を返す。
    [[nodiscard]] const std::vector<ManagedFieldDescriptor>& Fields() const { return m_fields; }
    /// @brief 個体を停止させた最初の失敗の診断を返す。
    /// @note 個体を停止させた最初の失敗。別個体の dispatch や観測では上書きしない。
    [[nodiscard]] const std::string& FaultDiagnostic() const { return m_faultDiagnostic; }
    /// @brief 実行再開に失敗したときの診断を返す。
    [[nodiscard]] const std::string& ResumeDiagnostic() const { return m_resumeDiagnostic; }
    /// @brief 所有する Scene と GameObject にまだ接続できているか返す。
    [[nodiscard]] FBZZ_ENGINE_API bool HasLiveContext() const;
    /// @brief 所有する Scene と GameObject への接続を確かめ直す。
    /// @return 接続できたら true。
    FBZZ_ENGINE_API bool RefreshOwnerBinding();
    enum class SettingsValidationPurpose : uint32_t { RUNTIME = 0, SNAPSHOT = 1, AUTHORING = 2 };
    /// @brief 設定の JSON が現在の型に合うか検証する。
    /// @param[in] json 検証する設定。
    /// @param[in] purpose 検証の目的。
    /// @param[in] rebindReferences 付け替える参照のキー。
    /// @note Authoring は未完成の必須参照を許容する。Runtime は開始・候補公開前の必須参照生存を要求する。
    FBZZ_ENGINE_API bool ValidateSettingsJson(std::string_view json, SettingsValidationPurpose purpose = SettingsValidationPurpose::RUNTIME,
        const std::vector<std::string>& rebindReferences = {});
    /// @brief フィールドが持つ参照が生存しているか検証する。
    /// @return 問題が無ければ true。
    FBZZ_ENGINE_API bool ValidateReferences();
    /// @brief 保存から復元した未解決のコンポーネント参照を接続する。
    /// @return 接続できたら true。
    /// @note Scene の全 entry 構築後、ディスクから復元した未解決 ComponentRef だけを明示的に接続する。
    FBZZ_ENGINE_API bool ResolveSavedComponentReferences();
    /// @brief Managed 側のフィールドを既定値で初期化する。
    /// @return 初期化できたら true。
    FBZZ_ENGINE_API bool InitializeFields();
    /// @brief Managed 側のフィールドの値を取り出す。
    /// @param[out] fields 取り出した値。
    /// @param[in] includeReloadState true なら再読み込み用の状態も含める。
    /// @return 取り出せたら true。
    FBZZ_ENGINE_API bool CaptureFields(std::vector<ManagedFieldValue>& fields, bool includeReloadState = false);
    /// @brief 設定の現在値を JSON で取得する。
    /// @param[out] json 設定の JSON。
    /// @note 設定・観測・path 別の exact 参照 identity を callback や保存 codec 投影なしで取得する。
    FBZZ_ENGINE_API bool ReadSettingsSnapshot(std::string& json);
    /// @brief 設定のうちコレクション 1 ページ分を JSON で取得する。
    /// @param[in] path 対象のフィールドのパス。
    /// @param[in] start 先頭の要素の位置。
    /// @param[in] count 取得する要素数。
    /// @param[out] json ページの JSON。
    /// @note 表示中のページの読み取りでは、親コレクション全体のハッシュやコピーを行わない。
    FBZZ_ENGINE_API bool ReadSettingsPage(std::string_view path, uint64_t start, uint32_t count, std::string& json);
    /// @brief 設定の編集セッションを開く。
    /// @param[out] sessionId セッションの ID。
    /// @param[out] revision 開いた時点の設定の版。
    FBZZ_ENGINE_API bool OpenSettingsEdit(uint64_t& sessionId, std::string& revision);
    /// @brief 設定の編集セッションを閉じる。
    /// @param[in] sessionId 閉じるセッションの ID。
    /// @param[in] retainPrepared true なら準備済みの値を残す。
    FBZZ_ENGINE_API void CloseSettingsEdit(uint64_t sessionId, bool retainPrepared = false);
    /// @brief 設定の版番号を取得する。
    /// @param[out] revision 版番号。
    /// @note Host 経由の設定変更のみを数える。ユーザー callback 内の直接 field 変更は検出しない。
    FBZZ_ENGINE_API bool ReadSettingsRevision(uint64_t& revision);
    /// @brief 作り直した Managed 側の実体を確定してアダプターへ接続する。
    /// @param[in] generation 読み込み世代。
    /// @param[in] instanceId 実体の識別子。
    /// @param[in] fields 設定フィールドの記述。
    /// @param[in] preserveLifecycle true ならライフサイクルの進行状態を保つ。
    FBZZ_ENGINE_API void CommitInstance(uint64_t generation, uint64_t instanceId, std::vector<ManagedFieldDescriptor> fields,
                        bool preserveLifecycle = false);

private:
    /// @brief 設定フィールドを Reflector へ読み書きする。
    /// @param[in,out] reflector 読み書きの相手。
    /// @param[in] write true なら Reflector の値を Managed 側へ書く。
    /// @param[out] diagnostic 失敗の診断。不要なら nullptr。
    FBZZ_ENGINE_API bool ReflectFields(IReflector& reflector, bool write, std::string* diagnostic = nullptr);
    /// @brief コールバックを Managed 側へ配送する。
    /// @param[in] callback 呼ぶコールバック。
    FBZZ_ENGINE_API void Invoke(ManagedCallback callback);
    /// @brief 衝突の情報を付けてコールバックを配送する。
    /// @param[in] callback 呼ぶコールバック。
    /// @param[in] collision 衝突の情報。
    FBZZ_ENGINE_API void InvokeCollision(ManagedCallback callback, const CollisionInfo& collision);
    /// @brief 直近の失敗を記録し、個体を停止させる。
    FBZZ_ENGINE_API void RecordFault();
    ManagedScriptRuntime& m_runtime; ///< Managed Host と通信するランタイムへの非所有参照。
    std::string m_typeName; ///< このアダプターが実行する Managed Script 型の名前。
    std::string m_savedScriptId; ///< シーン保存や復元で同じ Script を識別する ID。
    std::string m_referenceBirth; ///< Reload は元 adapter の寿命を保ち、実際の add/redo は新しい寿命を持つ。
    uint64_t m_generation; ///< Managed Host 上で実体を識別する読み込み世代。
    uint64_t m_instanceId; ///< Managed Host 上の Script 実体の世代内識別子。
    uint64_t m_ownerId; ///< Managed Host のスコープで照合する所有者 ID。
    bool m_executeAlways; ///< 編集モードでも実行する Script かどうか。
    int m_executionOrder = 0; ///< 同じ実行段階で Script を呼ぶ順序。
    std::vector<std::string> m_requiredComponents; ///< 生存・実行の前提として確認するコンポーネント型名の列。
    bool m_managedAwoken = false; ///< Managed 側の Awake を呼び出したか。
    bool m_managedStarted = false; ///< Managed 側の Start を呼び出したか。
    bool m_connectionsActive = false; ///< この実体の入力・イベント購読が有効か。
    std::vector<ManagedFieldDescriptor> m_fields; ///< この Script 型の設定値を編集・保存するためのフィールド記述。
    std::string m_faultDiagnostic; ///< Script の実行停止を引き起こした診断。
    std::string m_resumeDiagnostic; ///< 実行再開時に呼び出し元へ伝える診断。
    Scene* m_boundScene = nullptr; ///< Script 所有者の現在のシーンを照合する非所有参照。
    GameObject* m_boundObject = nullptr; ///< Script が結び付いた GameObject の非所有参照。
    uint64_t m_contextSceneGeneration = 0; ///< バインド済みシーンが作り直されていないか検証する世代。
    EntityID m_contextEntity; ///< バインド済み GameObject を再解決する世代付き ID。
    uint64_t m_objectId = 0; ///< ネイティブのオブジェクト表から所有者を引く実行時 ID。
    friend class ManagedScriptRuntime;
};

}
