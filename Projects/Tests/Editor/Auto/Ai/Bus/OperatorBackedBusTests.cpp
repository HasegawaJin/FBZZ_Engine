/// @file    OperatorBackedBusTests.cpp
/// @brief   AI バスの Undo 可能 Command が Operator を呼ぶ薄い口になっていること、結果型が OpResult 1 つに統一されていることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    バスと Operator に同じ操作の実体を 2 つ持たせると、dryRun・Undo・検証が経路ごとに食い違う。ここでは同じ要求を両方の口から行い、状態と履歴が一致することを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Bus/OperatorBridge.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include "Ai/Bus/BusInternal.hpp"

#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace fbzz::tests {
namespace {

using editor::ai::JsonValue;

/// @note 結果型は Operator と同じ OpResult 1 つ。バスの Outcome・OperatorBridgeResult は無い。
static_assert(std::is_same_v<editor::ai::bus::CommandFn, editor::OpResult (*)(editor::ai::bus::BusCall&)>);
static_assert(std::is_same_v<decltype(editor::ai::InvokeOperator(std::declval<editor::EditorContext&>(), std::declval<const JsonValue&>(), false)), editor::OpResult>);
static_assert(std::is_same_v<decltype(editor::ai::QueryOperator(std::declval<editor::EditorContext&>(), std::declval<const JsonValue&>())), editor::OpResult>);

/// @brief 型名と引数から payload を作る。
JsonValue Payload(const std::string& type)
{
    JsonValue payload = JsonValue::MakeObject();
    payload.Set("t", JsonValue(type));
    return payload;
}

class OperatorBackedBusTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        m_scene = &AttachScene();
        Context().undoStack = &m_undo;
        Context().markSceneDirty = [this]() { Context().sceneDirty = true; };
        m_dispatcher = std::make_unique<editor::ai::EditorBusDispatcher>(Context());
    }

    void TearDown() override
    {
        m_dispatcher.reset();
        Context().operators = nullptr;
        Context().undoStack = nullptr;
        Context().markSceneDirty = {};
        EditorFixture::TearDown();
    }

    /// @brief 1 要求をバスへ送り、応答の JSON を返す。
    JsonValue Send(const JsonValue& payload, bool dryRun = false)
    {
        JsonValue root = JsonValue::MakeObject();
        root.Set("protocol", JsonValue(editor::ai::kEditorProtocol));
        root.Set("id", JsonValue("operator-backed"));
        root.Set("kind", JsonValue("command"));
        root.Set("dryRun", JsonValue(dryRun));
        root.Set("payload", payload);
        const std::string line = m_dispatcher->Handle(editor::ai::SerializeJson(root));
        const std::optional<JsonValue> parsed = editor::ai::ParseJson(line, nullptr);
        EXPECT_TRUE(parsed.has_value()) << line;
        return parsed.has_value() ? *parsed : JsonValue::MakeObject();
    }

    static bool IsOk(const JsonValue& response)
    {
        const JsonValue* ok = response.Find("ok");
        return ok != nullptr && ok->AsBool();
    }

    static std::string ErrorCode(const JsonValue& response)
    {
        const JsonValue* error = response.Find("error");
        const JsonValue* code = error != nullptr ? error->Find("code") : nullptr;
        return code != nullptr ? code->AsString() : std::string{};
    }

    JsonValue NodeCommand(const std::string& type, const scene::GameObject& node)
    {
        JsonValue payload = Payload(type);
        payload.Set("id", JsonValue(node.instanceId));
        return payload;
    }

    scene::Scene* m_scene = nullptr; ///< テストが操作する、Context に繋いだシーン。
    editor::UndoStack m_undo; ///< バスと Operator が編集を記録する履歴。
    editor::OperatorRegistry m_registry; ///< テストごとに必要な Operator だけを登録する登録簿。
    std::unique_ptr<editor::ai::EditorBusDispatcher> m_dispatcher; ///< 検証対象のバス。
};

} // namespace

