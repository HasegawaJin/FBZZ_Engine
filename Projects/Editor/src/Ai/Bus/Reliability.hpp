/// @file    Reliability.hpp
/// @brief   同一スレッドでの観測と、ガードつきのネイティブ編集と、既存のハンドラーに対する作者が安全に行えるロールバック。
/// @author  Hasegawa Jin
/// @date    2026-10-11
/// @see     Docs/design/ai-reliability.md
#pragma once
#include "BusInternal.hpp"
#include <Editor/Play/PlayModeController.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::editor::ai::bus::reliability {

/// @brief 2 つの JSON 値が等しいか比べる。
/// @param[in] a 比べる値。
/// @param[in] b 比べる値。
/// @param[in] floatWrite true なら、数値をネイティブの float へ変換したときの誤差だけを許す。
/// @return 等しければ true。
/// @note ガードの比較は厳密な一致にする。float への書き込みの要求だけが、float 変換の誤差を許す。
inline bool Equal(const JsonValue& a, const JsonValue& b, bool floatWrite = false)
{
    if (a.IsNumber() && b.IsNumber()) {
        const double left = a.AsNumber(), right = b.AsNumber();
        return floatWrite ? std::abs(left - right) <= 0.000001 * std::max({1.0, std::abs(left), std::abs(right)}) : left == right;
    }
    if (a.GetType() != b.GetType()) {
        return false;
    }
    if (a.IsObject()) {
        if (a.AsObject().size() != b.AsObject().size()) {
            return false;
        }
        for (const auto& [key, value] : a.AsObject()) {
            const auto* other = b.Find(key);
            if (!other || !Equal(value, *other, floatWrite)) {
                return false;
            }
        }
        return true;
    }
    if (a.IsArray()) {
        if (a.AsArray().size() != b.AsArray().size()) {
            return false;
        }
        for (std::size_t index = 0; index < a.AsArray().size(); ++index)
            if (!Equal(a.AsArray()[index], b.AsArray()[index], floatWrite)) {
                return false;
            }
        return true;
    }
    if (a.IsString()) {
        return a.AsString() == b.AsString();
    }
    if (a.IsBool()) {
        return a.AsBool() == b.AsBool();
    }
    return a.IsNull();
}

/// @brief 検証結果を表す JSON を作る。
/// @param[in] status 結果の区分。success、failure、unverified など。
/// @param[in] reason 理由。空なら reason を付けない。
/// @return status と reason を持つオブジェクト。
inline JsonValue Check(const char* status, const std::string& reason = {})
{
    auto value = JsonValue::MakeObject();
    value.Set("status", JsonValue(status));
    if (!reason.empty()) {
        value.Set("reason", JsonValue(reason));
    }
    return value;
}

/// @brief 登録済みの照会を dryRun として呼ぶ。
/// @param[in,out] call 呼び出し元。コンテキスト・状態・登録表を共有する。
/// @param[in] type 照会の型名。
/// @param[in] payload 照会の引数。キー t を型名で上書きする。
/// @return 照会の結果。未登録か照会でなければ UNSUPPORTED。
inline OpResult Query(BusCall& call, const std::string& type, JsonValue payload = JsonValue::MakeObject())
{
    const auto* entry = call.table.Find(type);
    if (!entry || entry->kind != BusKind::QUERY) {
        return OpResult::Err("UNSUPPORTED", "Query is unavailable: " + type);
    }
    payload.Set("t", JsonValue(type));
    BusCall query{call.ctx, type, payload, true, call.state, call.table};
    return entry->handler(query);
}

