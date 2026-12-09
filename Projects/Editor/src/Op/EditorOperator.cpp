/// @file    EditorOperator.cpp
/// @brief   Editor Operator の登録簿と実行経路。
/// @author  Hasegawa Jin
/// @date    2026-08-22
#include <Editor/Op/EditorOperator.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace fbzz::editor {

/// @name OpArgs

const OpValue* OpArgs::Find(std::string_view name) const
{
    // 小さい引数の対応表は、一時文字列の確保や異種ハッシュの方針を要さないよう、線形探索にする。
    for (const auto& [key, value] : m_values)
        if (key == name) {
            return &value;
        }
    return nullptr;
}

bool OpArgs::Has(std::string_view name) const
{
    const OpValue* v = Find(name);
    return v != nullptr && !std::holds_alternative<std::monostate>(*v);
}

bool OpArgs::GetBool(std::string_view name, bool fallback) const
{
    const OpValue* v = Find(name);
    if (v == nullptr) {
        return fallback;
    }
    if (const bool* b = std::get_if<bool>(v)) {
        return *b;
    }
    return fallback;
}

int OpArgs::GetInt(std::string_view name, int fallback) const
{
    const OpValue* v = Find(name);
    if (v == nullptr) {
        return fallback;
    }
    if (const int* i = std::get_if<int>(v)) {
        return *i;
    }
    // 数値は JSON 側から float で来ることがあるため、縮小変換を許す。
    if (const float* f = std::get_if<float>(v)) {
        return static_cast<int>(*f);
    }
    return fallback;
}

float OpArgs::GetFloat(std::string_view name, float fallback) const
{
    const OpValue* v = Find(name);
    if (v == nullptr) {
        return fallback;
    }
    if (const float* f = std::get_if<float>(v)) {
        return *f;
    }
    if (const int* i = std::get_if<int>(v)) {
        return static_cast<float>(*i);
    }
    return fallback;
}

std::string OpArgs::GetString(std::string_view name, std::string fallback) const
{
    const OpValue* v = Find(name);
    if (v == nullptr) {
        return fallback;
    }
    if (const std::string* s = std::get_if<std::string>(v)) {
        return *s;
    }
    return fallback;
}

math::Vector3 OpArgs::GetVec3(std::string_view name, math::Vector3 fallback) const
{
    const OpValue* v = Find(name);
    if (v == nullptr) {
        return fallback;
    }
    if (const math::Vector3* vec = std::get_if<math::Vector3>(v)) {
        return *vec;
    }
    return fallback;
}

const OpData* OpArgs::GetData(std::string_view name) const
{
    const OpValue* value = Find(name);
    return value ? std::get_if<OpData>(value) : nullptr;
}

/// @name 引数の検問
/// @note メニュー・パレット・AI の呼び出しは、別々の検証規則を持たず、宣言した OpParam の制約を共有する。

const OpParam* FindOpParam(const EditorOperator& op, std::string_view name)
{
    for (const OpParam& param : op.params) {
        if (param.name == name) {
            return &param;
        }
    }
    return nullptr;
}

bool ReadOpArg(const OpParam& param, const OpData& value, OpArgs& out, std::string& error)
{
    switch (param.type) {
    case OpParamType::Data:
        out.Set(param.name, value);
        return true;
    case OpParamType::Bool:
        if (!value.IsBool()) {
            error = param.name + " must be a bool";
            return false;
        }
        out.Set(param.name, value.AsBool());
        return true;
    case OpParamType::Int: {
        int number = 0;
        if (!value.TryGetInt32(number)) {
            error = param.name + " must be an integer within the int range";
            return false;
        }
        out.Set(param.name, number);
        return true;
    }
    case OpParamType::Float: {
        // 整数で書かれた値も Float の宣言には受ける。小数で書く必要を呼び出し側に課さない。
        double number = std::numeric_limits<double>::quiet_NaN();
        if (value.IsInt()) {
            number = static_cast<double>(value.AsInt64());
        } else if (value.IsFloat()) {
            number = value.AsDouble();
        }
        if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
            error = param.name + " must be a finite number within the float range";
            return false;
        }
        out.Set(param.name, static_cast<float>(number));
        return true;
    }
    case OpParamType::String:
    case OpParamType::NodeId:
        if (!value.IsString()) {
            error = param.name + " must be a string";
            return false;
        }
        out.Set(param.name, value.AsString());
        return true;
    case OpParamType::Vec3:
        if (!value.IsVec3()) {
            error = param.name + " must be [x,y,z] or {x,y,z}";
            return false;
        }
        out.Set(param.name, value.AsVec3());
        return true;
    }
    return false;
}

OpResult ValidateArgs(const EditorOperator& op, const OpArgs& args, bool checkRequired)
{
    for (const OpParam& param : op.params) {
        if (!args.Has(param.name)) {
            if (param.required && checkRequired) {
                return OpResult::Err("BAD_ARG",
                                     "Missing required argument: " + param.name);
            }
            continue;
        }

        if (param.type == OpParamType::Data && !args.GetData(param.name)) {
            return OpResult::Err("BAD_ARG", param.name + " must be structured data");
        }

        if (!param.enumValues.empty()) {
            const std::string value = args.GetString(param.name);
            const bool known = std::find(param.enumValues.begin(), param.enumValues.end(), value)
                               != param.enumValues.end();
            if (!known) {
                std::string allowed;
                for (const std::string& candidate : param.enumValues) {
                    if (!allowed.empty()) {
                        allowed += " / ";
                    }
                    allowed += candidate;
                }
                return OpResult::Err("BAD_ARG",
                                     param.name + " must be one of " + allowed + ": " + value);
            }
        }

        if (param.hasRange
            && (param.type == OpParamType::Int || param.type == OpParamType::Float)) {
            const float value = args.GetFloat(param.name);
            if (value < param.minValue || value > param.maxValue) {
                return OpResult::Err("BAD_ARG",
                                     param.name + " must be in the range " + std::to_string(param.minValue) + " to "
                                     + std::to_string(param.maxValue));
            }
        }
    }

    return OpResult::Ok();
}