/// @brief 同じ改名をバスと Operator から行うと、状態も Undo も一致する。履歴名は AI 経由だけ区別される。
TEST_F(OperatorBackedBusTest, BusRenameAndOperatorRenameProduceTheSameStateAndHistory)
{
    editor::RegisterNodeRenameOperator(m_registry);
    Context().operators = &m_registry;
    auto& viaBus = m_scene->CreateGameObject("A");
    auto& viaOperator = m_scene->CreateGameObject("B");

    JsonValue rename = NodeCommand("node.rename", viaBus);
    rename.Set("name", JsonValue("Renamed"));
    const JsonValue busResponse = Send(rename);
    ASSERT_TRUE(IsOk(busResponse)) << editor::ai::SerializeJson(busResponse);
    EXPECT_EQ(viaBus.name, "Renamed");
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Rename Node");

    editor::OpArgs args;
    args.Set("node", viaOperator.instanceId);
    args.Set("name", std::string("Renamed"));
    const editor::OpResult operatorResult = editor::InvokeOperator(Context(), "node.rename", args);
    ASSERT_TRUE(operatorResult.ok) << operatorResult.message;
    EXPECT_EQ(viaOperator.name, "Renamed");
    EXPECT_EQ(m_undo.GetUndoDescription(), "Rename GameObject");

    // どちらの経路の編集も 1 回の Undo で戻る。
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(viaOperator.name, "B");
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(viaBus.name, "A");
}

/// @brief 登録簿が結線されていない文脈でも、バスは同じ Operator の定義で動く。
TEST_F(OperatorBackedBusTest, BusWorksWithoutAnEditorOperatorRegistry)
{
    ASSERT_EQ(Context().operators, nullptr);
    auto& node = m_scene->CreateGameObject("Node");

    JsonValue setTag = NodeCommand("node.setTag", node);
    setTag.Set("tag", JsonValue("Enemy"));
    ASSERT_TRUE(IsOk(Send(setTag)));
    EXPECT_EQ(node.tag, "Enemy");

    JsonValue setLayer = NodeCommand("node.setLayer", node);
    setLayer.Set("layer", JsonValue(7));
    ASSERT_TRUE(IsOk(Send(setLayer)));
    EXPECT_EQ(node.layer, 7);

    JsonValue setActive = NodeCommand("node.setActive", node);
    setActive.Set("active", JsonValue(false));
    ASSERT_TRUE(IsOk(Send(setActive)));
    EXPECT_FALSE(node.activeSelf());

    // 3 回の編集は 3 つの履歴で、順に戻せる。
    EXPECT_EQ(m_undo.GetHistorySize(), 3u);
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_TRUE(node.activeSelf());
}