/// @brief 信頼できる編集の前提を検査し、現在の状態を表す guard を作る。
/// @param[in,out] call 呼び出し元。
/// @return シーン・版番号・スナップショットを持つ guard。アクティブシーンが無い、Undo を記録できない、Play の復元待ち、Edit 以外、ビルド中ならエラー。
inline OpResult Guard(BusCall& call)
{
    if (!call.ctx.activeScene) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    if (!call.ctx.undoStack || !call.ctx.undoStack->IsRecordingEnabled()) {
        return OpResult::Err("NO_UNDOSTACK", "A recording UndoStack is required.");
    }
    if (call.ctx.playMode && call.ctx.playMode->HasPendingRestore()) {
        return OpResult::Err("RESTORE_PENDING", "Wait for Play mode scene restoration before reliable edits.");
    }
    if (call.ctx.playMode && !call.ctx.playMode->IsInEditor()) {
        return OpResult::Err("PLAY_MUTATION_UNSUPPORTED", "Reliable edits require Edit mode.");
    }
    if (call.ctx.managedBuildBusy) {
        return OpResult::Err("BUILD_BUSY", "Wait for the active managed build before reliable Editor execution.");
    }
    auto snapshot = Query(call, "scene.snapshot");
    if (!snapshot.ok) {
        return snapshot;
    }
    auto guard = JsonValue::MakeObject();
    guard.Set("project", JsonValue(call.ctx.projectRoot));
    guard.Set("scene", JsonValue(call.ctx.currentScenePath));
    guard.Set("revision", JsonValue(std::to_string(call.ctx.undoStack->GetRevision())));
    guard.Set("cursor", JsonValue(std::to_string(call.ctx.undoStack->GetCursor())));
    guard.Set("snapshot", ResultJson(snapshot));
    return OkJson(std::move(guard));
}

/// @brief payload の guard が現在の状態と一致するか検査する。
/// @param[in,out] call 呼び出し元。payload の guard を読む。
/// @return 一致すれば現在の guard。guard が無ければ BAD_ARG、観測後に状態が変わっていれば STATE_CONFLICT。
inline OpResult ValidateGuard(BusCall& call)
{
    auto current = Guard(call);
    if (!current.ok) {
        return current;
    }
    const auto* expected = call.payload.Find("guard");
    if (!expected || !expected->IsObject()) {
        return OpResult::Err("BAD_ARG", "guard from editor.observation is required.");
    }
    if (!Equal(*expected, ResultJson(current))) {
        return OpResult::Err("STATE_CONFLICT", "Scene or history changed after observation; observe and plan again.");
    }
    return current;
}

