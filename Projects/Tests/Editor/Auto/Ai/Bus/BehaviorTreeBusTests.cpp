/// @file    BehaviorTreeBusTests.cpp
/// @brief   AI バスの bt.* 構造編集が Operator を呼ぶ薄い口になっていること、wire の符号と履歴が従来と同じであることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    バスと Operator に同じ編集の実体を 2 つ持たせると、dryRun・Undo・検証が経路ごとに食い違う。ここでは同じ要求を両方の口から行い、保存された .behaviortree と履歴が一致することを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Core/Util/FileSystem.hpp>
#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/GraphEditor/BehaviorTreeOps.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/AI/BehaviorTreeAsset.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

namespace fbzz::tests {
namespace {

using editor::ai::JsonValue;

constexpr const char* TREE_PATH = "Assets/AI/Viaoperator.behaviortree";
constexpr const char* OTHER_TREE_PATH = "Assets/AI/Viabus.behaviortree";

JsonValue Payload(const std::string& type, const std::string& path)
{
    JsonValue payload = JsonValue::MakeObject();
    payload.Set("t", JsonValue(type));
    if (!path.empty()) {
        payload.Set("path", JsonValue(path));
    }
    return payload;
}

class BehaviorTreeBusTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        Context().projectRoot = ProjectRoot().generic_string();
        Context().undoStack = &m_undo;
        ASSERT_TRUE(util::FileSystem::EnsureDirectory(File("Assets/AI")));
        m_dispatcher = std::make_unique<editor::ai::EditorBusDispatcher>(Context());
    }

    void TearDown() override
    {
        m_dispatcher.reset();
        Context().operators = nullptr;
        Context().undoStack = nullptr;
        EditorFixture::TearDown();
    }

    /// @brief Selector のルートと、その子の Wait 1 つからなる木を書く。
    void SeedTree(const std::string& relative)
    {
        fbzz::ai::BehaviorTreeAsset tree;
        tree.name = "Seed";
        editor::btops::AddNode(tree, fbzz::ai::BTNodeType::Selector, "Root", 0, 0.0f, 0.0f, false);
        editor::btops::AddNode(tree, fbzz::ai::BTNodeType::Wait, "Pause", 1, 0.0f, 0.0f, false);
        fbzz::ai::EnsureReservedBlackboardKeys(tree);
        ASSERT_TRUE(fbzz::ai::SaveBehaviorTreeAsset(File(relative).generic_string(), tree));
    }