/// @brief dryRun は Operator を呼んでもシーンにも履歴にも触れない (command は未適用のまま捨てられる)。
TEST_F(OperatorBackedBusTest, DryRunBuildsTheCommandWithoutApplyingIt)
{
    auto& node = m_scene->CreateGameObject("Node");
    JsonValue setActive = NodeCommand("node.setActive", node);
    setActive.Set("active", JsonValue(false));

    ASSERT_TRUE(IsOk(Send(setActive, true)));
    EXPECT_TRUE(node.activeSelf());
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    JsonValue rename = NodeCommand("node.rename", node);
    rename.Set("name", JsonValue("Changed"));
    ASSERT_TRUE(IsOk(Send(rename, true)));
    EXPECT_EQ(node.name, "Node");
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief editor.transaction は Operator 由来の command を 1 つの Undo 単位へ束ねる。
TEST_F(OperatorBackedBusTest, TransactionGroupsOperatorCommandsIntoOneUndoStep)
{
    auto& node = m_scene->CreateGameObject("Node");
    JsonValue tag = NodeCommand("node.setTag", node);
    tag.Set("tag", JsonValue("Enemy"));
    JsonValue layer = NodeCommand("node.setLayer", node);
    layer.Set("layer", JsonValue(5));

    JsonValue commands = JsonValue::MakeArray();
    commands.Push(tag);
    commands.Push(layer);
    JsonValue transaction = Payload("editor.transaction");
    transaction.Set("label", JsonValue("Group"));
    transaction.Set("cmds", std::move(commands));

    ASSERT_TRUE(IsOk(Send(transaction)));
    EXPECT_EQ(node.tag, "Enemy");
    EXPECT_EQ(node.layer, 5);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(node.tag, "Untagged");
    EXPECT_EQ(node.layer, 0);
}

/// @brief 失敗の符号は従来のバスの応答と同じ。
TEST_F(OperatorBackedBusTest, FailuresKeepTheWireErrorCodes)
{
    auto& node = m_scene->CreateGameObject("Node");

    JsonValue unknown = Payload("node.setTag");
    unknown.Set("id", JsonValue("00000000-0000-4000-8000-000000000000"));
    unknown.Set("tag", JsonValue("x"));
    EXPECT_EQ(ErrorCode(Send(unknown)), "NODE_NOT_FOUND");

    JsonValue outOfRange = NodeCommand("node.setLayer", node);
    outOfRange.Set("layer", JsonValue(99));
    EXPECT_EQ(ErrorCode(Send(outOfRange)), "BAD_ARG");

    JsonValue fractional = NodeCommand("node.setLayer", node);
    fractional.Set("layer", JsonValue(1.75));
    EXPECT_EQ(ErrorCode(Send(fractional)), "BAD_ARG");

    EXPECT_EQ(ErrorCode(Send(NodeCommand("node.setActive", node))), "BAD_ARG");

    JsonValue emptyTag = NodeCommand("node.setTag", node);
    emptyTag.Set("tag", JsonValue(""));
    EXPECT_EQ(ErrorCode(Send(emptyTag)), "BAD_ARG");

    JsonValue sameName = NodeCommand("node.rename", node);
    sameName.Set("name", JsonValue("Node"));
    EXPECT_EQ(ErrorCode(Send(sameName)), "NO_CHANGE");

    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    Context().activeScene = nullptr;
    JsonValue noScene = Payload("node.setTag");
    noScene.Set("id", JsonValue(node.instanceId));
    noScene.Set("tag", JsonValue("x"));
    EXPECT_EQ(ErrorCode(Send(noScene)), "NO_SCENE");
    Context().activeScene = m_scene;
}

/// @brief バスは対象の省略を許さない (Operator の「省略すると選択中」を暗黙に使わない)。
TEST_F(OperatorBackedBusTest, BusRequiresAnExplicitTarget)
{
    auto& node = m_scene->CreateGameObject("Node");
    Context().selectedEntities = { node.GetID() };

    JsonValue setTag = Payload("node.setTag");
    setTag.Set("tag", JsonValue("Enemy"));
    EXPECT_EQ(ErrorCode(Send(setTag)), "NODE_NOT_FOUND");
    EXPECT_EQ(node.tag, "Untagged");
}

/// @brief Build は適用前の command を返す Operator だけに許され、履歴へも積まない。
TEST_F(OperatorBackedBusTest, BuildRefusesOperatorsThatApplyImmediately)
{
    int calls = 0;
    editor::EditorOperator immediate;
    immediate.id = "test.immediate";
    immediate.kind = editor::OpKind::Action;
    immediate.exec = [&calls](editor::OpContext&, const editor::OpArgs&) {
        ++calls;
        return editor::OpResult::Ok();
    };
    m_registry.Register(std::move(immediate));
    editor::RegisterNodePropertyOperators(m_registry);

    editor::OpContext context{ Context(), m_undo, editor::OpInvocationSource::AUTOMATION };
    const editor::OpResult refused = m_registry.Build("test.immediate", context);
    EXPECT_FALSE(refused.ok);
    EXPECT_EQ(refused.errorCode, "UNSUPPORTED");
    EXPECT_EQ(calls, 0);

    auto& node = m_scene->CreateGameObject("Node");
    editor::OpArgs args;
    args.Set("node", node.instanceId);
    args.Set("layer", 3);
    editor::OpResult built = m_registry.Build("node.set_layer", context, args);
    ASSERT_TRUE(built.ok) << built.message;
    ASSERT_NE(built.command, nullptr);
    EXPECT_FALSE(built.commandApplied);
    EXPECT_EQ(node.layer, 0);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief Invoke は適用前の command を UndoStack で適用しながら記録する。
TEST_F(OperatorBackedBusTest, InvokeExecutesDeferredCommandsAndRecordsHistory)
{
    editor::RegisterNodePropertyOperators(m_registry);
    Context().operators = &m_registry;
    auto& node = m_scene->CreateGameObject("Node");

    editor::OpArgs args;
    args.Set("node", node.instanceId);
    args.Set("tag", std::string("Enemy"));
    const editor::OpResult result = editor::InvokeOperator(Context(), "node.set_tag", args);
    ASSERT_TRUE(result.ok) << result.message;
    EXPECT_EQ(node.tag, "Enemy");
    EXPECT_EQ(m_undo.GetUndoDescription(), "Set Node Tag");

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(node.tag, "Untagged");
}

} // namespace fbzz::tests