/// @brief 状態・選択・スナップショット・検証・ビルド・ログ・Undo 履歴を 1 回で観測し、以後の編集に渡すガードを返す。
/// @param[in,out] call 呼び出し元。
/// @return 観測結果。各項目の成否は checks に入る。
/// @note 全項目を 1 回のディスパッチャー呼び出しの中で採取する。ファイルと非同期のビルドワーカーは対象外のまま残る。
inline OpResult Observe(BusCall& call)
{
    auto result = JsonValue::MakeObject();
    result.Set("schemaVersion", JsonValue(1));
    result.Set("consistency", JsonValue("main-thread"));
    auto checks = JsonValue::MakeObject();
    const std::pair<const char*, const char*> sections[] = {
        {"state", "editor.state"}, {"selection", "scene.selection"}, {"snapshot", "scene.snapshot"},
        {"validation", "scene.validate"}, {"build", "build.status"}, {"logs", "console.logs"},
        {"undoHistory", "editor.undoHistory"}
    };
    for (const auto& [key, type] : sections) {
        auto payload = JsonValue::MakeObject();
        if (std::string_view(key) == "logs") {
            payload.Set("minLevel", JsonValue("warning"));
            payload.Set("limit", JsonValue(512));
            if (const auto* after = call.payload.Find("afterSequence")) {
                payload.Set("afterSequence", *after);
            }
        }
        if (std::string_view(key) == "build") {
            for (const char* id : {"managedRequestId", "packageRequestId"})
                if (const auto* requested = call.payload.Find(id)) {
                    payload.Set(id, *requested);
                }
        }
        auto outcome = Query(call, type, std::move(payload));
        if (outcome.ok) {
            result.Set(key, ResultJson(outcome));
            checks.Set(key, Check("success"));
        } else {
            checks.Set(key, Check("unverified", outcome.errorCode + ": " + outcome.message));
        }
    }
    auto components = JsonValue::MakeArray();
    const auto* selection = result.Find("selection");
    const auto* ids = call.payload.Find("ids");
    const bool explicitIds = ids != nullptr;
    if (!ids && selection) {
        ids = selection->Find("ids");
    }
    if (ids && (!ids->IsArray() || (explicitIds && ids->AsArray().size() > 128))) {
        return OpResult::Err("BAD_ARG", "Observation ids must contain at most 128 node IDs.");
    }
    const auto requestedCount = ids ? ids->AsArray().size() : 0;
    bool inspectedAll = requestedCount <= 128;
    std::size_t inspectedCount = 0;
    if (ids) for (const auto& id : ids->AsArray()) {
        if (inspectedCount++ >= 128) {
            break;
        }
        if (!id.IsString() || id.AsString().empty()) {
            return OpResult::Err("BAD_ARG", "Observation ids must be nonempty strings.");
        }
        auto payload = JsonValue::MakeObject();
        payload.Set("id", id);
        auto inspected = Query(call, "node.components", std::move(payload));
        auto item = JsonValue::MakeObject();
        item.Set("id", id);
        if (!inspected.ok) {
            inspectedAll = false;
            item.Set("check", Check("unverified", inspected.errorCode + ": " + inspected.message));
        } else {
            auto scriptValues = JsonValue::MakeArray();
            const JsonValue inspectedJson = ResultJson(inspected);
            if (const auto* scripts = inspectedJson.Find("scripts"); scripts && scripts->IsArray()) {
                for (const auto& script : scripts->AsArray()) {
                    auto request = JsonValue::MakeObject();
                    request.Set("id", id);
                    request.Set("scriptId", JsonValue(StringField(script, "scriptId")));
                    auto values = Query(call, "script.inspect", std::move(request));
                    if (!values.ok) {
                        inspectedAll = false;
                    }
                    auto value = JsonValue::MakeObject();
                    value.Set("summary", script);
                    value.Set("check", Check(values.ok ? "success" : "unverified", values.ok ? "Existing script.inspect returned settings, observations and reference diagnostics." : values.errorCode + ": " + values.message));
                    if (values.ok) {
                        value.Set("data", ResultJson(values));
                    }
                    scriptValues.Push(std::move(value));
                }
            }
            item.Set("check", Check("success"));
            item.Set("data", inspectedJson);
            item.Set("scriptInspections", std::move(scriptValues));
        }
        components.Push(std::move(item));
    }
    result.Set("components", std::move(components));
    result.Set("componentIdsRequested", JsonValue(static_cast<std::int64_t>(requestedCount)));
    checks.Set("components", Check(inspectedAll ? "success" : "unverified", inspectedAll ? "Requested inspections completed." : "At most 128 IDs inspected; individual inspection availability is recorded."));
    auto guard = Guard(call);
    if (guard.ok) {
        result.Set("guard", ResultJson(guard));
    } else {
        checks.Set("guard", Check("unverified", guard.errorCode + ": " + guard.message));
    }
    result.Set("checks", std::move(checks));
    result.Set("coverage", JsonValue("Persisted nodes and public native fields; generated nodes excluded. Selected or explicit ids include existing node.components/script.inspect settings and reference diagnostics (max 128). scene.validate retains its existing coverage. External files/build workers, rendering and persistence are separately verified."));
    return OkJson(std::move(result));
}

struct ExpectedWrite {
    std::string id; ///< 書き込み先のノード ID。
    std::string group; ///< 書き込み先のコンポーネントのグループ名。
    std::string field; ///< 書き込み先のフィールド名。
    JsonValue before; ///< 書き込み前の値。
    JsonValue value; ///< 書き込み後に期待する値。
};

/// @brief スナップショットから ID の一致するノードを探す。
/// @param[in] snapshot scene.snapshot の結果。
/// @param[in] id 探すノードの ID。大文字小文字を区別しない。
/// @return 見つかったノード。無い、または複数に一致して一意に決まらないなら nullptr。
inline const JsonValue* Node(const JsonValue& snapshot, const std::string& id)
{
    const auto* nodes = snapshot.Find("nodes");
    if (!nodes || !nodes->IsArray()) {
        return nullptr;
    }
    const JsonValue* found = nullptr;
    for (const auto& node : nodes->AsArray()) {
        if (util::StringUtils::ToLowerCopy(StringField(node, "id")) != util::StringUtils::ToLowerCopy(id)) {
            continue;
        }
        if (found) {
            return nullptr; // 大文字・小文字だけが異なる名前が複数ある場合、参照先を一意に決められない。
        }
        found = &node;
    }
    return found;
}

