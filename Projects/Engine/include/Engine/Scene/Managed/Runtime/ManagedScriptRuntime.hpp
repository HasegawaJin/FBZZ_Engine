/// @file    ManagedScriptRuntime.hpp
/// @brief   CoreCLR の常駐 Host とプロジェクト Script 世代の所有。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <Engine/Reflection/References/ObjectReference.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

class Scene;
class Script;
class ManagedScriptAdapter;
struct CollisionInfo;
struct AnimationEventInfo;
struct RootMotionInfo;
struct SequenceEventInfo;
struct EntityID;
struct ScriptDebugDrawCommand;

/// @brief 登録済みの所有コールバックを 1 回呼ぶための引数。
struct ManagedOwnedInvocation {
    ManagedCallback callback = ManagedCallback::EVENT; ///< 呼ぶコールバック。EVENT か JOB だけを受け付ける。
    uint64_t token = 0; ///< 所有トークン。
    std::string_view payload; ///< 渡す文字列。
    float progress = 0.0f; ///< 進行度。
    bool completed = false; ///< 完了済みか。
    bool nativeSequence = false; ///< ネイティブのシーケンスから呼ぶか。
};

/// @brief C# ゲームスクリプトを実行する Managed ランタイムの窓口。アセンブリの読み込み・世代管理・コールバック配送を担う。
/// @note Editor のメインスレッドだけが使用する。Unload は Scene 破棄前。destructor は managed コードを呼ばず CoreCLR はプロセス常駐。
class ManagedScriptRuntime {
public:
    /// @brief 唯一のランタイムを返す。
    FBZZ_ENGINE_API static ManagedScriptRuntime& Instance();
    /// @brief ランタイムを破棄する。
    FBZZ_ENGINE_API ~ManagedScriptRuntime();
    /// @brief Managed ホストを初期化する。
    /// @param[in] hostDirectory ホストの配置ディレクトリ。
    /// @return 初期化できたら true。
    FBZZ_ENGINE_API bool Initialize(const std::filesystem::path& hostDirectory);
    /// @brief ゲームアセンブリを読み込み、スクリプト型を公開する。
    /// @param[in] gameAssemblyPath ゲームアセンブリのパス。
    /// @param[in] internalMode true なら内部用モードで読む。
    /// @return 読み込めたら true。
    FBZZ_ENGINE_API bool Load(const std::filesystem::path& gameAssemblyPath, bool internalMode = false);
    /// @brief ゲームアセンブリを再読み込みし、Scene のスクリプト個体を新しい世代へ移す。
    /// @param[in,out] scene 対象の Scene。
    /// @param[in] gameAssemblyPath ゲームアセンブリのパス。
    /// @param[in] internalMode true なら内部用モードで読む。
    /// @return 切り替えられたら true。失敗時は現在の世代を保つ。
    /// @note Edit 中だけ呼ぶ。全候補の復元後に切り替え、別 Scene/Undo/preview が保持する旧世代は最後の Adapter 解放時に退役する。
    FBZZ_ENGINE_API bool Reload(Scene& scene, const std::filesystem::path& gameAssemblyPath, bool internalMode = false);
    /// @brief Scene の Managed 個体とカタログを解除する。
    /// @param[in] scene 対象の Scene。nullptr なら全体を解除する。
    /// @note 指定 Scene の個体と catalog を解除する。別 Scene/Undo/preview が保持する個体は解放まで旧世代を所有する。
    FBZZ_ENGINE_API void Unload(Scene* scene = nullptr);
    /// @brief ランタイムを終了する。
    /// @note 全 Scene の Unload 後、main が戻る前にだけ呼ぶ。Host の参照を解放し CoreCLR/hostfxr は停止・解放しない。
    /// @return 生存 Adapter、project 世代、実行中 callback があれば false。
    FBZZ_ENGINE_API bool Shutdown();
    /// @brief ゲームアセンブリを読み込み済みか返す。
    [[nodiscard]] FBZZ_ENGINE_API bool IsLoaded() const;
    /// @brief 候補の準備が GC 完了待ちか返す。
    /// @note 最後の候補準備が GC 完了待ちのときだけ true。現在の世代と Adapter は未変更。
    [[nodiscard]] FBZZ_ENGINE_API bool IsCollectionPending() const;
    /// @brief 直近の失敗の診断メッセージを返す。
    [[nodiscard]] FBZZ_ENGINE_API const std::string& LastDiagnostic() const;
    /// @brief Managed へのコールバック配送が実行中でないか返す。
    [[nodiscard]] FBZZ_ENGINE_API bool IsDispatchIdle() const;
    /// @brief 現在適用中の世代 ID を返す。
    [[nodiscard]] FBZZ_ENGINE_API uint64_t GetAppliedGeneration() const;
    /// @brief 適用中の世代を保持して寿命を延ばす。
    /// @return 現世代の owned lease を取得し世代 ID を返す。失敗は 0。呼び出しごとに release が必要。
    [[nodiscard]] FBZZ_ENGINE_API uint64_t RetainAppliedGeneration();
    /// @brief 保持済みの世代を適用中の世代として選び直す。
    /// @param[in] generation RetainAppliedGeneration で得た世代 ID。
    /// @return 選べたら true。
    /// @note 保持済みの factory/catalog 選択だけを戻す。既存 Script/CLR 個体を生成・復元・置換しない。
    FBZZ_ENGINE_API bool ActivateRetainedGeneration(uint64_t generation);
    /// @brief 保持した世代から Play 用の新しい世代を作る。
    /// @param[in] originalGeneration 元の世代 ID。
    /// @return 作れたら true。
    /// @note 保持した assembly を新 ALC 世代へ読み、Play clone の factory だけを選択する。失敗で元の個体・選択・lease は未変更。
    FBZZ_ENGINE_API bool ForkRetainedGenerationForPlay(uint64_t originalGeneration);
    /// @brief 保持した世代を手放す。
    /// @param[in] generation 手放す世代 ID。
    /// @note active または生存 Adapter が所有する世代を解放時に退役しない。
    FBZZ_ENGINE_API void ReleaseRetainedGeneration(uint64_t generation);
    /// @brief スクリプト型のソース情報を JSON で返す。
    /// @param[in] typeKey スクリプト型のキー。
    [[nodiscard]] FBZZ_ENGINE_API std::string GetTypeSourcesJson(std::string_view typeKey) const;
    /// @brief スクリプト型のフィールドのスキーマを JSON で返す。
    /// @param[in] typeKey スクリプト型のキー。
    /// @note スキーマの受動的な既定値だけを返す。カタログ照会では managed Adapter やユーザーコンストラクターを実行しない。
    [[nodiscard]] FBZZ_ENGINE_API std::string GetTypeSchemaJson(std::string_view typeKey) const;
    /// @brief Script に対応する Adapter を返す。
    /// @param[in] script 対象の Script。
    /// @return 無ければ nullptr。
    [[nodiscard]] FBZZ_ENGINE_API ManagedScriptAdapter* FindAdapter(const Script* script) const;
    /// @brief アセンブリからスクリプトのソースカタログを取得する。
    /// @param[in] assemblyPath 調べるアセンブリのパス。
    /// @param[out] sourceJson カタログの JSON。
    FBZZ_ENGINE_API bool DiscoverSourceCatalog(const std::filesystem::path& assemblyPath, std::string& sourceJson);
    /// @brief スクリプト向け API のカタログを取得する。
    /// @param[out] json カタログの JSON。
    FBZZ_ENGINE_API bool GetApiCatalog(std::string& json);

