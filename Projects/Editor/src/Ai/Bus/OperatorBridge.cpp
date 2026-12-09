/// @file    OperatorBridge.cpp
/// @brief   OperatorRegistry ↔ Editor Command Bus (AI / MCP) の変換。
/// @author  Hasegawa Jin
/// @date    2026-08-22
#include <Editor/Ai/Bus/OperatorBridge.hpp>

#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/StringUtils.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <string_view>

namespace fbzz::editor::ai {

namespace {

const char* KindName(OpKind kind)
{
    switch (kind) {
    case OpKind::Query:
        return "query";
    case OpKind::Action:
        return "action";
    case OpKind::Mutation:
        return "mutation";
    }
    return "action";
}

const char* ParamTypeName(OpParamType type)
{
    switch (type) {
    case OpParamType::Bool:
        return "bool";
    case OpParamType::Int:
        return "int";
    case OpParamType::Float:
        return "float";
    case OpParamType::String:
        return "string";
    case OpParamType::Vec3:
        return "vec3";
    case OpParamType::NodeId:
        return "nodeId";
    case OpParamType::Data:
        return "data";
    }
    return "string";
}

JsonValue ParamsToJson(const EditorOperator& op)
{
    JsonValue params = JsonValue::MakeArray();
    for (const OpParam& p : op.params) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("name", JsonValue(p.name));
        entry.Set("type", JsonValue(ParamTypeName(p.type)));
        entry.Set("required", JsonValue(p.required));
        if (!p.desc.empty()) {
            entry.Set("desc", JsonValue(p.desc));
        }

        // 取りうる値と範囲は宣言から出す。desc の文章に書いてあっても
        // 機械可読ではないので、AI は綴りを推測することになる。
        if (!p.enumValues.empty()) {
            JsonValue values = JsonValue::MakeArray();
            for (const std::string& candidate : p.enumValues) {
                values.Push(JsonValue(candidate));
            }
            entry.Set("enum", std::move(values));
        }
        if (p.hasRange) {
            entry.Set("min", JsonValue(static_cast<double>(p.minValue)));
            entry.Set("max", JsonValue(static_cast<double>(p.maxValue)));
        }
        params.Push(std::move(entry));
    }
    return params;
}

/// @brief 1 つの Vec3 引数を JSON から読む。[x,y,z] と {x,y,z} の両方を受ける。
/// @note 応答側 (scene.tree 等) が {x,y,z} を返す一方、AI は配列で書きたがることが多い。
///       どちらかだけを受けると「読んだ形をそのまま書き戻す」ができない場面が出る。
bool ReadVec3(const JsonValue& value, math::Vector3& out)
{
    if (value.IsArray()) {
        const JsonValue::Array& array = value.AsArray();
        if (array.size() != 3) {
            return false;
        }
        float components[3]{};
        for (std::size_t index = 0; index < array.size(); ++index) {
            const double number = array[index].AsNumber();
            if (!array[index].IsNumber() || !std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
                return false;
            }
            components[index] = static_cast<float>(number);
        }
        out = math::Vector3{ components[0], components[1], components[2] };
        return true;
    }
    if (value.IsObject()) {
        const JsonValue* x = value.Find("x");
        const JsonValue* y = value.Find("y");
        const JsonValue* z = value.Find("z");
        if (x == nullptr || y == nullptr || z == nullptr) {
            return false;
        }
        if (!x->IsNumber() || !y->IsNumber() || !z->IsNumber()) {
            return false;
        }
        const JsonValue* values[] = {x, y, z};
        float components[3]{};
        for (std::size_t index = 0; index < 3; ++index) {
            const double number = values[index]->AsNumber();
            if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
                return false;
            }
            components[index] = static_cast<float>(number);
        }
        out = math::Vector3{ components[0], components[1], components[2] };
        return true;
    }
    return false;
}