/// @name OperatorRegistry

void OperatorRegistry::Register(EditorOperator op)
{
    if (op.id.empty()) {
        FBZZ_LOG_WARN("OperatorRegistry: cannot register an operator with an empty id (label=%s)",
                      op.label.c_str());
        return;
    }
    if (!op.exec) {
        FBZZ_LOG_WARN("OperatorRegistry: cannot register an operator without exec (id=%s)",
                      op.id.c_str());
        return;
    }

    // ID が重複したときは、1 つの操作に両方のハンドラーを実行するのではなく、診断を出して前の登録を置き換える。
    auto it = std::find_if(m_operators.begin(), m_operators.end(),
                           [&op](const EditorOperator& e) { return e.id == op.id; });
    if (it != m_operators.end()) {
        FBZZ_LOG_WARN("OperatorRegistry: duplicate id. Replacing it with the later registration (id=%s)",
                      op.id.c_str());
        *it = std::move(op);
        return;
    }

    m_operators.push_back(std::move(op));
}

const EditorOperator* OperatorRegistry::Find(std::string_view id) const
{
    for (const auto& op : m_operators)
        if (op.id == id) {
            return &op;
        }
    return nullptr;
}

bool OperatorRegistry::CanInvoke(std::string_view id, const OpContext& context,
                                 const OpArgs& args) const
{
    const EditorOperator* op = Find(id);
    if (op == nullptr) {
        return false;
    }
    if (context.ctx.playMode && !context.ctx.playMode->IsInEditor() && op->kind == OpKind::Mutation &&
        id != "script.configure.apply" && id != "script.set_enabled") {
        return false;
    }
    if (!op->poll) {
        return true;
    }
    return op->poll(context, args);
}

OpResult OperatorRegistry::Run(const EditorOperator& op, OpContext& context, const OpArgs& args) const
{
    if (context.ctx.playMode && !context.ctx.playMode->IsInEditor() && op.kind == OpKind::Mutation &&
        op.id != "script.configure.apply" && op.id != "script.set_enabled") {
        return OpResult::Err("PLAY_MUTATION_UNSUPPORTED", "Play supports temporary managed settings transactions only; stop Play to author this operation.");
    }

    // 引数が不正なら、可否の判定より先に BAD_ARG を返す。呼び出し側は、直せる入力と、今の UI の状態を区別できる。
    if (OpResult argCheck = ValidateArgs(op, args); !argCheck.ok) {
        return argCheck;
    }

    // 可否の判定は、UI と実行で同じ poll を使い、変更を始める前に行う。
    if (op.poll && !op.poll(context, args)) {
        return OpResult::Err("NOT_AVAILABLE",
                             "This operator cannot run now: " + op.id);
    }

    return op.exec(context, args);
}

OpResult OperatorRegistry::Invoke(std::string_view id, OpContext& context, const OpArgs& args)
{
    const EditorOperator* op = Find(id);
    if (op == nullptr) {
        return OpResult::Err("UNKNOWN_OPERATOR",
                             "Unregistered operator: " + std::string(id));
    }

    OpResult result = Run(*op, context, args);

    // 適用済みの command は Push で履歴へ記録する (再実行しない)。未適用の command (deferredApply) は Execute で適用しながら記録する。
    if (result.ok && result.command) {
        if (result.commandApplied) {
            context.undo.Push(std::move(result.command));
            return result;
        }
        if (!context.undo.Execute(std::move(result.command))) {
            return OpResult::Err("COMMAND_FAILED", context.undo.LastDiagnostic());
        }
        return result;
    }

    // 記録が有効な間、Edit の変更と一時的な Play の変更はどちらも履歴を要する。noChange を明示した結果はコマンドを持たない。
    if (result.ok && !result.noChange
        && op->kind == OpKind::Mutation && context.undo.IsRecordingEnabled()) {
        FBZZ_LOG_WARN("OperatorRegistry: Mutation did not return an Undo command (id=%s). "
                      "Set it in OpResult::command",
                      op->id.c_str());
    }

    return result;
}

OpResult OperatorRegistry::Build(std::string_view id, OpContext& context, const OpArgs& args) const
{
    const EditorOperator* op = Find(id);
    if (op == nullptr) {
        return OpResult::Err("UNKNOWN_OPERATOR",
                             "Unregistered operator: " + std::string(id));
    }
    // exec が適用済みの編集を返す操作をここで呼ぶと、dryRun や transaction の取り消しが実際の編集になってしまう。呼ぶ前に断る。
    if (!op->deferredApply) {
        return OpResult::Err("UNSUPPORTED", "This operator cannot return a command before applying: " + op->id);
    }
    return Run(*op, context, args);
}

/// @name パネルからの呼び出し口

bool CanInvokeOperator(EditorContext& ctx, std::string_view id, const OpArgs& args)
{
    if (ctx.operators == nullptr || ctx.undoStack == nullptr) {
        return false;
    }
    const OpContext context{ ctx, *ctx.undoStack };
    return ctx.operators->CanInvoke(id, context, args);
}

OpResult InvokeOperator(EditorContext& ctx, std::string_view id, const OpArgs& args)
{
    if (ctx.operators == nullptr || ctx.undoStack == nullptr) {
        return OpResult::Err("NO_REGISTRY", "The operator registry is not initialized");
    }
    OpContext context{ ctx, *ctx.undoStack };
    return ctx.operators->Invoke(id, context, args);
}

} // namespace fbzz::editor
