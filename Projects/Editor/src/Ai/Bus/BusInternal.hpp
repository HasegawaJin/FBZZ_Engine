/// @file    BusInternal.hpp
/// @brief   Command Bus のハンドラー表と、領域ファイル間で共有する型・補助関数。
/// @author  Hasegawa Jin
/// @date    2026-09-17
/// @see     Docs/design/ai-verification-loop.md «6. バスの分割»
#pragma once
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/EditorContext.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Scene/GameObject.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::math {
struct Vector3;
struct Quaternion;
struct Matrix4;
}
namespace fbzz::editor { class PlayModeController; }

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

/// @note ハンドラーの結果は Operator と同じ OpResult。成功の値は OkJson で包み、失敗は OpResult::Err (code / message が wire のエラー応答になる)。

/// @brief 検証済みの編集を元に戻す際に、所有者・シーン・Undo 履歴の先頭が一致するかを照合する記録。
struct ReliabilityReceipt {
    std::string owner;             ///< 編集を要求した所有者の識別子。
    std::string id;                ///< 呼び出し側がロールバックで指定する記録の識別子。
    std::string label;             ///< Undo 履歴の先頭と照合する複合コマンド名。
    JsonValue afterGuard;          ///< 編集後の状態が保持されているかを照合する値。
    JsonValue beforeSnapshot;      ///< Undo 後に復元を確かめるための編集前のスナップショット。
    scene::Scene* scene = nullptr; ///< 編集対象だったシーンへの非所有参照。
    bool rolledBack = false;       ///< この記録の編集が既に取り消されたか。
};

/// @brief Dispatcher がフレームごとに更新し、ハンドラーが読む状態。
struct BusState {
    renderer::ResourceHandle<renderer::RenderTargetTag> sceneViewportRT{}; ///< シーンビューの描画先を指すハンドル。
    renderer::ResourceHandle<renderer::RenderTargetTag> gameViewportRT{};  ///< ゲームビューの描画先を指すハンドル。
    std::vector<ReliabilityReceipt> reliabilityReceipts;                   ///< このディスパッチャーで保持する直近の検証済み編集。
};

class BusHandlerTable;

/// @brief 1 要求ぶんの呼び出し文脈。
struct BusCall {
    editor::EditorContext& ctx;            ///< 操作対象のエディターとアクティブなシーン。
    const std::string&     type;           ///< ハンドラーを引く要求の型名。
    const JsonValue&       payload;        ///< 呼び出し側から受け取った引数。
    bool                   dryRun = false; ///< 変更を適用せずに事前検証する要求か。
    BusState&              state;          ///< 複数の要求にまたがってディスパッチャーが保持する状態。
    const BusHandlerTable& table;          ///< トランザクション内の要求の解決と操作一覧の取得に使う登録表。
};

/// @brief Query / 直接実行 Command の処理。dryRun の扱いはハンドラーが持つ。
using CommandFn = OpResult (*)(BusCall& call);
/// @brief Undo 可能な Command を組み立てる。適用 (UndoStack::Execute) と dryRun は Dispatcher が行う。
/// @param[out] createdSink 作ったノードの instanceId を書く先。応答の id になる。
/// @param[out] detailSink 適用前に分かる副作用 (改名・上限の引き上げ等) を書く先。null 可。
/// @return 失敗時は nullptr と err。
using BuilderFn = std::unique_ptr<ICommand> (*)(editor::EditorContext& ctx, const std::string& type,
                                                const JsonValue& payload, OpResult& err,
                                                std::shared_ptr<std::string> createdSink, JsonValue* detailSink);

enum class BusKind { QUERY, COMMAND, BUILDER };

struct BusHandlerEntry {
    std::string type;                     ///< 要求と照合する登録名。
    BusKind     kind = BusKind::QUERY;     ///< 照会・直接実行・コマンド構築の区分。
    CommandFn   handler = nullptr;        ///< 照会または直接実行に使う関数。
    BuilderFn   builder = nullptr;        ///< Undo 用コマンドの構築関数。トランザクションに対応する直接実行にも設定する。
    bool        returnsCreatedId = false; ///< 生成したノードの ID を応答に含めるか。
};

