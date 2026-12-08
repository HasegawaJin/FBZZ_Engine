/// @file    FluidSelectionCameraOperatorBusTests.cpp
/// @brief   fluid.* / selection.set / viewport.camera の AI バスが Operator を呼ぶ薄い口になっていること、応答と失敗の符号が従来のままであることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    同じ要求をバスと Operator の両方から行い、状態と履歴が一致することを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Fluid/Bake/WaterfallFluidBake.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/View/Camera.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace fbzz::tests {
namespace {

using editor::ai::JsonValue;

constexpr const char* BUS_PATH = "Assets/VFX/ViaBus.fluid";
constexpr const char* OPERATOR_PATH = "Assets/VFX/ViaOperator.fluid";

class OperatorBusParityTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        Context().projectRoot = ProjectRoot().generic_string();
        Context().undoStack = &m_undo;
        m_dispatcher = std::make_unique<editor::ai::EditorBusDispatcher>(Context());
    }

    void TearDown() override
    {
        m_dispatcher.reset();
        Context().operators = nullptr;
        Context().undoStack = nullptr;
        Context().editorCamera = nullptr;
        EditorFixture::TearDown();
    }

    JsonValue Send(const JsonValue& payload, bool dryRun = false)
    {
        JsonValue root = JsonValue::MakeObject();
        root.Set("protocol", JsonValue(editor::ai::kEditorProtocol));
        root.Set("id", JsonValue("parity"));
        root.Set("kind", JsonValue("command"));
        root.Set("dryRun", JsonValue(dryRun));
        root.Set("payload", payload);
        const std::optional<JsonValue> parsed = editor::ai::ParseJson(m_dispatcher->Handle(editor::ai::SerializeJson(root)), nullptr);
        EXPECT_TRUE(parsed.has_value());
        return parsed.has_value() ? *parsed : JsonValue::MakeObject();
    }

    static JsonValue Payload(const std::string& type)
    {
        JsonValue payload = JsonValue::MakeObject();
        payload.Set("t", JsonValue(type));
        return payload;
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

    JsonValue FluidPayload(const std::string& type, const std::string& path)
    {
        JsonValue payload = Payload(type);
        payload.Set("path", JsonValue(path));
        return payload;
    }

    fluid::FluidRecipe LoadRecipe(const std::string& relative)
    {
        fluid::FluidRecipe recipe;
        EXPECT_TRUE(asset::LoadFluidRecipe(File(relative).generic_string(), recipe)) << relative;
        return recipe;
    }

    editor::UndoStack m_undo; ///< バスと Operator が編集を記録する履歴。
    editor::OperatorRegistry m_registry; ///< テストごとに必要な Operator だけを登録する登録簿。
    std::unique_ptr<editor::ai::EditorBusDispatcher> m_dispatcher; ///< 検証対象のバス。
};

} // namespace

/// @brief fluid.create と fluid.asset.create は同じレシピを書き、履歴名だけ AI 経由が区別される。
TEST_F(OperatorBusParityTest, FluidCreateViaBusAndOperatorWriteTheSameRecipe)
{
    editor::RegisterWaterfallFluidOperators(m_registry);
    Context().operators = &m_registry;

    ASSERT_TRUE(IsOk(Send(FluidPayload("fluid.create", BUS_PATH))));
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Create Fluid");

    editor::OpArgs args;
    args.Set("path", std::string(OPERATOR_PATH));
    const editor::OpResult result = editor::InvokeOperator(Context(), "fluid.asset.create", args);
    ASSERT_TRUE(result.ok) << result.message;
    EXPECT_EQ(m_undo.GetUndoDescription(), "Create Fluid");

    EXPECT_NEAR(LoadRecipe(BUS_PATH).gas.buoyancy, LoadRecipe(OPERATOR_PATH).gas.buoyancy, 1e-6);
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_FALSE(std::filesystem::exists(File(OPERATOR_PATH)));
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_FALSE(std::filesystem::exists(File(BUS_PATH)));
}

/// @brief 登録簿が結線されていない文脈でも、バスは同じ Operator の定義で動く。
TEST_F(OperatorBusParityTest, FluidBusWorksWithoutAnEditorOperatorRegistry)
{
    ASSERT_EQ(Context().operators, nullptr);
    const JsonValue created = Send(FluidPayload("fluid.create", BUS_PATH));
    ASSERT_TRUE(IsOk(created));
    EXPECT_EQ(created.Find("result")->Find("path")->AsString(), BUS_PATH);
    EXPECT_EQ(created.Find("result")->Find("overwrote")->AsBool(), false);
}

