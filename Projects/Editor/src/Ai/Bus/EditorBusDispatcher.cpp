/// @file    EditorBusDispatcher.cpp
/// @brief   Editor Command Bus のメインスレッド処理。要求を型名の表で領域ごとのハンドラーへ振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-07-20
#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>

#include "BusInternal.hpp"
#include "Reliability.hpp"

#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Play/PlayModeController.hpp>

#include <memory>
#include <optional>
#include <string>

namespace fbzz::editor::ai {

namespace {

using bus::BusCall;
using bus::BusHandlerEntry;
using bus::BusKind;

/// @brief builder が command を返さなかったときの結果を、必ず失敗にして返す。
/// @param[in] error builder が書いた失敗。builder が書き忘れて成功のままなら置き換える。
/// @param[in] type 失敗した要求の型名。
/// @note OpResult は既定で成功なので、書き忘れを成功応答として返さないための検問をここ 1 箇所に置く。
OpResult EnsureFailure(OpResult error, const std::string& type)
{
    if (!error.ok) {
        return error;
    }
    return OpResult::Err("COMMAND_FAILED", "Could not construct the Command: " + type);
}

/// @brief 複数の Undo 可能 Command を 1 つの Undo 単位にまとめて適用する (editor.transaction)。
/// @note 要素は BUILDER か、transaction 用 builder を併せ持つ COMMAND だけ。焼き等の取り消せない操作は混ぜさせない。
OpResult DoTransaction(BusCall& call)
{
    editor::EditorContext& ctx = call.ctx;
    if (ctx.playMode && !ctx.playMode->IsInEditor()) {
        return OpResult::Err("PLAY_MUTATION_UNSUPPORTED", "Play temporary managed settings use one checked Configure batch, not a legacy editor transaction.");
    }
    if (ctx.undoStack == nullptr) {
        return OpResult::Err("NO_UNDOSTACK", "UndoStack is not set.");
    }
    const std::string label = bus::StringField(call.payload, "label");
    const JsonValue* cmds = call.payload.Find("cmds");
    if (cmds == nullptr || !cmds->IsArray() || cmds->AsArray().empty()) {
        return OpResult::Err("BAD_ARG", "The cmds array is required.");
    }
    auto composite = std::make_unique<CompositeCommand>(label.empty() ? "AI: Transaction" : label);
    for (const JsonValue& sub : cmds->AsArray()) {
        if (!sub.IsObject()) {
            return OpResult::Err("BAD_ARG", "An element of cmds is not an object.");
        }
        const std::string subType = bus::StringField(sub, "t");
        const BusHandlerEntry* entry = call.table.Find(subType);
        if (entry == nullptr || entry->builder == nullptr) {
            if (subType.starts_with("fluid.")) {
                return OpResult::Err("UNSUPPORTED",
                    "This fluid command cannot be used inside a transaction (bake and preview cannot be undone, so call it on its own): " + subType);
            }
            return OpResult::Err("UNSUPPORTED", "This Command cannot be used inside a transaction: " + subType);
        }
        OpResult subErr;
        std::unique_ptr<ICommand> subCommand = entry->builder(ctx, subType, sub, subErr, nullptr, nullptr);
        if (subCommand == nullptr) {
            return EnsureFailure(std::move(subErr), subType);
        }
        if (!subCommand->SupportsLegacyComposition()) {
            return OpResult::Err("UNSUPPORTED", "Checked settings transactions require one shared batch and cannot be grouped here: " + subType);
        }
        composite->Add(std::move(subCommand));
    }
    if (call.dryRun) {
        JsonValue result = JsonValue::MakeObject();
        result.Set("dryRun", JsonValue(true));
        result.Set("would", JsonValue("editor.transaction"));
        result.Set("atomic", JsonValue(false));
        result.Set("count", JsonValue(static_cast<int>(cmds->AsArray().size())));
        return OkJson(std::move(result));
    }
    if (!ctx.undoStack->Execute(std::move(composite))) {
        return OpResult::Err("TRANSACTION_FAILED", ctx.undoStack->LastDiagnostic());
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("committed", JsonValue(label));
    result.Set("atomic", JsonValue(false));
    result.Set("count", JsonValue(static_cast<int>(cmds->AsArray().size())));
    return OkJson(std::move(result));
}

/// @brief 登録表の全件を、契約の生成と editor.bus.list が共有する記述へ写す。
std::vector<BusTypeDescriptor> DescribeTable(const bus::BusHandlerTable& table)
{
    std::vector<BusTypeDescriptor> descriptors;
    for (const BusHandlerEntry& entry : table.Entries()) {
        BusTypeDescriptor descriptor;
        descriptor.type = entry.type;
        if (entry.kind == BusKind::QUERY) {
            descriptor.kind = "query";
        } else if (entry.kind == BusKind::COMMAND) {
            descriptor.kind = "command";
        } else {
            descriptor.kind = "undoable";
        }
        descriptor.transaction = entry.builder != nullptr;
        descriptors.push_back(std::move(descriptor));
    }
    return descriptors;
}

/// @brief 登録済みの型名と種別を返す (editor.bus.list)。MCP 契約との突き合わせに使う。
OpResult DoBusList(BusCall& call)
{
    JsonValue types = JsonValue::MakeArray();
    for (const BusTypeDescriptor& descriptor : DescribeTable(call.table)) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("t", JsonValue(descriptor.type));
        item.Set("kind", JsonValue(descriptor.kind));
        item.Set("transaction", JsonValue(descriptor.transaction));
        types.Push(std::move(item));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("types", std::move(types));
    return OkJson(std::move(result));
}

/// @brief BUILDER の型を組み立て、dryRun なら予告だけ返し、そうでなければ UndoStack へ積む。
OpResult RunBuilder(BusCall& call, const BusHandlerEntry& entry)
{
    if (call.ctx.playMode && !call.ctx.playMode->IsInEditor()) {
        return OpResult::Err("PLAY_MUTATION_UNSUPPORTED", "Stop Play before applying native editor mutations; temporary managed settings use Configure.");
    }
    auto createdSink = entry.returnsCreatedId ? std::make_shared<std::string>() : nullptr;
    JsonValue detail = JsonValue::MakeObject();
    OpResult err;
    std::unique_ptr<ICommand> command = entry.builder(call.ctx, call.type, call.payload, err, createdSink, &detail);
    if (command == nullptr) {
        return EnsureFailure(std::move(err), call.type);
    }
    // dryRun でも副作用の予告は返す。適用前に改名や上限の引き上げを知れる方が意味がある。
    if (call.dryRun) {
        OpResult preview = bus::DryRunPreview(call.type);
        if (preview.ok && !detail.AsObject().empty()) {
            preview.data.Set("detail", JsonToOpData(std::move(detail)));
        }
        return preview;
    }
    if (call.ctx.undoStack == nullptr) {
        return OpResult::Err("NO_UNDOSTACK", "UndoStack is not set.");
    }
    if (!call.ctx.undoStack->Execute(std::move(command))) {
        return OpResult::Err("COMMAND_FAILED", call.ctx.undoStack->LastDiagnostic());
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("applied", JsonValue(true));
    result.Set("t", JsonValue(call.type));
    if (createdSink && !createdSink->empty()) {
        result.Set("id", JsonValue(*createdSink));
    }
    if (!detail.AsObject().empty()) {
        result.Set("detail", std::move(detail));
    }
    return OkJson(std::move(result));
}

} // namespace

EditorBusDispatcher::EditorBusDispatcher(editor::EditorContext& context)
    : m_context(context)
    , m_table(std::make_unique<bus::BusHandlerTable>())
    , m_state(std::make_unique<bus::BusState>())
{
    bus::RegisterEditorHandlers(*m_table);
    bus::RegisterSceneHandlers(*m_table);
    bus::RegisterScriptHandlers(*m_table);
    bus::RegisterAssetHandlers(*m_table);
    bus::RegisterBehaviorTreeHandlers(*m_table);
    bus::RegisterPlayHandlers(*m_table);
    bus::RegisterAnimationHandlers(*m_table);
    bus::RegisterWorldHandlers(*m_table);
    bus::RegisterFluidHandlers(*m_table);
    bus::RegisterPlaytestHandlers(*m_table);
    m_table->AddCommand("editor.transaction", DoTransaction);
    m_table->AddQuery("editor.bus.list", DoBusList);
    m_table->AddQuery("editor.observation", bus::reliability::Observe);
    m_table->AddCommand("editor.checked", bus::reliability::Checked);
    m_table->AddCommand("editor.rollback", bus::reliability::Rollback);
    m_table->AddCommand("editor.finalize", bus::reliability::Finalize);
}

EditorBusDispatcher::~EditorBusDispatcher() = default;

void EditorBusDispatcher::SetSceneViewportRT(renderer::ResourceHandle<renderer::RenderTargetTag> rt)
{
    m_state->sceneViewportRT = rt;
}

void EditorBusDispatcher::SetGameViewportRT(renderer::ResourceHandle<renderer::RenderTargetTag> rt)
{
    m_state->gameViewportRT = rt;
}

std::vector<BusTypeDescriptor> EditorBusDispatcher::DescribeTypes() const
{
    return DescribeTable(*m_table);
}

std::string EditorBusDispatcher::Handle(const std::string& requestLine)
{
    // 空行は NDJSON の区切りとして正常。要求ではないので黙って捨てる。
    if (requestLine.find_first_not_of(" \t\r\n") == std::string::npos) {
        return {};
    }

    std::string parseError;
    std::optional<JsonValue> root = ParseJson(requestLine, &parseError);
    if (!root.has_value()) {
        // id を取り出せなくても応答は返す。黙ると送信側は «届いていない» と «壊れていた» を区別できず timeout まで固まる。
        return SerializeJson(MakeErrorResponse({}, "BAD_JSON", parseError));
    }

    std::optional<BusRequest> request = ParseBusRequest(*root, &parseError);
    if (!request.has_value()) {
        const JsonValue* id = root->Find("id");
        const std::string correlationId =
            (id != nullptr && id->IsString()) ? id->AsString() : std::string{};
        return SerializeJson(MakeErrorResponse(correlationId, "BAD_REQUEST", parseError));
    }

    const std::string type = request->PayloadType();
    BusCall call{ m_context, type, request->payload, request->dryRun, *m_state, *m_table };
    const BusHandlerEntry* entry = m_table->Find(type);

    OpResult outcome;
    if (request->IsQuery()) {
        outcome = (entry != nullptr && entry->kind == BusKind::QUERY)
            ? entry->handler(call)
            : OpResult::Err("UNKNOWN_QUERY", "Unsupported Query: " + type);
    } else if (entry == nullptr || entry->kind == BusKind::QUERY) {
        outcome = OpResult::Err("UNKNOWN_COMMAND", "Unsupported Command: " + type);
    } else if (entry->kind == BusKind::COMMAND) {
        outcome = entry->handler(call);
    } else {
        outcome = RunBuilder(call, *entry);
    }

    // 途中で失敗した操作もシーンを更新した可能性がある。画像の読み戻しと比較だけは描画状態を変えない。
    const bool executedCommand = !request->IsQuery() && !request->dryRun && entry && entry->kind != BusKind::QUERY;
    if (executedCommand && type != "visual.compare") {
        const bool readsRenderPass = type == "editor.op.invoke"
            && bus::StringField(request->payload, "id") == "renderpass.capture";
        if (!readsRenderPass) {
            ++m_context.captureRevision;
        }
    }
    if (outcome.ok) {
        return SerializeJson(MakeOkResponse(request->id, ResultJson(outcome)));
    }
    return SerializeJson(MakeErrorResponse(request->id, outcome.errorCode, outcome.message));
}

} // namespace fbzz::editor::ai