/// @brief 型名 → ハンドラーの表。
/// @note 自己登録の静的初期化子は使わない。FBZZEditor は STATIC で、参照されない .obj の初期化子は捨てられる。
class BusHandlerTable {
public:
    /// @brief 読み取り専用の照会を登録する。
    /// @param[in] type 要求と照合する登録名。
    /// @param[in] handler 照会を処理する関数。
    void AddQuery(std::string type, CommandFn handler);
    /// @brief 直接実行の Command を登録する。
    /// @param[in] type 要求と照合する登録名。
    /// @param[in] handler 直接実行する関数。
    /// @param[in] transactionBuilder トランザクション内で使う Undo 用コマンドの構築関数。トランザクションに対応しないなら nullptr。
    void AddCommand(std::string type, CommandFn handler, BuilderFn transactionBuilder = nullptr);
    /// @brief Undo 可能な Command の構築関数を登録する。
    /// @param[in] type 要求と照合する登録名。
    /// @param[in] builder Undo 用コマンドを組み立てる関数。
    /// @param[in] returnsCreatedId 作成したノードの ID を応答に含めるか。
    void AddBuilder(std::string type, BuilderFn builder, bool returnsCreatedId = false);

    /// @return 未登録なら nullptr。
    [[nodiscard]] const BusHandlerEntry* Find(std::string_view type) const;
    [[nodiscard]] const std::vector<BusHandlerEntry>& Entries() const { return m_entries; }

private:
    /// @brief 登録を追加する。
    /// @param[in] entry 追加する登録。
    /// @note 同じ型名の二重登録は assert で止める。
    void Add(BusHandlerEntry entry);
    std::vector<BusHandlerEntry> m_entries; ///< この表に登録済みの操作と呼び出し先。
};

/// @name 領域ごとの登録。Dispatcher のコンストラクタが順に呼ぶ。
/// @{
void RegisterEditorHandlers(BusHandlerTable& table);
/// @brief Scene 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterSceneHandlers(BusHandlerTable& table);
/// @brief Script 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterScriptHandlers(BusHandlerTable& table);
/// @brief Asset 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterAssetHandlers(BusHandlerTable& table);
/// @brief BehaviorTree 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterBehaviorTreeHandlers(BusHandlerTable& table);
/// @brief Play 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterPlayHandlers(BusHandlerTable& table);
/// @brief Animation 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterAnimationHandlers(BusHandlerTable& table);
/// @brief World 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterWorldHandlers(BusHandlerTable& table);
/// @brief Fluid 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterFluidHandlers(BusHandlerTable& table);
/// @brief Playtest 系の要求を登録する。
/// @param[in,out] table 登録先の表。
void RegisterPlaytestHandlers(BusHandlerTable& table);
/// @}

/// @name 共有の補助 (BusCommon.cpp ほか)
/// @{
[[nodiscard]] std::string StringField(const JsonValue& obj, const char* key);
/// @brief 長さ 3 の数値配列を Vector3 として読む。
/// @param[in] obj 読み取り元の JSON オブジェクト。
/// @param[in] key 読むキー。
/// @param[out] out 読んだ値。失敗時は未変更。
/// @return 長さ 3 の数値配列として読めたら true。
bool ReadVec3(const JsonValue& obj, const char* key, math::Vector3& out);
/// @brief Script の識別子と状態のみを列挙する。保存用スナップショットからは呼ばない。
/// @param[in,out] go 対象のオブジェクト。
/// @return Script の識別子と状態の配列。
[[nodiscard]] JsonValue InspectScriptList(GameObject& go);
/// @brief dryRun の応答。変更せず «何をする予定か» を返す。
/// @param[in] type 要求の型名。
/// @return dryRun が true で、would に型名を持つ応答。
[[nodiscard]] OpResult DryRunPreview(const std::string& type);
[[nodiscard]] const char* PlayStateName(const editor::PlayModeController& playMode);
[[nodiscard]] JsonValue VectorToJson(const math::Vector3& value);
[[nodiscard]] JsonValue QuaternionToJson(const math::Quaternion& value);
[[nodiscard]] JsonValue MatrixToJson(const math::Matrix4& matrix);
/// @return 未知のキー名は -1。
[[nodiscard]] int VirtualKeyFromName(std::string name);
/// @}

} // namespace fbzz::editor::ai::bus