/// @brief dryRun は書き込まずに従来どおり would と detail を返し、失敗の符号は変わらない。
TEST_F(OperatorBusParityTest, FluidDryRunAndFailuresKeepTheWireContract)
{
    const JsonValue dry = Send(FluidPayload("fluid.create", BUS_PATH), true);
    ASSERT_TRUE(IsOk(dry));
    EXPECT_TRUE(dry.Find("result")->Find("dryRun")->AsBool());
    EXPECT_EQ(dry.Find("result")->Find("would")->AsString(), "fluid.create");
    ASSERT_NE(dry.Find("result")->Find("detail"), nullptr);
    EXPECT_FALSE(std::filesystem::exists(File(BUS_PATH)));
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    ASSERT_TRUE(IsOk(Send(FluidPayload("fluid.create", BUS_PATH))));
    EXPECT_EQ(ErrorCode(Send(FluidPayload("fluid.create", BUS_PATH))), "FLUID_EXISTS");
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);
    EXPECT_EQ(ErrorCode(Send(FluidPayload("fluid.create", "Assets/VFX/Bad.txt"))), "BAD_PATH");

    JsonValue unknown = FluidPayload("fluid.set", BUS_PATH);
    JsonValue fields = JsonValue::MakeObject();
    fields.Set("nope.key", JsonValue(1));
    unknown.Set("fields", std::move(fields));
    EXPECT_EQ(ErrorCode(Send(unknown)), "UNKNOWN_FIELD");
    EXPECT_EQ(ErrorCode(Send(FluidPayload("fluid.set", BUS_PATH))), "BAD_ARG");

    JsonValue badList = FluidPayload("fluid.addOperator", BUS_PATH);
    badList.Set("list", JsonValue("nothing"));
    EXPECT_EQ(ErrorCode(Send(badList)), "BAD_ARG");

    EXPECT_EQ(ErrorCode(Send(FluidPayload("fluid.bake", BUS_PATH))), "SERVICE_UNAVAILABLE");
    EXPECT_EQ(ErrorCode(Send(FluidPayload("fluid.preview", BUS_PATH), true)), "SERVICE_UNAVAILABLE");
    EXPECT_EQ(ErrorCode(Send(Payload("fluid.cancel"))), "BAD_ARG");
}

/// @brief 部品の追加は Operator 経由でも Undo で戻り、editor.transaction に束ねられる。
TEST_F(OperatorBusParityTest, FluidAddOperatorIsUndoableAndTransactional)
{
    ASSERT_TRUE(IsOk(Send(FluidPayload("fluid.create", BUS_PATH))));
    const std::size_t before = LoadRecipe(BUS_PATH).forces.size();

    JsonValue add = FluidPayload("fluid.addOperator", BUS_PATH);
    add.Set("list", JsonValue("force"));
    JsonValue commands = JsonValue::MakeArray();
    commands.Push(add);
    commands.Push(add);
    JsonValue transaction = Payload("editor.transaction");
    transaction.Set("label", JsonValue("two forces"));
    transaction.Set("cmds", std::move(commands));
    ASSERT_TRUE(IsOk(Send(transaction)));
    EXPECT_EQ(LoadRecipe(BUS_PATH).forces.size(), before + 2);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(LoadRecipe(BUS_PATH).forces.size(), before);
}

/// @brief 同じ .fluid への fluid.set を 2 つ束ねても、両方の変更が残り、1 回の Undo で元へ戻る。
TEST_F(OperatorBusParityTest, FluidSetOnDifferentKeysInOneTransactionKeepsBoth)
{
    ASSERT_TRUE(IsOk(Send(FluidPayload("fluid.create", BUS_PATH))));
    const fluid::FluidRecipe original = LoadRecipe(BUS_PATH);

    JsonValue firstFields = JsonValue::MakeObject();
    firstFields.Set("gas.buoyancy", JsonValue(2.5));
    JsonValue first = FluidPayload("fluid.set", BUS_PATH);
    first.Set("fields", std::move(firstFields));
    JsonValue secondFields = JsonValue::MakeObject();
    secondFields.Set("render.opacity", JsonValue(7.5));
    JsonValue second = FluidPayload("fluid.set", BUS_PATH);
    second.Set("fields", std::move(secondFields));

    JsonValue commands = JsonValue::MakeArray();
    commands.Push(std::move(first));
    commands.Push(std::move(second));
    JsonValue transaction = Payload("editor.transaction");
    transaction.Set("label", JsonValue("two keys"));
    transaction.Set("cmds", std::move(commands));
    ASSERT_TRUE(IsOk(Send(transaction)));

    const fluid::FluidRecipe edited = LoadRecipe(BUS_PATH);
    EXPECT_NEAR(edited.gas.buoyancy, 2.5f, 1e-5);
    EXPECT_NEAR(edited.render.opacity, 7.5f, 1e-5);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_NEAR(LoadRecipe(BUS_PATH).gas.buoyancy, original.gas.buoyancy, 1e-5);
    EXPECT_NEAR(LoadRecipe(BUS_PATH).render.opacity, original.render.opacity, 1e-5);
    ASSERT_TRUE(m_undo.Redo());
    EXPECT_NEAR(LoadRecipe(BUS_PATH).gas.buoyancy, 2.5f, 1e-5);
    EXPECT_NEAR(LoadRecipe(BUS_PATH).render.opacity, 7.5f, 1e-5);
}

