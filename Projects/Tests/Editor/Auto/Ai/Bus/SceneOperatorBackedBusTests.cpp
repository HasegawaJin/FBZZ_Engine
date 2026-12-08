/// @file    SceneOperatorBackedBusTests.cpp
/// @brief   シーン編集の AI バス型が Operator を呼ぶ薄い口であることを、バスと Operator の状態一致・dryRun・transaction・エラーコードで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <optional>
#include <string>

namespace fbzz::tests {
namespace {

using editor::ai::JsonValue;

JsonValue Payload(const std::string& type)
{
    JsonValue payload = JsonValue::MakeObject();
    payload.Set("t", JsonValue(type));
    return payload;
}

class SceneOperatorBackedBusTest : public testkit::EditorFixture {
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

    JsonValue Send(const JsonValue& payload, bool dryRun = false)
    {
        JsonValue root = JsonValue::MakeObject();
        root.Set("protocol", JsonValue(editor::ai::kEditorProtocol));
        root.Set("id", JsonValue("scene-operator-backed"));
        root.Set("kind", JsonValue("command"));
        root.Set("dryRun", JsonValue(dryRun));
        root.Set("payload", payload);
        const std::optional<JsonValue> parsed = editor::ai::ParseJson(m_dispatcher->Handle(editor::ai::SerializeJson(root)), nullptr);
        EXPECT_TRUE(parsed.has_value());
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

    /// @brief 応答の result.id (作った対象の instanceId)。
    static std::string CreatedId(const JsonValue& response)
    {
        const JsonValue* result = response.Find("result");
        const JsonValue* id = result != nullptr ? result->Find("id") : nullptr;
        return id != nullptr ? id->AsString() : std::string{};
    }

    scene::Scene* m_scene = nullptr; ///< テストが操作する、Context に繋いだシーン。
    editor::UndoStack m_undo; ///< バスと Operator が編集を記録する履歴。
    std::unique_ptr<editor::ai::EditorBusDispatcher> m_dispatcher; ///< 検証対象のバス。
};

} // namespace

/// @brief node.create は適用前に決めた id を返し、その id のノードが作られ、1 回の Undo で消える。
TEST_F(SceneOperatorBackedBusTest, NodeCreateReturnsTheIdOfTheCreatedNode)
{
    JsonValue create = Payload("node.create");
    create.Set("name", JsonValue("Made"));
    const JsonValue response = Send(create);
    ASSERT_TRUE(IsOk(response));
    const std::string id = CreatedId(response);
    ASSERT_FALSE(id.empty());
    ASSERT_NE(m_scene->FindByGuid(id), nullptr);
    EXPECT_EQ(m_scene->FindByGuid(id)->name, "Made");
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(m_scene->FindByGuid(id), nullptr);
}

/// @brief dryRun はシーンにも履歴にも触れない。
TEST_F(SceneOperatorBackedBusTest, DryRunLeavesSceneAndHistoryUntouched)
{
    auto& node = m_scene->CreateGameObject("Node");
    const size_t before = m_scene->GetRootGameObjects().size();

    JsonValue remove = Payload("node.delete");
    remove.Set("id", JsonValue(node.instanceId));
    ASSERT_TRUE(IsOk(Send(remove, true)));
    JsonValue duplicate = Payload("node.duplicate");
    duplicate.Set("id", JsonValue(node.instanceId));
    ASSERT_TRUE(IsOk(Send(duplicate, true)));
    JsonValue transform = Payload("transform.set");
    transform.Set("id", JsonValue(node.instanceId));
    JsonValue pos = JsonValue::MakeArray();
    pos.Push(JsonValue(1.0));
    pos.Push(JsonValue(2.0));
    pos.Push(JsonValue(3.0));
    transform.Set("pos", pos);
    ASSERT_TRUE(IsOk(Send(transform, true)));

    EXPECT_EQ(m_scene->GetRootGameObjects().size(), before);
    EXPECT_FLOAT_EQ(node.transform.position.x, 0.0f);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief transaction は Operator 由来の複数の command を 1 つの Undo にまとめる。
TEST_F(SceneOperatorBackedBusTest, TransactionGroupsSceneEditsIntoOneUndoStep)
{
    auto& parent = m_scene->CreateGameObject("Parent");
    auto& child = m_scene->CreateGameObject("Child");

    JsonValue reparent = Payload("node.reparent");
    reparent.Set("id", JsonValue(child.instanceId));
    reparent.Set("parent", JsonValue(parent.instanceId));
    JsonValue transform = Payload("transform.set");
    transform.Set("id", JsonValue(child.instanceId));
    JsonValue scale = JsonValue::MakeArray();
    for (int i = 0; i < 3; ++i) {
        scale.Push(JsonValue(2.0));
    }
    transform.Set("scale", scale);

    JsonValue commands = JsonValue::MakeArray();
    commands.Push(reparent);
    commands.Push(transform);
    JsonValue transaction = Payload("editor.transaction");
    transaction.Set("label", JsonValue("Group"));
    transaction.Set("cmds", std::move(commands));
    ASSERT_TRUE(IsOk(Send(transaction)));
    EXPECT_EQ(child.GetParent(), &parent);
    EXPECT_FLOAT_EQ(child.transform.scale.x, 2.0f);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(child.GetParent(), nullptr);
    EXPECT_FLOAT_EQ(child.transform.scale.x, 1.0f);
}

/// @brief node.duplicate の応答 id は複製のもので、Undo で複製だけが消える。
TEST_F(SceneOperatorBackedBusTest, DuplicateReportsTheDuplicateAndUndoRemovesIt)
{
    auto& node = m_scene->CreateGameObject("Node");
    JsonValue duplicate = Payload("node.duplicate");
    duplicate.Set("id", JsonValue(node.instanceId));
    const JsonValue response = Send(duplicate);
    ASSERT_TRUE(IsOk(response));
    const std::string id = CreatedId(response);
    ASSERT_NE(m_scene->FindByGuid(id), nullptr);
    EXPECT_NE(id, node.instanceId);
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(m_scene->FindByGuid(id), nullptr);
    EXPECT_NE(m_scene->FindByGuid(node.instanceId), nullptr);
}

/// @brief バスと Operator (Invoke) で node.reparent の状態が一致する。
TEST_F(SceneOperatorBackedBusTest, BusAndOperatorReparentProduceTheSameState)
{
    editor::OperatorRegistry registry;
    editor::RegisterNodeOperators(registry);
    Context().operators = &registry;
    auto& parent = m_scene->CreateGameObject("Parent");
    auto& viaBus = m_scene->CreateGameObject("A");
    auto& viaOperator = m_scene->CreateGameObject("B");

    JsonValue reparent = Payload("node.reparent");
    reparent.Set("id", JsonValue(viaBus.instanceId));
    reparent.Set("parent", JsonValue(parent.instanceId));
    ASSERT_TRUE(IsOk(Send(reparent)));

    editor::OpArgs args;
    args.Set("node", viaOperator.instanceId);
    args.Set("parent", parent.instanceId);
    ASSERT_TRUE(editor::InvokeOperator(Context(), "node.reparent", args).ok);

    EXPECT_EQ(viaBus.GetParent(), &parent);
    EXPECT_EQ(viaOperator.GetParent(), &parent);
}

/// @brief 失敗の符号は従来のバスの応答と同じ。
TEST_F(SceneOperatorBackedBusTest, FailuresKeepTheWireErrorCodes)
{
    auto& node = m_scene->CreateGameObject("Node");
    auto& other = m_scene->CreateGameObject("Other");
    other.SetParent(node);

    JsonValue cycle = Payload("node.reparent");
    cycle.Set("id", JsonValue(node.instanceId));
    cycle.Set("parent", JsonValue(other.instanceId));
    EXPECT_EQ(ErrorCode(Send(cycle)), "BAD_REPARENT");

    JsonValue missingParent = Payload("node.reparent");
    missingParent.Set("id", JsonValue(node.instanceId));
    missingParent.Set("parent", JsonValue("00000000-0000-4000-8000-000000000000"));
    EXPECT_EQ(ErrorCode(Send(missingParent)), "NODE_NOT_FOUND");

    JsonValue unknownComponent = Payload("component.add");
    unknownComponent.Set("id", JsonValue(node.instanceId));
    unknownComponent.Set("comp", JsonValue("NoSuchComponent"));
    EXPECT_EQ(ErrorCode(Send(unknownComponent)), "UNKNOWN_COMPONENT");

    JsonValue notPresent = Payload("component.remove");
    notPresent.Set("id", JsonValue(node.instanceId));
    notPresent.Set("comp", JsonValue("MeshRenderer"));
    EXPECT_EQ(ErrorCode(Send(notPresent)), "NOT_PRESENT");

    JsonValue noTransform = Payload("transform.set");
    noTransform.Set("id", JsonValue(node.instanceId));
    EXPECT_EQ(ErrorCode(Send(noTransform)), "BAD_ARG");

    JsonValue unknownPreset = Payload("preset.create");
    unknownPreset.Set("preset", JsonValue("no.such.preset"));
    EXPECT_EQ(ErrorCode(Send(unknownPreset)), "UNKNOWN_PRESET");

    JsonValue noProjectInstantiate = Payload("prefab.instantiate");
    noProjectInstantiate.Set("path", JsonValue("Assets/x.prefab"));
    EXPECT_EQ(ErrorCode(Send(noProjectInstantiate)), "NO_PROJECT");

    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief キーの欠落・型違いは、従来のバスと同じ領域のコードで返る (BAD_ARG に化けない)。
TEST_F(SceneOperatorBackedBusTest, MissingOrWrongTypedKeysKeepTheDomainErrorCodes)
{
    auto& node = m_scene->CreateGameObject("Node");

    JsonValue noComponent = Payload("component.add");
    noComponent.Set("id", JsonValue(node.instanceId));
    EXPECT_EQ(ErrorCode(Send(noComponent)), "UNKNOWN_COMPONENT");

    JsonValue numericComponent = Payload("component.remove");
    numericComponent.Set("id", JsonValue(node.instanceId));
    numericComponent.Set("comp", JsonValue(5));
    EXPECT_EQ(ErrorCode(Send(numericComponent)), "UNKNOWN_COMPONENT");

    EXPECT_EQ(ErrorCode(Send(Payload("node.delete"))), "NODE_NOT_FOUND");

    JsonValue noField = Payload("component.set");
    noField.Set("id", JsonValue(node.instanceId));
    noField.Set("comp", JsonValue("NoSuchComponent"));
    EXPECT_EQ(ErrorCode(Send(noField)), "BAD_ARG");

    JsonValue noOverrideValue = Payload("material.override");
    noOverrideValue.Set("id", JsonValue(node.instanceId));
    EXPECT_EQ(ErrorCode(Send(noOverrideValue)), "NOT_PRESENT");

    JsonValue noPrefabSource = Payload("prefab.apply");
    noPrefabSource.Set("id", JsonValue(node.instanceId));
    EXPECT_EQ(ErrorCode(Send(noPrefabSource)), "NO_PROJECT");

    JsonValue noMaterialPath = Payload("material.assign");
    noMaterialPath.Set("id", JsonValue(node.instanceId));
    EXPECT_EQ(ErrorCode(Send(noMaterialPath)), "MATERIAL_NOT_FOUND");

    EXPECT_EQ(ErrorCode(Send(Payload("material.asset.setShader"))), "MATERIAL_NOT_FOUND");
    EXPECT_EQ(ErrorCode(Send(Payload("prefab.create"))), "NO_PROJECT");

    JsonValue badVector = Payload("transform.set");
    badVector.Set("id", JsonValue(node.instanceId));
    badVector.Set("pos", JsonValue("x"));
    EXPECT_EQ(ErrorCode(Send(badVector)), "BAD_ARG");
    badVector.Set("id", JsonValue("00000000-0000-4000-8000-000000000000"));
    EXPECT_EQ(ErrorCode(Send(badVector)), "NODE_NOT_FOUND");

    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief scene.open は path が無いと BAD_ARG、ホスト未接続なら NO_HOST を返し、ダイアログを開かない。
TEST_F(SceneOperatorBackedBusTest, SceneFileCommandsNeverOpenDialogs)
{
    EXPECT_EQ(ErrorCode(Send(Payload("scene.open"))), "NO_HOST");
    Context().openScenePathImmediate = [](const std::string&) { return true; };
    EXPECT_EQ(ErrorCode(Send(Payload("scene.open"))), "BAD_ARG");
    EXPECT_EQ(ErrorCode(Send(Payload("scene.save"))), "NO_HOST");
    Context().saveScenePathImmediate = [](const std::string&) { return true; };
    EXPECT_EQ(ErrorCode(Send(Payload("scene.save"))), "NO_SCENE_PATH");
}

} // namespace fbzz::tests