/// @brief ノードからフィールドの値を引く。
/// @param[in] node 対象のノード。
/// @param[in] group 空ならノード直下、transform なら位置・回転・スケール、それ以外はコンポーネントの型名。
/// @param[in] field フィールド名。
/// @return 値。無ければ nullptr。
inline const JsonValue* Field(const JsonValue& node, const std::string& group, const std::string& field)
{
    if (group.empty()) {
        return node.Find(field);
    }
    if (group == "transform") {
        const auto* transform = node.Find("transform");
        return transform ? transform->Find(field) : nullptr;
    }
    const auto* components = node.Find("components");
    if (components && components->IsArray()) {
        for (const auto& component : components->AsArray()) {
            if (StringField(component, "type") != group) {
                continue;
            }
            const auto* fields = component.Find("fields");
            return fields ? fields->Find(field) : nullptr;
        }
    }
    return nullptr;
}

/// @brief 予定の書き込みを追加する。同じ対象があれば提案値を上書きする。
/// @param[in,out] writes 予定の書き込み。
/// @param[in] snapshot 書き込み前のスナップショット。
/// @param[in] id 対象のノード ID。
/// @param[in] group フィールドのグループ。Field と同じ規則。
/// @param[in] field フィールド名。
/// @param[in] value 書き込む値。
/// @return 書き込み前の値を読めたら true。ノードやフィールドが無ければ false。
inline bool AddWrite(std::vector<ExpectedWrite>& writes, const JsonValue& snapshot,
                     const std::string& id, const std::string& group, const std::string& field,
                     const JsonValue& value)
{
    const auto* node = Node(snapshot, id);
    const auto* before = node ? Field(*node, group, field) : nullptr;
    if (!before) {
        return false;
    }
    for (auto& write : writes) {
        if (write.id == id && write.group == group && write.field == field) {
            write.value = value;
            return true;
        }
    }
    writes.push_back({id, group, field, *before, value});
    return true;
}

/// @brief 編集コマンドが書き込む予定のフィールドと値を求める。
/// @param[in] cmd node.rename、node.setActive、node.setTag、node.setLayer、component.set、transform.set のいずれか。
/// @param[in] snapshot 書き込み前のスナップショット。
/// @param[in,out] writes 予定の書き込みを追記する。
/// @return 対応する形式で、書き込み前の値を読めたら true。
inline bool DescribeWrites(const JsonValue& cmd, const JsonValue& snapshot, std::vector<ExpectedWrite>& writes)
{
    const auto type = StringField(cmd, "t"), id = util::StringUtils::ToLowerCopy(StringField(cmd, "id"));
    const char* field = nullptr;
    if (type == "node.rename") {
        field = "name";
    } else if (type == "node.setActive") {
        field = "active";
    } else if (type == "node.setTag") {
        field = "tag";
    } else if (type == "node.setLayer") {
        field = "layer";
    }
    if (field) {
        const auto* value = cmd.Find(field);
        return value && AddWrite(writes, snapshot, id, {}, field, *value);
    }
    if (type == "component.set") {
        const auto* value = cmd.Find("value");
        return value && AddWrite(writes, snapshot, id, StringField(cmd, "comp"), StringField(cmd, "field"), *value);
    }
    if (type != "transform.set") {
        return false;
    }
    bool any = false;
    for (const auto& [input, output] : {std::pair{"pos", "position"}, {"scale", "scale"}, {"rot", "rotation"}}) {
        if (!cmd.Find(input)) {
            continue;
        }
        math::Vector3 vector;
        if (!ReadVec3(cmd, input, vector)) {
            return false;
        }
        auto value = std::string_view(input) == "rot"
            ? QuaternionToJson(math::Quaternion::FromEuler({math::ToRad(vector.x), math::ToRad(vector.y), math::ToRad(vector.z)}))
            : VectorToJson(vector);
        if (!AddWrite(writes, snapshot, id, "transform", output, value)) {
            return false;
        }
        any = true;
    }
    return any;
}

/// @brief 予定の書き込みを、書き込み前の値と提案値の一覧にする。
/// @param[in] writes 予定の書き込み。
/// @return id、group、field、before、proposed を持つ配列。
inline JsonValue Changes(const std::vector<ExpectedWrite>& writes)
{
    auto changes = JsonValue::MakeArray();
    for (const auto& write : writes) {
        auto item = JsonValue::MakeObject();
        item.Set("id", JsonValue(write.id));
        item.Set("group", JsonValue(write.group));
        item.Set("field", JsonValue(write.field));
        item.Set("before", write.before);
        item.Set("proposed", write.value);
        changes.Push(std::move(item));
    }
    return changes;
}