    /// @brief Managed ブリッジの要求を処理する。
    /// @param[in] request 要求。
    /// @param[out] reply 応答。
    /// @param[out] output 文字列の出力先。不要なら nullptr。
    FBZZ_ENGINE_API bool Dispatch(ManagedBridgeRequest request, ManagedBridgeReply& reply, std::string* output = nullptr);
    /// @brief 準備中の Adapter に対するブリッジ要求を処理する。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] request 要求。
    /// @param[out] reply 応答。
    /// @param[out] output 文字列の出力先。不要なら nullptr。
    /// @note world 操作を許可せず、設定復元中の GUID 解決だけに候補の Scene を提供する。
    FBZZ_ENGINE_API bool DispatchPrepared(ManagedScriptAdapter& adapter, ManagedBridgeRequest request,
                          ManagedBridgeReply& reply, std::string* output = nullptr);
    /// @brief 設定の復元中に複数の準備中 Adapter へ要求を処理する。
    /// @param[in] adapters 対象の Adapter。
    /// @param[in] request 要求。
    /// @param[out] reply 応答。
    /// @note Batch の exact targets だけに参照解決を許可する。候補 callback へ Engine scope を渡さない。
    FBZZ_ENGINE_API bool DispatchPreparedSettings(const std::vector<ManagedScriptAdapter*>& adapters, ManagedBridgeRequest request,
                                  ManagedBridgeReply& reply);
    /// @brief Adapter を所有する個体へ接続する。
    /// @param[in,out] adapter 対象の Adapter。
    FBZZ_ENGINE_API bool BindOwner(ManagedScriptAdapter& adapter);
    /// @brief 保存された参照を現在の個体へ解決する。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in,out] reference 解決する参照。
    FBZZ_ENGINE_API bool ResolveReference(ManagedScriptAdapter& adapter, ScriptObjectReference& reference);
    /// @brief 実行時 ID から参照を解決する。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] objectId 実行時の個体 ID。
    /// @param[out] reference 解決した参照。
    FBZZ_ENGINE_API bool ResolveObjectId(ManagedScriptAdapter& adapter, uint64_t objectId, ScriptObjectReference& reference);
    /// @brief 個体の実行時トークンを返す。
    /// @param[in] scene 対象の Scene。
    /// @param[in] entity 対象の個体。
    /// @return Scene 内の生存 GameObject の非所有 runtime token。見つからない場合は 0、ユーザー callback は実行しない。
    FBZZ_ENGINE_API uint64_t ReferenceObjectId(Scene& scene, EntityID entity);
    /// @brief コンポーネントの生存世代を返す。
    /// @param[in] scene 対象の Scene。
    /// @param[in] entity 対象の個体。
    /// @param[in] kind コンポーネントの種類。
    /// @return 非所有 Component の生存 epoch。欠損・遅延削除は 0。Transform は owner の runtime token。
    FBZZ_ENGINE_API uint64_t ReferenceComponentLifetime(Scene& scene, EntityID entity, uint32_t kind);
    /// @brief 保存済みのフィールド値を TOML から復元する。
    /// @param[in,out] adapter 復元先の Adapter。
    /// @param[in] fieldsToml 保存されたフィールドの TOML。
    /// @note 未公開の個体を復元する。保存値全件の構造を先に検査し、欠損 GUID は設定として保持する。
    FBZZ_ENGINE_API bool RestoreSettingsToml(ManagedScriptAdapter& adapter, std::string_view fieldsToml);
    /// @brief Scene の移動後に保存参照を新しい寿命へ接続し直す。
    /// @param[in,out] scene 対象の Scene。
    /// @note Scene の明示移動後だけ保存参照を新しい寿命へ接続する。保持済み/private wrapper は変更しない。
    FBZZ_ENGINE_API bool RebindSceneReferences(Scene& scene);
    /// @brief Adapter のコールバックを 1 つ呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] callback 呼ぶコールバック。
    FBZZ_ENGINE_API bool Invoke(ManagedScriptAdapter& adapter, ManagedCallback callback);
    /// @brief 停止していた Adapter を再開する。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] enabled 再開後に有効にするか。
    /// @note idle 状態で必須設定を再検証し、次の通常 Tick から明示復帰する。lifecycle callback は呼ばない。
    FBZZ_ENGINE_API bool Resume(ManagedScriptAdapter& adapter, bool enabled = true);
    /// @brief 衝突のコールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] callback 呼ぶコールバック。
    /// @param[in] info 衝突の情報。
    FBZZ_ENGINE_API bool InvokeCollision(ManagedScriptAdapter& adapter, ManagedCallback callback, const CollisionInfo& info);
    /// @brief アニメーションイベントのコールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] info イベントの情報。
    /// @note Engine の同期 Play 通知を所有値へ変換し、既存 callback の世代・scope・障害処理へ配送する。
    FBZZ_ENGINE_API bool InvokeAnimationEvent(ManagedScriptAdapter& adapter, const AnimationEventInfo& info);
    /// @brief ルートモーションを受け取るコールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] info ルートモーションの情報。
    FBZZ_ENGINE_API bool InvokeAnimatorMove(ManagedScriptAdapter& adapter, const RootMotionInfo& info);
    /// @brief シーケンスイベントのコールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] info イベントの情報。
    /// @param[in] subscription 0 なら対象のコールバック、それ以外は購読の ID。
    /// @note subscription=0 は対象 callback、非零は現在所有する global Sequence 購読。両方とも一回だけ配送する。
    FBZZ_ENGINE_API bool InvokeSequenceEvent(ManagedScriptAdapter& adapter, const SequenceEventInfo& info, uint64_t subscription = 0);
    /// @brief シーケンス終了のコールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] sequenceName 終了したシーケンス名。
    FBZZ_ENGINE_API bool InvokeSequenceFinished(ManagedScriptAdapter& adapter, std::string_view sequenceName);
    /// @brief 独立した設定候補からワールド空間のギズモ描画コマンドを取得する。
    /// @param[in,out] adapter 対象のスクリプト。現在世代への所有者接続を確認する。
    /// @param[in] selected 選択中のギズモ描画コールバックを要求する場合は true。
    /// @param[out] commands 検証済みのコマンド一覧。失敗時は空にする。
    /// @param[in] capacity 取得できるコマンドの最大件数。
    /// @note 失敗した場合も実行中のスクリプトを停止・変更しない。
    FBZZ_ENGINE_API bool CaptureGizmos(ManagedScriptAdapter& adapter, bool selected, std::vector<ScriptDebugDrawCommand>& commands, uint32_t capacity = 1024);
    /// @brief 登録済みの所有コールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] invocation 呼ぶコールバック・所有トークン・渡す文字列・進行度・完了済みか・ネイティブのシーケンスからか。
    FBZZ_ENGINE_API bool InvokeOwned(ManagedScriptAdapter& adapter, const ManagedOwnedInvocation& invocation);
    /// @brief 所有コールバックの予約を取り消す。
    /// @param[in,out] adapter 対象の Adapter。
    /// @note native scheduler と Host delegate の両方を解除する。user callback を呼ばない。
    FBZZ_ENGINE_API void CancelOwned(ManagedScriptAdapter& adapter);
    /// @brief Adapter の Managed 側の個体を解放する。
    /// @param[in,out] adapter 対象の Adapter。
    FBZZ_ENGINE_API void Release(ManagedScriptAdapter& adapter);
    /// @brief Adapter が所有するプール個体を解放する。
    /// @param[in,out] adapter 対象の Adapter。
    /// @note pool 個体を既存 Cleanup へ要求する。Play 世代交換と owner 解放で旧貸出を終了する。
    FBZZ_ENGINE_API void ReleaseOwnedObjects(ManagedScriptAdapter& adapter);

private:
    friend class Scene;
    /// @brief Scene の破棄を通知し、その Scene の Managed 個体を退役させる。
    /// @param[in,out] scene 破棄する Scene。
    /// @note Scene 寿命の通知は CLR や未初期化 singleton を呼び出さない。
    FBZZ_ENGINE_API static void RetireScene(Scene& scene);
    /// @brief 個体の破棄を通知し、その Managed 個体を退役させる。
    /// @param[in,out] scene 対象の Scene。
    /// @param[in] entity 破棄する個体。
    FBZZ_ENGINE_API static void RetireObject(Scene& scene, EntityID entity);
    static ManagedScriptRuntime* m_liveRuntime; ///< ネイティブ入口が現在使うランタイムの非所有参照。
    /// @brief ランタイムを作る。managed ホストの読み込みは別に行う。
    FBZZ_ENGINE_API ManagedScriptRuntime();
    /// @brief コピーは禁止する。ホストと個体表の所有が重複するため。
    ManagedScriptRuntime(const ManagedScriptRuntime&) = delete;
    /// @brief コピー代入は禁止する。ホストと個体表の所有が重複するため。
    ManagedScriptRuntime& operator=(const ManagedScriptRuntime&) = delete;
    /// @brief 型名から Managed スクリプトの Adapter を作る。
    /// @param[in] typeName スクリプトの型名。
    /// @param[in] savedScriptId 保存されたスクリプト ID。
    FBZZ_ENGINE_API std::unique_ptr<Script> CreateAdapter(const std::string& typeName, const std::string& savedScriptId);
    /// @brief アセンブリを候補の世代として読み込む。
    /// @param[in] path アセンブリのパス。
    /// @param[out] generation 作った世代 ID。
    /// @param[out] types 見つかったスクリプト型名。
    /// @param[in] internalMode 内部用モードか。
    FBZZ_ENGINE_API bool LoadCandidate(const std::filesystem::path& path, uint64_t& generation, std::vector<std::string>& types, bool internalMode);
    /// @brief 候補の型を 1 つ問い合わせて、候補の表へ登録する。失敗時は世代を退役させる。
    /// @param[in] generation 候補の世代 ID。
    /// @param[in] index 問い合わせる型の番号。
    /// @param[in,out] declaredTypes 宣言された型の総数。index 0 で決まり、以降の応答で一致を確かめる。
    /// @param[in,out] types 見つかったスクリプト型名の追加先。
    /// @param[out] finished 最後の型まで問い合わせ終えたら true。
    bool LoadCandidateType(uint64_t generation, uint32_t index, uint32_t& declaredTypes, std::vector<std::string>& types, bool& finished);
    /// @brief 候補の型のギズモ・ライフサイクル情報、ソース名・ソース・スキーマ・要件を取得して候補へ保存する。失敗時は世代を退役させる。
    /// @param[in] generation 候補の世代 ID。
    /// @param[in] index 型の番号。
    /// @param[in] type 型のキー。
    /// @param[in] declaredTypes 宣言された型の総数。
    /// @param[in] typeReply 型の問い合わせ (flags=0) の応答。
    bool LoadCandidateTypeDetails(uint64_t generation, uint32_t index, const std::string& type, uint32_t declaredTypes,
        const ManagedBridgeReply& typeReply);
    /// @brief 候補の型の付加情報 1 件を問い合わせる。
    /// @param[in] generation 候補の世代 ID。
    /// @param[in] index 型の番号。
    /// @param[in] flags 付加情報の種類 (1 ソース名・2 ソース・3 スキーマ・4 要件)。
    /// @param[in] declaredTypes 宣言された型の総数。応答の件数と一致が必要。
    /// @param[out] text 取得した文字列。
    /// @param[out] reply Host の応答。
    /// @return 取得でき、件数が一致したら true。
    bool QueryCandidateTypeField(uint64_t generation, uint32_t index, uint32_t flags, uint32_t declaredTypes,
        std::string& text, ManagedBridgeReply& reply);
    /// @brief 候補の世代を適用中の世代として公開する。
    /// @param[in] generation 公開する世代 ID。
    /// @param[in] types 公開するスクリプト型名。
    FBZZ_ENGINE_API bool Publish(uint64_t generation, const std::vector<std::string>& types);
    /// @brief 世代を退役させる。
    /// @param[in] generation 退役させる世代 ID。
    FBZZ_ENGINE_API void Retire(uint64_t generation);
    /// @brief 更新系のコールバックを、Host の検証を通さずに省いてよいか判定する。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] callback 呼ぶコールバック。
    /// @return Host が当該の更新コールバックを持たないと確定していて、所有者の接続も変わっていなければ true。
    bool CanSkipUpdateCallback(ManagedScriptAdapter& adapter, ManagedCallback callback);
    /// @brief 文字列の payload を付けてコールバックを呼ぶ。
    /// @param[in,out] adapter 対象の Adapter。
    /// @param[in] callback 呼ぶコールバック。
    /// @param[in] payload 渡す文字列。
    FBZZ_ENGINE_API bool InvokePayload(ManagedScriptAdapter& adapter, ManagedCallback callback, std::string_view payload);
    /// @brief Managed 側から呼ばれるネイティブの入口。要求の種類に応じた処理へ振り分ける。
    /// @param[in] request 要求。
    /// @param[out] reply 応答。
    FBZZ_ENGINE_API static int32_t __cdecl NativeDispatch(const ManagedBridgeRequest* request, ManagedBridgeReply* reply);
    class ReloadTransaction; ///< Reload の段階を持つ非公開の取引。
    struct Impl;
    std::unique_ptr<Impl> m_impl; ///< Managed 実行、世代、ブリッジの状態実装を所有する。
};

}