    std::string ReadFile(const std::string& relative)
    {
        std::ifstream stream(File(relative), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    }

    JsonValue Send(const JsonValue& payload, bool dryRun = false)
    {
        JsonValue root = JsonValue::MakeObject();
        root.Set("protocol", JsonValue(editor::ai::kEditorProtocol));
        root.Set("id", JsonValue("behavior-tree"));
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

    /// @brief 応答 result.detail を返す。無ければ nullptr。
    static const JsonValue* Detail(const JsonValue& response)
    {
        const JsonValue* result = response.Find("result");
        return result != nullptr ? result->Find("detail") : nullptr;
    }

    editor::UndoStack m_undo; ///< バスと Operator が編集を記録する履歴。
    editor::OperatorRegistry m_registry; ///< テストごとに必要な Operator だけを登録する登録簿。
    std::unique_ptr<editor::ai::EditorBusDispatcher> m_dispatcher; ///< 検証対象のバス。
};

} // namespace

/// @brief 同じノード追加をバスと Operator から行うと、保存される木も履歴の件数も一致する。履歴名は AI 経由だけ区別される。
TEST_F(BehaviorTreeBusTest, BusAndOperatorProduceTheSameDocument)
{
    editor::RegisterBehaviorTreeOperators(m_registry);
    Context().operators = &m_registry;
    SeedTree(TREE_PATH);
    SeedTree(OTHER_TREE_PATH);

    JsonValue add = Payload("bt.node.add", OTHER_TREE_PATH);
    add.Set("nodeType", JsonValue("Wait"));
    add.Set("parentId", JsonValue(1));
    add.Set("name", JsonValue("Added"));
    const JsonValue busResponse = Send(add);
    ASSERT_TRUE(IsOk(busResponse)) << editor::ai::SerializeJson(busResponse);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Add Behavior Tree Node");

    editor::OpArgs args;
    args.Set("path", std::string(TREE_PATH));
    args.Set("nodeType", std::string("Wait"));
    args.Set("parentId", 1);
    args.Set("name", std::string("Added"));
    const editor::OpResult operatorResult = editor::InvokeOperator(Context(), "bt.node_add", args);
    ASSERT_TRUE(operatorResult.ok) << operatorResult.message;
    EXPECT_EQ(m_undo.GetUndoDescription(), "Add Behavior Tree Node");

    EXPECT_EQ(ReadFile(TREE_PATH), ReadFile(OTHER_TREE_PATH));
    EXPECT_NE(ReadFile(TREE_PATH).find("Added"), std::string::npos);

    // どちらの経路の編集も 1 回の Undo で戻る。
    ASSERT_TRUE(m_undo.Undo());
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(ReadFile(TREE_PATH).find("Added"), std::string::npos);
    EXPECT_EQ(ReadFile(OTHER_TREE_PATH).find("Added"), std::string::npos);
}

/// @brief 登録簿が結線されていない文脈でも、バスは同じ Operator の定義で動く。
TEST_F(BehaviorTreeBusTest, BusWorksWithoutAnEditorOperatorRegistry)
{
    ASSERT_EQ(Context().operators, nullptr);
    SeedTree(TREE_PATH);

    JsonValue add = Payload("bt.blackboard.add", TREE_PATH);
    add.Set("name", JsonValue("Alert"));
    add.Set("type", JsonValue("bool"));
    ASSERT_TRUE(IsOk(Send(add)));
    EXPECT_NE(ReadFile(TREE_PATH).find("Alert"), std::string::npos);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Add Blackboard Key");

    JsonValue field = Payload("bt.node.setField", TREE_PATH);
    field.Set("nodeId", JsonValue(2));
    field.Set("field", JsonValue("duration"));
    field.Set("value", JsonValue(2.5));
    ASSERT_TRUE(IsOk(Send(field)));
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Set Behavior Tree Field");

    JsonValue layout = Payload("bt.autoLayout", TREE_PATH);
    ASSERT_TRUE(IsOk(Send(layout)));
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Auto Layout Behavior Tree");
    EXPECT_EQ(m_undo.GetHistorySize(), 3u);
}

/// @brief dryRun は Operator を呼んでもファイルにも履歴にも触れない。副作用の予告 (detail) は返す。
TEST_F(BehaviorTreeBusTest, DryRunLeavesTheDocumentAndHistoryUntouched)
{
    SeedTree(TREE_PATH);
    const std::string before = ReadFile(TREE_PATH);

    JsonValue add = Payload("bt.node.add", TREE_PATH);
    add.Set("nodeType", JsonValue("Wait"));
    add.Set("parentId", JsonValue(1));
    ASSERT_TRUE(IsOk(Send(add, true)));

    JsonValue remove = Payload("bt.node.remove", TREE_PATH);
    remove.Set("nodeId", JsonValue(2));
    ASSERT_TRUE(IsOk(Send(remove, true)));

    JsonValue layout = Payload("bt.autoLayout", TREE_PATH);
    ASSERT_TRUE(IsOk(Send(layout, true)));

    JsonValue duplicate = Payload("bt.node.duplicate", TREE_PATH);
    duplicate.Set("nodeId", JsonValue(2));
    const JsonValue duplicateResponse = Send(duplicate, true);
    ASSERT_TRUE(IsOk(duplicateResponse)) << editor::ai::SerializeJson(duplicateResponse);
    const JsonValue* detail = Detail(duplicateResponse);
    ASSERT_NE(detail, nullptr);
    EXPECT_NE(detail->Find("rootNodeId"), nullptr);
    EXPECT_NE(detail->Find("idMap"), nullptr);

    const JsonValue repairResponse = Send(Payload("bt.repair", TREE_PATH), true);
    ASSERT_TRUE(IsOk(repairResponse));
    const JsonValue* repairDetail = Detail(repairResponse);
    ASSERT_NE(repairDetail, nullptr);
    EXPECT_NE(repairDetail->Find("repaired"), nullptr);
    EXPECT_NE(repairDetail->Find("remaining"), nullptr);

    EXPECT_EQ(ReadFile(TREE_PATH), before);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief editor.transaction は bt.* の編集を 1 つの Undo 単位へ束ね、1 回の Undo で全部戻る。
TEST_F(BehaviorTreeBusTest, TransactionGroupsEditsIntoOneUndoStep)
{
    SeedTree(TREE_PATH);
    const std::string before = ReadFile(TREE_PATH);

    JsonValue add = Payload("bt.blackboard.add", TREE_PATH);
    add.Set("name", JsonValue("Alert"));
    JsonValue order = Payload("bt.node.setOrder", TREE_PATH);
    order.Set("nodeId", JsonValue(2));
    order.Set("order", JsonValue(5));

    JsonValue commands = JsonValue::MakeArray();
    commands.Push(add);
    commands.Push(order);
    JsonValue transaction = Payload("editor.transaction", "");
    transaction.Set("label", JsonValue("Group"));
    transaction.Set("cmds", std::move(commands));

    ASSERT_TRUE(IsOk(Send(transaction)));
    EXPECT_NE(ReadFile(TREE_PATH), before);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(ReadFile(TREE_PATH), before);
}

/// @brief 失敗の符号は従来のバスの応答と同じで、失敗した編集はファイルも履歴も変えない。
TEST_F(BehaviorTreeBusTest, FailuresKeepTheWireErrorCodes)
{
    SeedTree(TREE_PATH);
    const std::string before = ReadFile(TREE_PATH);

    // path が無い・存在しない・projectRoot の外。
    EXPECT_EQ(ErrorCode(Send(Payload("bt.autoLayout", ""))), "BT_NOT_FOUND");
    EXPECT_EQ(ErrorCode(Send(Payload("bt.repair", "Assets/AI/Missing.behaviortree"))), "BT_NOT_FOUND");
    EXPECT_EQ(ErrorCode(Send(Payload("bt.repair", "../Outside.behaviortree"))), "BT_NOT_FOUND");

    JsonValue unknownType = Payload("bt.node.add", TREE_PATH);
    unknownType.Set("nodeType", JsonValue("NoSuchNode"));
    EXPECT_EQ(ErrorCode(Send(unknownType)), "BAD_ARG");

    JsonValue secondRoot = Payload("bt.node.add", TREE_PATH);
    secondRoot.Set("nodeType", JsonValue("Wait"));
    EXPECT_EQ(ErrorCode(Send(secondRoot)), "BT_ROOT_EXISTS");

    JsonValue badParent = Payload("bt.node.add", TREE_PATH);
    badParent.Set("nodeType", JsonValue("Wait"));
    badParent.Set("parentId", JsonValue(99));
    EXPECT_EQ(ErrorCode(Send(badParent)), "BT_REPARENT_REJECTED");

    JsonValue removeMissing = Payload("bt.node.remove", TREE_PATH);
    removeMissing.Set("nodeId", JsonValue(99));
    EXPECT_EQ(ErrorCode(Send(removeMissing)), "BT_NODE_NOT_FOUND");

    JsonValue orderMissingValue = Payload("bt.node.setOrder", TREE_PATH);
    orderMissingValue.Set("nodeId", JsonValue(2));
    EXPECT_EQ(ErrorCode(Send(orderMissingValue)), "BAD_ARG");

    JsonValue reparentSelf = Payload("bt.node.setParent", TREE_PATH);
    reparentSelf.Set("nodeId", JsonValue(2));
    reparentSelf.Set("parentId", JsonValue(2));
    EXPECT_EQ(ErrorCode(Send(reparentSelf)), "BT_REPARENT_REJECTED");

    JsonValue rootDuplicate = Payload("bt.node.duplicate", TREE_PATH);
    rootDuplicate.Set("nodeId", JsonValue(1));
    EXPECT_EQ(ErrorCode(Send(rootDuplicate)), "BT_ROOT_EXISTS");

    JsonValue unknownField = Payload("bt.node.setField", TREE_PATH);
    unknownField.Set("nodeId", JsonValue(2));
    unknownField.Set("field", JsonValue("noSuchField"));
    unknownField.Set("value", JsonValue(1));
    EXPECT_EQ(ErrorCode(Send(unknownField)), "BT_UNKNOWN_FIELD");

    JsonValue notApplicable = Payload("bt.node.setField", TREE_PATH);
    notApplicable.Set("nodeId", JsonValue(1));
    notApplicable.Set("field", JsonValue("duration"));
    notApplicable.Set("value", JsonValue(1));
    EXPECT_EQ(ErrorCode(Send(notApplicable)), "BT_FIELD_NOT_APPLICABLE");

    JsonValue keyOnWait = Payload("bt.node.setField", TREE_PATH);
    keyOnWait.Set("nodeId", JsonValue(2));
    keyOnWait.Set("field", JsonValue("keyName"));
    keyOnWait.Set("value", JsonValue("NoSuchKey"));
    EXPECT_EQ(ErrorCode(Send(keyOnWait)), "BT_FIELD_NOT_APPLICABLE");

    JsonValue noKeyName = Payload("bt.blackboard.add", TREE_PATH);
    EXPECT_EQ(ErrorCode(Send(noKeyName)), "BAD_ARG");

    fbzz::ai::BehaviorTreeAsset loaded;
    ASSERT_TRUE(fbzz::ai::ParseBehaviorTreeAsset(File(TREE_PATH).generic_string(), loaded));
    ASSERT_FALSE(loaded.blackboard.empty());
    JsonValue duplicateKey = Payload("bt.blackboard.add", TREE_PATH);
    duplicateKey.Set("name", JsonValue(loaded.blackboard.front().name));
    EXPECT_EQ(ErrorCode(Send(duplicateKey)), "BT_KEY_EXISTS");

    JsonValue reservedKey = Payload("bt.blackboard.remove", TREE_PATH);
    reservedKey.Set("name", JsonValue(loaded.blackboard.front().name));
    EXPECT_EQ(ErrorCode(Send(reservedKey)), "BT_KEY_RESERVED");

    JsonValue missingKey = Payload("bt.blackboard.remove", TREE_PATH);
    missingKey.Set("name", JsonValue("NoSuchKey"));
    EXPECT_EQ(ErrorCode(Send(missingKey)), "BT_KEY_NOT_FOUND");

    JsonValue missingTemplate = Payload("bt.template.apply", "Assets/AI/FromTemplate.behaviortree");
    missingTemplate.Set("template", JsonValue("NoSuchTemplate"));
    EXPECT_EQ(ErrorCode(Send(missingTemplate)), "BT_TEMPLATE_NOT_FOUND");

    EXPECT_EQ(ReadFile(TREE_PATH), before);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief テンプレートの取り込みは新規ファイルを作り、Undo で消す。上書きなら Undo で元へ戻す。
TEST_F(BehaviorTreeBusTest, TemplateApplyCreatesTheFileAndUndoRemovesIt)
{
    ASSERT_TRUE(util::FileSystem::EnsureDirectory(File("Assets/AI/Templates")));
    SeedTree("Assets/AI/Templates/Basic.behaviortree");
    const std::string output = "Assets/AI/FromTemplate.behaviortree";

    JsonValue apply = Payload("bt.template.apply", output);
    apply.Set("template", JsonValue("Basic"));
    const JsonValue response = Send(apply);
    ASSERT_TRUE(IsOk(response)) << editor::ai::SerializeJson(response);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Apply Behavior Tree Template");
    ASSERT_TRUE(std::filesystem::exists(File(output)));

    const JsonValue* detail = Detail(response);
    ASSERT_NE(detail, nullptr);
    ASSERT_NE(detail->Find("nodeCount"), nullptr);
    EXPECT_EQ(detail->Find("nodeCount")->AsInt(), 2);
    ASSERT_NE(detail->Find("overwrote"), nullptr);
    EXPECT_FALSE(detail->Find("overwrote")->AsBool());
    ASSERT_NE(detail->Find("roots"), nullptr);
    EXPECT_EQ(detail->Find("roots")->AsArray().size(), 1u);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_FALSE(std::filesystem::exists(File(output)));
}

/// @brief bt.auto_layout は path を渡すとそのファイルを整列し、バスと Operator で座標が一致する。
TEST_F(BehaviorTreeBusTest, AutoLayoutOperatorSharesTheBusImplementation)
{
    editor::RegisterBehaviorTreeOperators(m_registry);
    Context().operators = &m_registry;
    SeedTree(TREE_PATH);
    SeedTree(OTHER_TREE_PATH);

    ASSERT_TRUE(IsOk(Send(Payload("bt.autoLayout", OTHER_TREE_PATH))));

    editor::OpArgs args;
    args.Set("path", std::string(TREE_PATH));
    const editor::OpResult result = editor::InvokeOperator(Context(), "bt.auto_layout", args);
    ASSERT_TRUE(result.ok) << result.message;
    EXPECT_EQ(m_undo.GetUndoDescription(), "Auto Layout Behavior Tree");
    EXPECT_EQ(ReadFile(TREE_PATH), ReadFile(OTHER_TREE_PATH));
}

} // namespace fbzz::tests