/// @brief 適用後のスナップショットに、予定の値が書き込まれているか確かめる。
/// @param[in] snapshot 適用後のスナップショット。
/// @param[in] writes 予定の書き込み。
/// @return 全て一致したら true。
inline bool VerifyWrites(const JsonValue& snapshot, const std::vector<ExpectedWrite>& writes)
{
    for (const auto& write : writes) {
        const auto* node = Node(snapshot, write.id);
        const auto* value = node ? Field(*node, write.group, write.field) : nullptr;
        if (!value || !Equal(*value, write.value, true)) {
            return false;
        }
    }
    return true;
}

/// @brief ガードを検査したうえで、既存のネイティブ編集を 1 回の検証つきの手順として実行する。
/// @param[in,out] call 呼び出し元。payload に guard・owner・receipt を持つ。
/// @return 実行結果。guard が無い・古いときや owner / receipt が不正なときは失敗。
/// @note 受け付けるのは、メモリ内で完結する既存のネイティブビルダーだけ。ファイル書き込み・マネージドのバッチ・作成・外部ジョブは受け付けない。
inline OpResult Checked(BusCall& call)
{
    auto before = ValidateGuard(call);
    if (!before.ok) {
        return before;
    }
    const auto owner = StringField(call.payload, "owner"), receipt = StringField(call.payload, "receipt");
    if (owner.empty() || owner.size() > 128 || receipt.empty() || receipt.size() > 128) {
        return OpResult::Err("BAD_ARG", "owner and unique receipt are required (1..128 bytes).");
    }
    for (const auto& prior : call.state.reliabilityReceipts)
        if (prior.id == receipt) {
            return OpResult::Err("RECEIPT_REUSED", "Receipt already exists; do not replay mutations.");
        }
    // 検証済みの状態 (guard) は JSON として何度も読むので、先に wire 形式へ戻して持つ。
    const JsonValue beforeGuard = ResultJson(before);
    if (SerializeJson(beforeGuard).size() > 4 * 1024 * 1024) {
        return OpResult::Err("GUARD_TOO_LARGE", "Reliable editing guard exceeds 4 MiB; legacy editing remains available.");
    }
    const auto* cmds = call.payload.Find("cmds");
    if (!cmds || !cmds->IsArray() || cmds->AsArray().empty() || cmds->AsArray().size() > 128) {
        return OpResult::Err("BAD_ARG", "cmds must contain 1..128 commands.");
    }
    const auto* snapshot = beforeGuard.Find("snapshot");
    if (!snapshot) {
        return OpResult::Err("NO_SNAPSHOT", "Native snapshot is unavailable.");
    }
    const auto label = "AI checked " + receipt;
    auto composite = std::make_unique<CompositeCommand>(label);
    std::vector<ExpectedWrite> writes;
    for (const auto& sub : cmds->AsArray()) {
        const auto type = StringField(sub, "t");
        if (!DescribeWrites(sub, *snapshot, writes)) {
            return OpResult::Err("UNSUPPORTED_RELIABLE_COMMAND", "No safely checked native write contract for " + type);
        }
        const auto* entry = call.table.Find(type);
        if (!entry || !entry->builder) {
            return OpResult::Err("UNSUPPORTED_RELIABLE_COMMAND", "No native builder for " + type);
        }
        auto normalized = sub;
        const auto* target = Node(*snapshot, StringField(sub, "id"));
        if (!target) {
            return OpResult::Err("UNSUPPORTED_RELIABLE_COMMAND", "Target is absent or has ambiguous case aliases.");
        }
        normalized.Set("id", JsonValue(StringField(*target, "id")));
        OpResult error;
        auto command = entry->builder(call.ctx, type, normalized, error, nullptr, nullptr);
        if (!command) {
            return error;
        }
        if (!command->SupportsLegacyComposition()) {
            return OpResult::Err("UNSUPPORTED_RELIABLE_COMMAND", "Use the existing checked settings API for managed batches.");
        }
        composite->Add(std::move(command));
    }
    auto result = JsonValue::MakeObject();
    result.Set("atomic", JsonValue(false));
    result.Set("scope", JsonValue("checked-native-fields"));
    result.Set("changes", Changes(writes));
    result.Set("receipt", JsonValue(receipt));
    result.Set("dryRun", JsonValue(call.dryRun));
    result.Set("rollback", Check("unverified", "No rollback was required."));
    if (call.dryRun) {
        result.Set("status", JsonValue("unverified"));
        result.Set("preflight", Check("success"));
        result.Set("guard", beforeGuard);
        return OkJson(std::move(result));
    }
    auto& stack = *call.ctx.undoStack;
    if (!stack.Execute(std::move(composite))) {
        return OpResult::Err("TRANSACTION_FAILED", stack.LastDiagnostic());
    }
    auto after = Guard(call);
    const JsonValue afterGuard = after.ok ? ResultJson(after) : JsonValue();
    const auto* afterSnapshot = afterGuard.Find("snapshot");
    if (!afterSnapshot || !VerifyWrites(*afterSnapshot, writes)) {
        const bool undone = stack.GetUndoDescription() == label && stack.Undo();
        auto restored = Query(call, "scene.snapshot");
        const bool matches = undone && restored.ok && Equal(ResultJson(restored), *snapshot);
        result.Set("status", JsonValue("failure"));
        result.Set("verification", Check("failure", "Requested native field values were not observed."));
        result.Set("rollback", Check(matches ? "success" : "failure", matches ? "Own same-thread change was undone." : "Rollback did not restore the observed snapshot; inspect before retrying."));
        auto remaining = Guard(call);
        if (remaining.ok) {
            result.Set("guard", ResultJson(remaining));
        }
        return OkJson(std::move(result));
    }
    if (call.state.reliabilityReceipts.size() >= 8) {
        call.state.reliabilityReceipts.erase(call.state.reliabilityReceipts.begin());
    }
    call.state.reliabilityReceipts.push_back({owner, receipt, label, afterGuard, *snapshot, call.ctx.activeScene, false});
    result.Set("guard", afterGuard);
    result.Set("status", JsonValue("success"));
    result.Set("verification", Check("success", "Requested native fields read back in the same dispatcher call. Persistence and rendering require separate verification."));
    return OkJson(std::move(result));
}