/// @note 入れ子設定の null・順序を保持し、非有限数・重複キー・過度な入れ子を拒否する。
bool ReadData(const JsonValue& value, OpData& output, std::string& error, std::size_t depth = 0)
{
    if (depth > 32) {
        error = "The settings data is nested too deeply.";
        return false;
    }
    if (value.IsNull()) {
        output = {};
        return true;
    }
    if (value.IsBool()) {
        output = OpData(value.AsBool());
        return true;
    }
    if (value.IsString()) {
        output = OpData(value.AsString());
        return true;
    }
    if (value.IsNumber()) {
        const double number = value.AsNumber();
        if (!std::isfinite(number)) {
            error = "Numbers in the settings data must be finite.";
            return false;
        }
        if (value.IsInteger()) {
            output = OpData(value.AsInt64());
        } else {
            output = OpData(number);
        }
        return true;
    }
    OpData result = value.IsArray() ? OpData::MakeArray() : OpData::MakeObject();
    if (value.IsArray()) {
        for (const JsonValue& item : value.AsArray()) {
            OpData child;
            if (!ReadData(item, child, error, depth + 1)) {
                return false;
            }
            result.Push(std::move(child));
        }
    } else if (value.IsObject()) {
        std::set<std::string> keys;
        for (const JsonValue::Member& item : value.AsObject()) {
            if (!keys.insert(item.first).second) {
                error = "Duplicate settings key: " + item.first;
                return false;
            }
            OpData child;
            if (!ReadData(item.second, child, error, depth + 1)) {
                return false;
            }
            result.Set(item.first, std::move(child));
        }
    } else {
        error = "Unsupported settings data.";
        return false;
    }
    output = std::move(result);
    return true;
}

/// @brief 1 つの引数の JSON を、宣言された型の検査 (ReadOpArg) に渡せる OpData へ正規化する。
/// @param[in] param 引数の宣言。
/// @param[in] value 呼び出し側が渡した JSON。
/// @param[out] out 型の検査に渡す値。
/// @param[out] error 正規化できなかった理由。
/// @note 型が合うかどうかの判定は ReadOpArg に 1 つだけある。ここは wire 形式の違い ([x,y,z] / {x,y,z}、整数で書かれた小数、入れ子の設定データ) を OpData へ寄せるだけ。
bool NormalizeArgValue(const OpParam& param, const JsonValue& value, OpData& out, std::string& error)
{
    switch (param.type) {
    case OpParamType::Data:
        return ReadData(value, out, error);
    case OpParamType::Vec3: {
        math::Vector3 vector{};
        if (!ReadVec3(value, vector)) {
            error = param.name + " must be [x,y,z] or {x,y,z}.";
            return false;
        }
        out = OpData(vector);
        return true;
    }
    case OpParamType::Int: {
        // 3.0 のように整数として正確に表せる小数も int 引数として受ける。
        int number = 0;
        if (value.IsNumber() && value.TryGetInt32(number)) {
            out = OpData(number);
            return true;
        }
        out = JsonToOpData(value);
        return true;
    }
    case OpParamType::Bool:
    case OpParamType::Float:
    case OpParamType::String:
    case OpParamType::NodeId:
        out = JsonToOpData(value);
        return true;
    }
    return false;
}

/// @brief 宣言された params に従って JSON を OpArgs へ変換する。未知のキーと型違いは
///        受理せずエラーにする。
/// @note 「保存は通るのに実行時に黙って無視される」形の壊れ方を作らない。shader の存在しない
///       変数名や BT の非該当フィールドと同じで、綴り違いは原因に辿り着けなくなる。
bool ConvertArgs(const EditorOperator& op, const JsonValue* argsValue,
                 OpArgs& out, std::string& error)
{
    // 宣言されていないキーが来ていないかを先に見る。
    if (argsValue != nullptr && argsValue->IsObject()) {
        for (const JsonValue::Member& member : argsValue->AsObject()) {
            if (FindOpParam(op, member.first) == nullptr) {
                error = "This operation does not accept the argument '" + member.first + "'.";
                return false;
            }
        }
    }

    for (const OpParam& param : op.params) {
        const JsonValue* value =
            (argsValue != nullptr) ? argsValue->Find(param.name) : nullptr;

        if (value == nullptr || value->IsNull()) {
            if (param.required) {
                error = "Required argument is missing: " + param.name;
                return false;
            }
            if (!std::holds_alternative<std::monostate>(param.defaultValue)) {
                out.Set(param.name, param.defaultValue);
            }
            continue;
        }

        if (!ReadJsonOpArg(param, *value, out, error)) {
            return false;
        }
    }
    return true;
}