/// @brief selection.set はバスと Operator で同じ選択になり、dryRun は選択を変えない。
TEST_F(OperatorBusParityTest, SelectionSetViaBusAndOperatorSelectTheSameNodes)
{
    editor::RegisterInspectorOperators(m_registry);
    Context().operators = &m_registry;
    auto& scene = AttachScene();
    auto& first = scene.CreateGameObject("A");
    auto& second = scene.CreateGameObject("B");

    JsonValue ids = JsonValue::MakeArray();
    ids.Push(JsonValue(second.instanceId));
    ids.Push(JsonValue("00000000-0000-4000-8000-000000000000"));
    JsonValue request = Payload("selection.set");
    request.Set("ids", ids);

    const JsonValue dry = Send(request, true);
    ASSERT_TRUE(IsOk(dry));
    EXPECT_EQ(dry.Find("result")->Find("resolved")->AsInt(), 1);
    EXPECT_EQ(dry.Find("result")->Find("missing")->AsInt(), 1);
    EXPECT_TRUE(Context().selectedEntities.empty());

    const JsonValue viaBus = Send(request);
    ASSERT_TRUE(IsOk(viaBus));
    EXPECT_EQ(viaBus.Find("result")->Find("selected")->AsInt(), 1);
    EXPECT_EQ(viaBus.Find("result")->Find("missing")->AsInt(), 1);
    ASSERT_EQ(Context().selectedEntities.size(), 1u);
    EXPECT_EQ(Context().selectedEntities[0], second.GetID());

    editor::OpData operatorIds = editor::OpData::MakeArray();
    operatorIds.Push(editor::OpData(first.instanceId));
    editor::OpArgs args;
    args.Set("ids", operatorIds);
    ASSERT_TRUE(editor::InvokeOperator(Context(), "selection.set", args).ok);
    ASSERT_EQ(Context().selectedEntities.size(), 1u);
    EXPECT_EQ(Context().selectedEntities[0], first.GetID());
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    EXPECT_EQ(ErrorCode(Send(Payload("selection.set"))), "BAD_ARG");
    Context().activeScene = nullptr;
    EXPECT_EQ(ErrorCode(Send(request)), "NO_SCENE");
}

/// @brief viewport.camera はバスと Operator で同じカメラ位置になり、失敗の符号は従来のまま。
TEST_F(OperatorBusParityTest, ViewportCameraViaBusAndOperatorMoveTheSameCamera)
{
    editor::RegisterGameViewportOperators(m_registry);
    Context().operators = &m_registry;

    JsonValue position = JsonValue::MakeArray();
    position.Push(JsonValue(1.0));
    position.Push(JsonValue(2.0));
    position.Push(JsonValue(3.0));
    JsonValue request = Payload("viewport.camera");
    request.Set("position", position);
    EXPECT_EQ(ErrorCode(Send(request)), "NO_CAMERA");

    renderer::Camera camera;
    Context().editorCamera = &camera;
    EXPECT_EQ(ErrorCode(Send(Payload("viewport.camera"))), "BAD_ARG");

    const JsonValue dry = Send(request, true);
    ASSERT_TRUE(IsOk(dry));
    EXPECT_EQ(dry.Find("result")->Find("would")->AsString(), "viewport.camera");
    EXPECT_NE(camera.m_position.x, 1.0f);

    const JsonValue viaBus = Send(request);
    ASSERT_TRUE(IsOk(viaBus));
    EXPECT_FLOAT_EQ(camera.m_position.x, 1.0f);
    EXPECT_FLOAT_EQ(camera.m_position.z, 3.0f);
    ASSERT_NE(viaBus.Find("result")->Find("position"), nullptr);
    EXPECT_TRUE(viaBus.Find("result")->Find("position")->IsArray());
    EXPECT_EQ(viaBus.Find("result")->Find("lookAt"), nullptr);

    editor::OpArgs args;
    args.Set("position", math::Vector3{ 4.0f, 5.0f, 6.0f });
    ASSERT_TRUE(editor::InvokeOperator(Context(), "viewport.set_camera", args).ok);
    EXPECT_FLOAT_EQ(camera.m_position.y, 5.0f);

    // 3 つの数でない position は «指定なし» として読み飛ばす (従来の挙動)。
    JsonValue malformed = Payload("viewport.camera");
    JsonValue shortVector = JsonValue::MakeArray();
    shortVector.Push(JsonValue(1.0));
    malformed.Set("position", shortVector);
    malformed.Set("targetId", JsonValue(7));
    EXPECT_EQ(ErrorCode(Send(malformed)), "BAD_ARG");
    malformed.Set("lookAt", position);
    EXPECT_TRUE(IsOk(Send(malformed)));
    EXPECT_FLOAT_EQ(camera.m_position.y, 5.0f);

    JsonValue missing = Payload("viewport.camera");
    missing.Set("targetId", JsonValue("00000000-0000-4000-8000-000000000000"));
    EXPECT_EQ(ErrorCode(Send(missing)), "NODE_NOT_FOUND");
}

} // namespace fbzz::tests