/// @brief 検査付きの編集を Undo で取り消す。
/// @param[in,out] call 呼び出し元。payload の owner と receipt を読む。
/// @return 受領書が無い、別の作者のもの、取り消し済み、編集後に状態が変わっていればエラー。成功時は取り消し後の状態の検証結果。
inline OpResult Rollback(BusCall& call)
{
    const auto owner = StringField(call.payload, "owner"), id = StringField(call.payload, "receipt");
    auto found = std::find_if(call.state.reliabilityReceipts.begin(), call.state.reliabilityReceipts.end(), [&](const auto& entry) { return entry.id == id; });
    if (found == call.state.reliabilityReceipts.end()) {
        return OpResult::Err("RECEIPT_NOT_FOUND", "Receipt is unavailable (last 8 checked edits only).");
    }
    if (owner.empty() || found->owner != owner) {
        return OpResult::Err("OWNER_MISMATCH", "Receipt belongs to another author.");
    }
    if (found->rolledBack) {
        return OpResult::Err("RECEIPT_CONSUMED", "This change was already rolled back.");
    }
    auto current = Guard(call);
    if (!current.ok) {
        return current;
    }
    if (call.ctx.activeScene != found->scene || !Equal(ResultJson(current), found->afterGuard)
        || call.ctx.undoStack->GetUndoDescription() != found->label) {
        return OpResult::Err("ROLLBACK_CONFLICT", "Scene or history changed; another author's work must not be undone.");
    }
    auto result = JsonValue::MakeObject();
    result.Set("atomic", JsonValue(false));
    if (call.dryRun) {
        result.Set("status", JsonValue("unverified"));
        result.Set("dryRun", JsonValue(true));
        return OkJson(std::move(result));
    }
    if (!call.ctx.undoStack->Undo()) {
        return OpResult::Err("ROLLBACK_FAILED", call.ctx.undoStack->LastDiagnostic());
    }
    found->rolledBack = true;
    auto snapshot = Query(call, "scene.snapshot");
    const bool restored = snapshot.ok && Equal(ResultJson(snapshot), found->beforeSnapshot);
    result.Set("status", JsonValue(restored ? "success" : "failure"));
    result.Set("rollback", Check(restored ? "success" : "failure"));
    auto after = Guard(call);
    if (after.ok) {
        result.Set("guard", ResultJson(after));
    }
    return OkJson(std::move(result));
}