const char* DialogName(const EditorOperator& op)
{
    switch (op.dialog) {
    case OpDialog::NONE:
        return "none";
    case OpDialog::POSSIBLE:
        return "possible";
    case OpDialog::REQUIRED:
        return "required";
    case OpDialog::UNSPECIFIED:
        return op.kind == OpKind::Query ? "none" : "unknown";
    }
    return "unknown";
}

JsonValue AvailabilityToJson(const EditorOperator& op, bool available, bool missingArgs)
{
    const char* code = "READY";
    const char* message = "The preconditions are satisfied.";
    if (missingArgs) {
        code = "ARGUMENTS_REQUIRED";
        message = "Pass the requiredArgs arguments and check the preconditions.";
    } else if (!available) {
        code = "POLL_REJECTED";
        message = "The preconditions are not satisfied in the current editing state or for the specified target.";
    } else if (op.dialog == OpDialog::REQUIRED) {
        code = "DIALOG_REQUIRED";
        message = "Input in a dialog is required to complete the operation.";
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("code", JsonValue(code));
    result.Set("message", JsonValue(message));
    return result;
}

JsonValue OperatorToJson(const EditorOperator& op, bool available,
                         const OpContext& opContext)
{
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("id", JsonValue(op.id));
    entry.Set("label", JsonValue(op.label));
    entry.Set("category", JsonValue(op.category));
    entry.Set("kind", JsonValue(KindName(op.kind)));
    entry.Set("available", JsonValue(available));
    entry.Set("dialog", JsonValue(DialogName(op)));
    JsonValue requiredArgs = JsonValue::MakeArray();
    for (const OpParam& param : op.params) {
        if (param.required) {
            requiredArgs.Push(JsonValue(param.name));
        }
    }
    const bool missingArgs = !requiredArgs.AsArray().empty();
    entry.Set("requiredArgs", std::move(requiredArgs));
    entry.Set("availability", AvailabilityToJson(op, available, missingArgs));
    // トグル操作の現在値。メニューのチェックマークと同じ式から出る。無いと
    // 「切り替えられるのに今どちらか読めない」ままになる。必須引数を持つ操作は
    // 目録では評価しない。対象不定のまま false を出すと「OFF」と誤読されるため、
    // 確定は invoke の dryRun で行う。
    if (op.checked && !missingArgs) {
        const OpArgs noArgs;
        entry.Set("checked", JsonValue(op.checked(opContext, noArgs)));
    }
    if (!op.desc.empty()) {
        entry.Set("desc", JsonValue(op.desc));
    }
    if (!op.caution.empty()) {
        entry.Set("caution", JsonValue(op.caution));
    }
    if (!op.undoLabel.empty()) {
        entry.Set("undoLabel", JsonValue(op.undoLabel));
    }
    if (!op.params.empty()) {
        entry.Set("params", ParamsToJson(op));
    }
    return entry;
}

/// バス側から見た「使える状態か」。EditorApp が結線を終える前に要求が来ても落ちないようにする。
bool ResolveRegistry(editor::EditorContext& context,
                     OperatorRegistry*&    registry,
                     UndoStack*&           undo)
{
    registry = context.operators;
    undo     = context.undoStack;
    return registry != nullptr && undo != nullptr;
}

} // namespace

bool ReadJsonOpArg(const OpParam& param, const JsonValue& value, OpArgs& out, std::string& error)
{
    OpData normalized;
    if (!NormalizeArgValue(param, value, normalized, error)) {
        return false;
    }
    return ReadOpArg(param, normalized, out, error);
}

