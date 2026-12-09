/// @file    OperatorBackedHandlers.cpp
/// @brief   AI バスの型を Operator へ委ねる仕組み (AddOperatorBuilders / AddOperatorCommands) 。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 編集の実体 (検証・command の組み立て) は Operator 側にしか無い。ここは payload の引数名を Operator の引数名へ写し、OperatorRegistry::Build で未適用の command を受け取って返すだけ。適用・dryRun・transaction は他のバス Command と同じく Dispatcher が行う。
/// @note バス型を足す手順は .claude/skills/add-bus-command/SKILL.md。各領域の対応表はその領域のハンドラーファイルに置く。
#include "OperatorBacked.hpp"

#include <Editor/Ai/Bus/OperatorBridge.hpp>
#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Engine/Scene/Scene.hpp>

#include <map>
#include <memory>

namespace fbzz::editor::ai::bus {

namespace {

/// @brief 登録済みのバス型 → 対応。AddOperator* が埋め、BuilderFn / CommandFn が型名で引く。
/// @note BuilderFn と CommandFn は関数ポインタで対応を持てないので、型名で引く。対応表は静的記憶域の定数なのでポインタは生き続ける。
std::map<std::string, const OperatorBinding*, std::less<>>& Bindings()
{
    static std::map<std::string, const OperatorBinding*, std::less<>> bindings;
    return bindings;
}

const OperatorBinding* FindBinding(std::string_view busType)
{
    const auto& bindings = Bindings();
    const auto it = bindings.find(busType);
    return it != bindings.end() ? it->second : nullptr;
}

/// @brief 登録関数ごとのバス専用の登録簿。EditorApp が登録簿を結線していない文脈 (テスト・起動途中) でも同じ Operator を呼べるようにする。
/// @note エディター本体の登録簿と同じ登録関数で作るので、定義は 1 つのまま。
OperatorRegistry& StandaloneOperators(OperatorRegisterFn registerOperators)
{
    static std::map<OperatorRegisterFn, std::unique_ptr<OperatorRegistry>> registries;
    auto& slot = registries[registerOperators];
    if (slot == nullptr) {
        slot = std::make_unique<OperatorRegistry>();
        registerOperators(*slot);
    }
    return *slot;
}

/// @brief エディターの登録簿が持つ Operator ならそれを、無ければバス専用の登録簿を返す。
OperatorRegistry& ResolveRegistry(const editor::EditorContext& ctx, const OperatorBinding& binding)
{
    if (ctx.operators != nullptr && ctx.operators->Find(binding.operatorId) != nullptr) {
        return *ctx.operators;
    }
    return StandaloneOperators(binding.registerOperators);
}

/// @brief payload を Operator の引数へ写す。対象 (NodeId) は存在を先に確かめる。
/// @param[out] err 失敗時のエラー。
/// @return 写せたら true。
bool ReadOperatorArguments(const editor::EditorContext& ctx, const OperatorBinding& binding, const EditorOperator& op,
                           const JsonValue& payload, OpArgs& args, OpResult& err)
{
    if (binding.readArguments != nullptr) {
        return binding.readArguments(ctx, op, payload, args, err);
    }
    for (const OperatorArgBinding& argument : binding.arguments) {
        const OpParam* param = FindOpParam(op, argument.parameter);
        if (param == nullptr) {
            err = OpResult::Err("UNSUPPORTED", std::string("No arguments are declared for the Operator: ") + argument.parameter);
            return false;
        }

        // バスは対象を必ず明示させる。Operator の「省略すると選択中」をバスから暗黙に使わせない。
        if (param->type == OpParamType::NodeId) {
            const std::string id = StringField(payload, argument.payloadKey);
            if (ctx.activeScene == nullptr) {
                err = OpResult::Err("NO_SCENE", "No active scene.");
                return false;
            }
            if (ctx.activeScene->FindByGuid(id) == nullptr) {
                err = OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + id);
                return false;
            }
            args.Set(param->name, id);
            continue;
        }

        const JsonValue* value = payload.Find(argument.payloadKey);
        if (value == nullptr || value->IsNull()) {
            if (param->required) {
                err = OpResult::Err("BAD_ARG", std::string(argument.payloadKey) + " is required.");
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

/// @brief 型名から対応・Operator・引数を揃える。BuilderFn と CommandFn の共通の前半。
/// @return 揃えば Operator。失敗時は nullptr と err。
const EditorOperator* PrepareInvocation(editor::EditorContext& ctx, const std::string& type, const JsonValue& payload,
                                        const OperatorBinding*& binding, OperatorRegistry*& registry, OpArgs& args,
                                        OpResult& err)
{
    binding = FindBinding(type);
    if (binding == nullptr) {
        err = OpResult::Err("UNSUPPORTED", "No mapping for the Operator: " + type);
        return nullptr;
    }
    registry = &ResolveRegistry(ctx, *binding);
    const EditorOperator* op = registry->Find(binding->operatorId);
    if (op == nullptr) {
        err = OpResult::Err("UNSUPPORTED", "The Operator is not registered: " + std::string(binding->operatorId));
        return nullptr;
    }
    if (!ReadOperatorArguments(ctx, *binding, *op, payload, args, err)) {
        return nullptr;
    }
    return op;
}

/// @brief バス型に対応する Operator を呼び、未適用の command を返す (BuilderFn)。
std::unique_ptr<ICommand> BuildThroughOperator(editor::EditorContext& ctx, const std::string& type, const JsonValue& payload,
                                               OpResult& err, std::shared_ptr<std::string> createdSink, JsonValue* detailSink)
{
    const OperatorBinding* binding = nullptr;
    OperatorRegistry* registry = nullptr;
    OpArgs args;
    if (PrepareInvocation(ctx, type, payload, binding, registry, args, err) == nullptr) {
        return nullptr;
    }

    // UndoStack が無い文脈でも dryRun は通す。Build は履歴へ触れないので、空の履歴を渡せば足りる。
    UndoStack unusedHistory;
    UndoStack& history = ctx.undoStack != nullptr ? *ctx.undoStack : unusedHistory;
    OpContext context{ ctx, history, OpInvocationSource::AUTOMATION };

    OpResult built = registry->Build(binding->operatorId, context, args);
    if (!built.ok) {
        err = OpResult::Err(built.errorCode, built.message);
        return nullptr;
    }
    if (built.command == nullptr) {
        // 変化が無い要求を、成功のふりをせず NO_CHANGE として返す (バスの応答の形)。
        if (built.noChange && binding->noChangeMessage != nullptr) {
            const std::string suffix = binding->noChangeKey != nullptr ? StringField(payload, binding->noChangeKey) : std::string();
            err = OpResult::Err("NO_CHANGE", binding->noChangeMessage + suffix);
        } else {
            err = OpResult::Err("COMMAND_FAILED", "The Operator did not return a command: " + type);
        }
        return nullptr;
    }
    if (const OpData* created = built.data.Find("createdId"); created != nullptr && createdSink != nullptr) {
        *createdSink = created->AsString();
    }
    if (const OpData* detail = built.data.Find("detail"); detail != nullptr && detailSink != nullptr) {
        *detailSink = OpDataToJson(*detail);
    }
    return std::move(built.command);
}

/// @brief バス型に対応する Operator を直接実行する (CommandFn)。応答は Operator の data。
OpResult InvokeThroughOperator(BusCall& call)
{
    const OperatorBinding* binding = nullptr;
    OperatorRegistry* registry = nullptr;
    OpArgs args;
    OpResult err;
    const EditorOperator* op = PrepareInvocation(call.ctx, call.type, call.payload, binding, registry, args, err);
    if (op == nullptr) {
        return err;
    }

    UndoStack unusedHistory;
    UndoStack& history = call.ctx.undoStack != nullptr ? *call.ctx.undoStack : unusedHistory;
    OpContext context{ call.ctx, history, OpInvocationSource::AUTOMATION };

    if (call.dryRun) {
        // 引数の検証まで dryRun で返したい Operator は Bool の "dryRun" 引数を宣言し、true のとき状態を変えずに検証結果を data へ載せる。
        if (const OpParam* dryRunParam = FindOpParam(*op, "dryRun"); dryRunParam != nullptr && dryRunParam->type == OpParamType::Bool) {
            args.Set("dryRun", true);
            OpResult checked = registry->Invoke(binding->operatorId, context, args);
            if (!checked.ok) {
                return OpResult::Err(checked.errorCode, checked.message);
            }
            return OpResult::Data(std::move(checked.data));
        }
        if (!registry->CanInvoke(binding->operatorId, context, args)) {
            return OpResult::Err("NOT_AVAILABLE", "Cannot be executed now: " + call.type);
        }
        return DryRunPreview(call.type);
    }

    OpResult invoked = registry->Invoke(binding->operatorId, context, args);
    if (!invoked.ok) {
        return OpResult::Err(invoked.errorCode, invoked.message);
    }
    return OpResult::Data(std::move(invoked.data));
}

void RememberBindings(std::span<const OperatorBinding> bindings)
{
    auto& registered = Bindings();
    for (const OperatorBinding& binding : bindings) {
        registered[std::string(binding.busType)] = &binding;
    }
}

} // namespace

void AddOperatorBuilders(BusHandlerTable& table, std::span<const OperatorBinding> bindings)
{
    RememberBindings(bindings);
    for (const OperatorBinding& binding : bindings) {
        table.AddBuilder(std::string(binding.busType), BuildThroughOperator, binding.returnsCreatedId);
    }
}

void AddOperatorCommands(BusHandlerTable& table, std::span<const OperatorBinding> bindings)
{
    RememberBindings(bindings);
    for (const OperatorBinding& binding : bindings) {
        table.AddCommand(std::string(binding.busType), InvokeThroughOperator,
                         binding.transactional ? BuildThroughOperator : nullptr);
    }
}

} // namespace fbzz::editor::ai::bus