/// @brief 登録済みの Command を呼ぶ。
/// @param[in,out] call 呼び出し元。
/// @param[in] type Command の型名。
/// @param[in] payload Command の引数。キー t を型名で上書きする。
/// @return Command の結果。未登録か Command でなければ UNSUPPORTED。
inline OpResult Command(BusCall& call, const std::string& type, JsonValue payload)
{
    const auto* entry = call.table.Find(type);
    if (!entry || entry->kind != BusKind::COMMAND) {
        return OpResult::Err("UNSUPPORTED", "Command is unavailable: " + type);
    }
    payload.Set("t", JsonValue(type));
    BusCall command{call.ctx, type, payload, call.dryRun, call.state, call.table};
    return entry->handler(command);
}

/// @brief ガードを検査したうえで、シーンの保存と再読込を行う。
/// @param[in,out] call 呼び出し元。payload に guard・save・reload を持つ。
/// @return 実行結果。guard が無い・古いとき、または save / reload が真偽値でないときは失敗。
/// @note ディスクへの保存は元に戻せない。再読込は、現在のシーンの保存に成功していることを必須にする。
inline OpResult Finalize(BusCall& call)
{
    auto before = ValidateGuard(call);
    if (!before.ok) {
        return before;
    }
    const auto* saveValue = call.payload.Find("save"), *reloadValue = call.payload.Find("reload");
    if ((saveValue && !saveValue->IsBool()) || (reloadValue && !reloadValue->IsBool())) {
        return OpResult::Err("BAD_ARG", "save and reload must be booleans.");
    }
    const bool save = saveValue && saveValue->AsBool(), reload = reloadValue && reloadValue->AsBool();
    if (reload && !save) {
        return OpResult::Err("BAD_ARG", "reload requires save=true; never discard unsaved work.");
    }
    auto result = JsonValue::MakeObject();
    result.Set("atomic", JsonValue(false));
    result.Set("save", Check("unverified", "Not requested."));
    result.Set("reload", Check("unverified", "Not requested."));
    result.Set("status", JsonValue("unverified"));
    if (!save) {
        return OkJson(std::move(result));
    }
    auto saved = Command(call, "scene.save", JsonValue::MakeObject());
    if (!saved.ok) {
        result.Set("status", JsonValue("failure"));
        result.Set("save", Check("failure", saved.errorCode + ": " + saved.message));
        return OkJson(std::move(result));
    }
    if (call.dryRun) {
        result.Set("save", Check("unverified", "Dry-run only; no disk write occurred."));
        return OkJson(std::move(result));
    }
    if (call.ctx.sceneDirty) {
        result.Set("status", JsonValue("failure"));
        result.Set("save", Check("failure", "Host reported save but scene remains dirty."));
        return OkJson(std::move(result));
    }
    result.Set("save", Check("success", "Existing scene.save host completed and scene is clean; no disk roundtrip yet."));
    result.Set("status", JsonValue("success"));
    if (reload) {
        auto request = JsonValue::MakeObject();
        request.Set("path", JsonValue(call.ctx.currentScenePath));
        auto opened = Command(call, "scene.open", std::move(request));
        if (!opened.ok) {
            result.Set("reload", Check("failure", opened.errorCode + ": " + opened.message));
            result.Set("status", JsonValue("failure"));
        } else {
            call.state.reliabilityReceipts.clear();
            auto snapshot = Query(call, "scene.snapshot");
            const JsonValue beforeGuard = ResultJson(before);
            const auto* original = beforeGuard.Find("snapshot");
            const bool matched = snapshot.ok && original && Equal(ResultJson(snapshot), *original);
            result.Set("reload", Check(matched ? "success" : "failure", matched ? "Current scene reloaded and native reflected snapshot matched." : "Reloaded snapshot differs or is unavailable."));
            if (!matched) {
                result.Set("status", JsonValue("failure"));
            }
        }
    }
    auto observation = Observe(call);
    if (observation.ok) {
        result.Set("observation", ResultJson(observation));
    }
    return OkJson(std::move(result));
}

} // namespace fbzz::editor::ai::bus::reliability