OpResult ListOperators(editor::EditorContext& context, const JsonValue& payload)
{
    OperatorRegistry* registry = nullptr;
    UndoStack*        undo     = nullptr;
    if (!ResolveRegistry(context, registry, undo)) {
        return OpResult::Err("NO_REGISTRY", "The Operator registry is not initialized.");
    }

    const JsonValue* searchValue   = payload.Find("search");
    const JsonValue* categoryValue = payload.Find("category");
    const JsonValue* includeValue  = payload.Find("includeUnavailable");

    const std::string search   = util::StringUtils::ToLowerCopy(
        (searchValue != nullptr && searchValue->IsString()) ? searchValue->AsString() : std::string{});
    const std::string category =
        (categoryValue != nullptr && categoryValue->IsString()) ? categoryValue->AsString() : std::string{};
    // 既定で不可の操作も返す。「無い」と「今は使えない」を区別できないと、
    // AI は存在する手段を諦めて別のやり方を組み立て始める。
    const bool includeUnavailable =
        (includeValue == nullptr) ? true : includeValue->AsBool();

    const OpContext opContext{ context, *undo, OpInvocationSource::AUTOMATION };

    JsonValue list = JsonValue::MakeArray();
    int matched = 0;
    for (const EditorOperator& op : registry->All()) {
        if (!category.empty() && op.category != category) {
            continue;
        }
        if (!search.empty()
            && !util::StringUtils::ContainsCI(op.id, search)
            && !util::StringUtils::ContainsCI(op.label, search)
            && !util::StringUtils::ContainsCI(op.desc, search)) {
            continue;
        }

        // 目録は引数なしの評価。引数で対象を指定する操作は、その呼び出し方での
        // 可否が変わりうるので、確定は editor.op.invoke の dryRun で行う。
        const OpArgs noArgs;
        const bool available = !op.poll || op.poll(opContext, noArgs);
        if (!available && !includeUnavailable) {
            continue;
        }

        ++matched;
        list.Push(OperatorToJson(op, available, opContext));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("operators", std::move(list));
    result.Set("count", JsonValue(matched));
    result.Set("total", JsonValue(static_cast<int>(registry->All().size())));
    return OkJson(result);
}

OpResult InvokeOperator(editor::EditorContext& context,
                                    const JsonValue&       payload,
                                    bool                   dryRun)
{
    OperatorRegistry* registry = nullptr;
    UndoStack*        undo     = nullptr;
    if (!ResolveRegistry(context, registry, undo)) {
        return OpResult::Err("NO_REGISTRY", "The Operator registry is not initialized.");
    }

    const JsonValue* idValue = payload.Find("id");
    if (idValue == nullptr || !idValue->IsString() || idValue->AsString().empty()) {
        return OpResult::Err("BAD_ARG", "id is required.");
    }

    const std::string     id = idValue->AsString();
    const EditorOperator* op = registry->Find(id);
    if (op == nullptr)
        return OpResult::Err("UNKNOWN_OPERATOR",
                                         "Unregistered operation: " + id + " (list them with editor.op.list)");

    OpArgs      args;
    std::string argError;
    if (!ConvertArgs(*op, payload.Find("args"), args, argError)) {
        return OpResult::Err("BAD_ARG", argError);
    }

    // 宣言された制約 (enum / range) は dryRun でも同じ判定を返す。
    // ここを省くと「dry-run では通ったのに実行すると BAD_ARG」になり、
    // dry-run が「実行前に確かめる」用途を果たさなくなる。
    if (const OpResult argCheck = ValidateArgs(*op, args); !argCheck.ok) {
        return OpResult::Err(argCheck.errorCode, argCheck.message);
    }

    OpContext  opContext{ context, *undo, OpInvocationSource::AUTOMATION };
    // 実際に渡された args で判定する。dryRun の available もこれと同じ値になるので、
    // 「dry-run では可だったのに実行すると NOT_AVAILABLE」が起きない。
    const bool available = !op->poll || op->poll(opContext, args);

    // dryRun: 引数検証と実行可否だけを返し、シーンには一切触れない。
    if (dryRun) {
        JsonValue result = JsonValue::MakeObject();
        result.Set("id", JsonValue(op->id));
        result.Set("label", JsonValue(op->label));
        result.Set("kind", JsonValue(KindName(op->kind)));
        result.Set("available", JsonValue(available));
        result.Set("dialog", JsonValue(DialogName(*op)));
        result.Set("availability", AvailabilityToJson(*op, available, false));
        result.Set("dryRun", JsonValue(true));
        // 渡された引数での現在状態。排他選択 (set_view_mode 等) は
        // 「その値が今の値か」がここで初めて確定する。
        if (op->checked) {
            result.Set("checked", JsonValue(op->checked(opContext, args)));
        }
        if (!op->undoLabel.empty()) {
            result.Set("undoLabel", JsonValue(op->undoLabel));
        }
        if (!available) {
            result.Set("reason", JsonValue("This operation cannot be executed in the current state."));
        }
        return OkJson(result);
    }

    // poll の再評価は Invoke 側でも行われる。ここで先に返すのはエラーコードを
    // NOT_AVAILABLE として明示し、上の available と食い違わせないため。
    if (!available)
        return OpResult::Err("NOT_AVAILABLE",
                                         "This operation cannot be executed in the current state: " + id);

    const OpResult opResult = registry->Invoke(id, opContext, args);

    if (!opResult.ok) {
        return OpResult::Err(
            opResult.errorCode.empty() ? "OP_FAILED" : opResult.errorCode,
            opResult.message);
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("id", JsonValue(op->id));
    result.Set("label", JsonValue(op->label));
    result.Set("kind", JsonValue(KindName(op->kind)));
    result.Set("applied", JsonValue(true));
    // 「成功したが何も変わらなかった」を成功と区別して返す。区別が無いと、AI は
    // 同じ要求を「効かなかった」と読んで別の値で再試行し続けてしまう。
    if (opResult.noChange) {
        result.Set("noChange", JsonValue(true));
    }
    // 何が Undo 履歴に残ったかを返す。AI が editor.undoHistory と突き合わせて
    // 自分の編集を識別できるようにするため。
    if (undo->CanUndo()) {
        result.Set("undoEntry", JsonValue(undo->GetUndoDescription()));
    }
    if (!opResult.message.empty()) {
        result.Set("message", JsonValue(opResult.message));
    }
    if (!opResult.data.IsNull()) {
        result.Set("data", OpDataToJson(opResult.data));
    }
    return OkJson(result);
}

OpResult QueryOperator(editor::EditorContext& context, const JsonValue& payload)
{
    OperatorRegistry* registry = nullptr;
    UndoStack*        undo     = nullptr;
    if (!ResolveRegistry(context, registry, undo)) {
        return OpResult::Err("NO_REGISTRY", "The Operator registry is not initialized.");
    }

    const JsonValue* idValue = payload.Find("id");
    if (idValue == nullptr || !idValue->IsString() || idValue->AsString().empty()) {
        return OpResult::Err("BAD_ARG", "id is required.");
    }

    const std::string     id = idValue->AsString();
    const EditorOperator* op = registry->Find(id);
    if (op == nullptr)
        return OpResult::Err("UNKNOWN_OPERATOR",
                                         "Unregistered operation: " + id + " (list them with editor.op.list)");

    // read 権限で到達できる入口なので、ここを通せるのは Query だけ。黙って実行すると
    // read 権限のつもりの接続から Action/Mutation が通ってしまい、黙って無視すると
    // AI が「呼んだのに何も返らない」を不具合として調べ始めるため、エラーで返す。
    if (op->kind != OpKind::Query)
        return OpResult::Err("NOT_A_QUERY",
                                         "editor.op.query is only for operations with kind=query: " + id
                                         + " (kind=" + KindName(op->kind) + " goes to editor.op.invoke)");

    OpArgs      args;
    std::string argError;
    if (!ConvertArgs(*op, payload.Find("args"), args, argError)) {
        return OpResult::Err("BAD_ARG", argError);
    }
    if (const OpResult argCheck = ValidateArgs(*op, args); !argCheck.ok) {
        return OpResult::Err(argCheck.errorCode, argCheck.message);
    }

    OpContext opContext{ context, *undo, OpInvocationSource::AUTOMATION };
    if (op->poll && !op->poll(opContext, args))
        return OpResult::Err("NOT_AVAILABLE",
                                         "This operation cannot be executed in the current state: " + id);

    const OpResult opResult = registry->Invoke(id, opContext, args);
    if (!opResult.ok) {
        return OpResult::Err(
            opResult.errorCode.empty() ? "OP_FAILED" : opResult.errorCode,
            opResult.message);
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("id", JsonValue(op->id));
    result.Set("label", JsonValue(op->label));
    result.Set("kind", JsonValue(KindName(op->kind)));
    if (!opResult.message.empty()) {
        result.Set("message", JsonValue(opResult.message));
    }
    result.Set("data", OpDataToJson(opResult.data));
    return OkJson(result);
}

} // namespace fbzz::editor::ai
