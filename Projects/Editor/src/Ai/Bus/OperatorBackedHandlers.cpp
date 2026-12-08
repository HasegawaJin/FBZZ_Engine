/// @file    OperatorBackedHandlers.cpp
/// @brief   Operator を呼ぶだけの Undo 可能 Command の登録。AI バスの薄い口の標準形。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 編集の実体 (検証・command の組み立て) は Operator 側にしか無い。ここは payload の引数名を Operator の引数名へ写し、OperatorRegistry::Build で未適用の command を受け取って返すだけ。適用・dryRun・transaction は他のバス Command と同じく Dispatcher が行う。
/// @note バス型を足す手順は .claude/skills/add-bus-command/SKILL.md。足す先は Operator の登録と、下の対応表 1 行。
#include "BusInternal.hpp"

#include <Editor/Ai/Bus/OperatorBridge.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Engine/Scene/Scene.hpp>

#include <span>
#include <string_view>

namespace fbzz::editor::ai::bus {

namespace {

/// @brief バスの payload のキーと、Operator の引数名の対応 1 件。
struct OperatorArgBinding {
    const char* payloadKey; ///< payload に書かれるキー (MCP 契約の引数名)。
    const char* parameter;  ///< Operator が宣言している引数名。
};

/// @brief バスの型 1 つと、それが呼ぶ Operator の対応。
struct OperatorBinding {
    std::string_view                  busType;          ///< バスの型名 (payload.t)。
    std::string_view                  operatorId;       ///< 呼ぶ Operator の ID。
    std::span<const OperatorArgBinding> arguments;      ///< payload のキーから Operator の引数への対応。
    const char*                       noChangeMessage;  ///< 「変化なし」を NO_CHANGE として返すときの文言の前半。nullptr なら変化なしを失敗にしない。
    const char*                       noChangeKey;      ///< noChangeMessage の後ろへ付ける payload の値のキー。
};

constexpr OperatorArgBinding RENAME_ARGUMENTS[] = { {"id", "node"}, {"name", "name"} };
constexpr OperatorArgBinding SET_ACTIVE_ARGUMENTS[] = { {"id", "node"}, {"active", "active"} };
constexpr OperatorArgBinding SET_TAG_ARGUMENTS[] = { {"id", "node"}, {"tag", "tag"} };
constexpr OperatorArgBinding SET_LAYER_ARGUMENTS[] = { {"id", "node"}, {"layer", "layer"} };

/// @brief Operator を呼ぶバス型の一覧。型を足すときはここへ 1 行足す。
constexpr OperatorBinding OPERATOR_BINDINGS[] = {
    {"node.rename",    "node.rename",     RENAME_ARGUMENTS,     "名前が変わりません: ", "name"},
    {"node.setActive", "node.set_active", SET_ACTIVE_ARGUMENTS, nullptr, nullptr},
    {"node.setTag",    "node.set_tag",    SET_TAG_ARGUMENTS,    nullptr, nullptr},
    {"node.setLayer",  "node.set_layer",  SET_LAYER_ARGUMENTS,  nullptr, nullptr},
};

const OperatorBinding* FindBinding(std::string_view busType)
{
    for (const OperatorBinding& binding : OPERATOR_BINDINGS) {
        if (binding.busType == busType) {
            return &binding;
        }
    }
    return nullptr;
}

/// @brief バス専用の Operator 登録簿。EditorApp が登録簿を結線していない文脈 (テスト・起動途中) でも同じ Operator を呼べるようにする。
/// @note エディター本体の登録簿と同じ登録関数で作るので、定義は 1 つのまま。
const OperatorRegistry& StandaloneOperators()
{
    static const OperatorRegistry registry = [] {
        OperatorRegistry built;
        RegisterNodeRenameOperator(built);
        RegisterNodePropertyOperators(built);
        return built;
    }();
    return registry;
}

/// @brief エディターの登録簿が持つ Operator ならそれを、無ければバス専用の登録簿を返す。
const OperatorRegistry& ResolveRegistry(const editor::EditorContext& ctx, std::string_view operatorId)
{
    if (ctx.operators != nullptr && ctx.operators->Find(operatorId) != nullptr) {
        return *ctx.operators;
    }
    return StandaloneOperators();
}

/// @brief payload を Operator の引数へ写す。対象 (NodeId) は存在を先に確かめる。
/// @param[out] err 失敗時のエラー。
/// @return 写せたら true。
bool ReadOperatorArguments(const editor::EditorContext& ctx, const OperatorBinding& binding, const EditorOperator& op,
                           const JsonValue& payload, OpArgs& args, OpResult& err)
{
    for (const OperatorArgBinding& argument : binding.arguments) {
        const OpParam* param = FindOpParam(op, argument.parameter);
        if (param == nullptr) {
            err = OpResult::Err("UNSUPPORTED", std::string("Operator に引数が宣言されていません: ") + argument.parameter);
            return false;
        }

        // バスは対象を必ず明示させる。Operator の「省略すると選択中」をバスから暗黙に使わせない。
        if (param->type == OpParamType::NodeId) {
            const std::string id = StringField(payload, argument.payloadKey);
            if (ctx.activeScene->FindByGuid(id) == nullptr) {
                err = OpResult::Err("NODE_NOT_FOUND", "NodeId が見つかりません: " + id);
                return false;
            }
            args.Set(param->name, id);
            continue;
        }

        const JsonValue* value = payload.Find(argument.payloadKey);
        if (value == nullptr || value->IsNull()) {
            if (param->required) {
                err = OpResult::Err("BAD_ARG", std::string(argument.payloadKey) + " が必要です");
                return false;
            }
            continue;
        }
        std::string error;
        if (!ReadJsonOpArg(*param, *value, args, error)) {
            err = OpResult::Err("BAD_ARG", error);
            return false;
        }
    }
    return true;
}

/// @brief バス型に対応する Operator を呼び、未適用の command を返す (BuilderFn)。
std::unique_ptr<ICommand> BuildThroughOperator(editor::EditorContext& ctx, const std::string& type, const JsonValue& payload,
                                               OpResult& err, std::shared_ptr<std::string>, JsonValue*)
{
    const OperatorBinding* binding = FindBinding(type);
    if (binding == nullptr) {
        err = OpResult::Err("UNSUPPORTED", "この Command は transaction 内で使用できません: " + type);
        return nullptr;
    }
    if (ctx.activeScene == nullptr) {
        err = OpResult::Err("NO_SCENE", "アクティブシーンがありません");
        return nullptr;
    }

    const OperatorRegistry& registry = ResolveRegistry(ctx, binding->operatorId);
    const EditorOperator* op = registry.Find(binding->operatorId);
    if (op == nullptr) {
        err = OpResult::Err("UNSUPPORTED", "Operator が登録されていません: " + std::string(binding->operatorId));
        return nullptr;
    }

    OpArgs args;
    if (!ReadOperatorArguments(ctx, *binding, *op, payload, args, err)) {
        return nullptr;
    }

    // UndoStack が無い文脈でも dryRun は通す。Build は履歴へ触れないので、空の履歴を渡せば足りる。
    UndoStack unusedHistory;
    UndoStack& history = ctx.undoStack != nullptr ? *ctx.undoStack : unusedHistory;
    OpContext context{ ctx, history, OpInvocationSource::AUTOMATION };

    OpResult built = registry.Build(binding->operatorId, context, args);
    if (!built.ok) {
        err = OpResult::Err(built.errorCode, built.message);
        return nullptr;
    }
    if (built.command == nullptr) {
        // 変化が無い要求を、成功のふりをせず NO_CHANGE として返す (従来のバスの応答)。
        if (built.noChange && binding->noChangeMessage != nullptr) {
            err = OpResult::Err("NO_CHANGE", binding->noChangeMessage + StringField(payload, binding->noChangeKey));
        } else {
            err = OpResult::Err("COMMAND_FAILED", "Operator が command を返しませんでした: " + type);
        }
        return nullptr;
    }
    return std::move(built.command);
}

} // namespace

void RegisterOperatorBackedHandlers(BusHandlerTable& table)
{
    for (const OperatorBinding& binding : OPERATOR_BINDINGS) {
        table.AddBuilder(std::string(binding.busType), BuildThroughOperator);
    }
}

} // namespace fbzz::editor::ai::bus
