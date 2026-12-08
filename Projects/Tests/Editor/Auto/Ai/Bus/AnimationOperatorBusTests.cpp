/// @file    AnimationOperatorBusTests.cpp
/// @brief   AI バスの animation.* / avatarMask.write が Animator 編集の Operator を呼ぶ薄い口になっていること、wire の契約 (符号・応答・Undo) が保たれていることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    バスと Operator に同じ編集の実体を 2 つ持たせると、dryRun・Undo・検証が経路ごとに食い違う。ここでは同じ要求をバスと Operator の両方から行い、状態と履歴が一致することを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Core/Util/FileSystem.hpp>
#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::tests {
namespace {

using editor::ai::JsonValue;

class AnimationOperatorBusTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        m_scene = &AttachScene();
        Context().undoStack = &m_undo;
        Context().markSceneDirty = [this]() { Context().sceneDirty = true; };
        m_dispatcher = std::make_unique<editor::ai::EditorBusDispatcher>(Context());
        m_character = &m_scene->CreateGameObject("Character");
        m_animator = &m_character->AddComponent<scene::AnimatorComponent>();
    }

    void TearDown() override
    {
        m_dispatcher.reset();
        Context().operators = nullptr;
        Context().undoStack = nullptr;
        Context().markSceneDirty = {};
        EditorFixture::TearDown();
    }

    /// @brief 型名と対象を持つ payload を作る。
    JsonValue Payload(const std::string& type, const scene::GameObject* target = nullptr) const
    {
        JsonValue payload = JsonValue::MakeObject();
        payload.Set("t", JsonValue(type));
        payload.Set("id", JsonValue((target != nullptr ? target : m_character)->instanceId));
        return payload;
    }

    /// @brief 1 要求をバスへ送り、応答の JSON を返す。
    JsonValue Send(const JsonValue& payload, bool dryRun = false, const char* kind = "command")
    {
        JsonValue root = JsonValue::MakeObject();
        root.Set("protocol", JsonValue(editor::ai::kEditorProtocol));
        root.Set("id", JsonValue("animation-operator"));
        root.Set("kind", JsonValue(kind));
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

    /// @brief 成功応答の result。無ければ空のオブジェクト。
    static JsonValue ResultOf(const JsonValue& response)
    {
        const JsonValue* result = response.Find("result");
        return result != nullptr ? *result : JsonValue::MakeObject();
    }

    /// @brief 編集 1 件を送り、成功を確かめる。
    void SendOk(const JsonValue& payload)
    {
        const JsonValue response = Send(payload);
        ASSERT_TRUE(IsOk(response)) << editor::ai::SerializeJson(response);
    }

    /// @brief Idle と Run の 2 ステートを作る。
    void AddIdleAndRun()
    {
        for (const char* name : { "Idle", "Run" }) {
            JsonValue addState = Payload("animation.addState");
            addState.Set("name", JsonValue(name));
            SendOk(addState);
        }
    }

    scene::Scene* m_scene = nullptr;                 ///< テストが操作する、Context に繋いだシーン。
    scene::GameObject* m_character = nullptr;        ///< Animator を持つ GameObject。
    scene::AnimatorComponent* m_animator = nullptr;  ///< m_character の Animator。
    editor::UndoStack m_undo;                        ///< バスと Operator が編集を記録する履歴。
    editor::OperatorRegistry m_registry;             ///< Operator 側の呼び出しに使う登録簿。
    std::unique_ptr<editor::ai::EditorBusDispatcher> m_dispatcher; ///< 検証対象のバス。
};

} // namespace

/// @brief 同じ ステート追加をバスと Operator から行うと、状態も Undo も一致する。履歴名は AI 経由だけ区別される。
TEST_F(AnimationOperatorBusTest, BusAddStateAndOperatorAddStateProduceTheSameState)
{
    editor::RegisterAnimationOperators(m_registry);
    Context().operators = &m_registry;
    auto& other = m_scene->CreateGameObject("Other");
    auto& otherAnimator = other.AddComponent<scene::AnimatorComponent>();

    JsonValue addState = Payload("animation.addState");
    addState.Set("name", JsonValue("Idle"));
    addState.Set("clipName", JsonValue("IdleClip"));
    addState.Set("speed", JsonValue(1.5));
    ASSERT_TRUE(IsOk(Send(addState)));
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Add Animator State");

    editor::OpArgs args;
    args.Set("node", other.instanceId);
    args.Set("name", std::string("Idle"));
    args.Set("clipName", std::string("IdleClip"));
    args.Set("speed", 1.5f);
    const editor::OpResult result = editor::InvokeOperator(Context(), "animation.add_state", args);
    ASSERT_TRUE(result.ok) << result.message;
    EXPECT_EQ(m_undo.GetUndoDescription(), "Add Animator State");

    ASSERT_EQ(m_animator->states.size(), 1u);
    ASSERT_EQ(otherAnimator.states.size(), 1u);
    EXPECT_EQ(m_animator->states[0].name, otherAnimator.states[0].name);
    EXPECT_EQ(m_animator->states[0].clipName, otherAnimator.states[0].clipName);
    EXPECT_FLOAT_EQ(m_animator->states[0].speed, otherAnimator.states[0].speed);
    EXPECT_EQ(m_animator->defaultStateName, "Idle");
    EXPECT_EQ(otherAnimator.defaultStateName, "Idle");

    // どちらの経路の編集も 1 回の Undo で戻る。
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_TRUE(otherAnimator.states.empty());
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_TRUE(m_animator->states.empty());
}

/// @brief 登録簿が結線されていない文脈でも、バスは同じ Operator の定義で動く。
TEST_F(AnimationOperatorBusTest, BusWorksWithoutAnEditorOperatorRegistry)
{
    ASSERT_EQ(Context().operators, nullptr);
    JsonValue addParameter = Payload("animation.addParameter");
    addParameter.Set("name", JsonValue("speed"));
    addParameter.Set("type", JsonValue("float"));
    addParameter.Set("value", JsonValue(2.5));
    ASSERT_TRUE(IsOk(Send(addParameter)));
    ASSERT_EQ(m_animator->parameters.size(), 1u);
    EXPECT_EQ(m_animator->parameters[0].name, "speed");
    EXPECT_FLOAT_EQ(m_animator->parameters[0].floatValue, 2.5f);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Add Animator Parameter");
}

/// @brief dryRun は Operator を呼んでもシーンにも履歴にも触れない。
TEST_F(AnimationOperatorBusTest, DryRunBuildsTheCommandWithoutApplyingIt)
{
    JsonValue addState = Payload("animation.addState");
    addState.Set("name", JsonValue("Idle"));
    ASSERT_TRUE(IsOk(Send(addState, true)));

    JsonValue addParameter = Payload("animation.addParameter");
    addParameter.Set("name", JsonValue("speed"));
    ASSERT_TRUE(IsOk(Send(addParameter, true)));

    JsonValue addLayer = Payload("animation.addLayer");
    addLayer.Set("name", JsonValue("Upper"));
    ASSERT_TRUE(IsOk(Send(addLayer, true)));

    EXPECT_TRUE(m_animator->states.empty());
    EXPECT_TRUE(m_animator->parameters.empty());
    EXPECT_TRUE(m_animator->layers.empty());
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    // 直接実行の型の dryRun も、Animator を書き換えない (playing の既定値は true なので、先に止めておく)。
    m_animator->playing = false;
    JsonValue control = Payload("animation.control");
    control.Set("action", JsonValue("play"));
    ASSERT_TRUE(IsOk(Send(control, true)));
    EXPECT_FALSE(m_animator->playing);
}

/// @brief 直接実行の型の dryRun は実行と同じ検証を通り、従来の応答 {dryRun, would} を返して状態を変えない。
TEST_F(AnimationOperatorBusTest, DirectCommandDryRunValidatesAndPreviewsWithoutChangingState)
{
    JsonValue addParameter = Payload("animation.addParameter");
    addParameter.Set("name", JsonValue("speed"));
    SendOk(addParameter);
    AddIdleAndRun();

    JsonValue control = Payload("animation.control");
    control.Set("action", JsonValue("seek"));
    control.Set("time", JsonValue(2.0));
    control.Set("state", JsonValue("Run"));
    const JsonValue controlPreview = ResultOf(Send(control, true));
    ASSERT_NE(controlPreview.Find("would"), nullptr);
    EXPECT_EQ(controlPreview.Find("would")->AsString(), "animation.control:seek");
    EXPECT_TRUE(controlPreview.Find("dryRun")->AsBool());
    EXPECT_FLOAT_EQ(m_animator->stateTime, 0.0f);
    EXPECT_NE(m_animator->currentStateName, "Run");

    JsonValue badAction = Payload("animation.control");
    badAction.Set("action", JsonValue("rewind"));
    EXPECT_EQ(ErrorCode(Send(badAction, true)), "BAD_ARG");
    JsonValue unknownState = Payload("animation.control");
    unknownState.Set("action", JsonValue("play"));
    unknownState.Set("state", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(unknownState, true)), "STATE_NOT_FOUND");

    JsonValue setParameter = Payload("animation.setParameter");
    setParameter.Set("name", JsonValue("speed"));
    setParameter.Set("value", JsonValue(9.0));
    const JsonValue parameterPreview = ResultOf(Send(setParameter, true));
    ASSERT_NE(parameterPreview.Find("would"), nullptr);
    EXPECT_EQ(parameterPreview.Find("would")->AsString(), "animation.setParameter:speed");
    EXPECT_FLOAT_EQ(m_animator->parameters[0].floatValue, 0.0f);

    JsonValue missingValue = Payload("animation.setParameter");
    missingValue.Set("name", JsonValue("speed"));
    EXPECT_EQ(ErrorCode(Send(missingValue, true)), "BAD_ARG");
    JsonValue unknownParameter = Payload("animation.setParameter");
    unknownParameter.Set("name", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(unknownParameter, true)), "PARAM_NOT_FOUND");

    testkit::TempDir project{"avatar-mask-dry-run"};
    ASSERT_TRUE(project.IsValid());
    Context().projectRoot = util::FileSystem::PathToUtf8(project.Path());
    JsonValue create = JsonValue::MakeObject();
    create.Set("t", JsonValue("avatarMask.write"));
    create.Set("path", JsonValue("Masks/dry.mask"));
    create.Set("action", JsonValue("create"));
    const JsonValue maskPreview = ResultOf(Send(create, true));
    ASSERT_NE(maskPreview.Find("would"), nullptr);
    EXPECT_EQ(maskPreview.Find("would")->AsString(), "avatarMask.create");
    EXPECT_FALSE(std::filesystem::exists(project.Path() / "Masks" / "dry.mask"));

    JsonValue clear = create;
    clear.Set("action", JsonValue("clear"));
    EXPECT_EQ(ErrorCode(Send(clear, true)), "NOT_FOUND");
    JsonValue wrongExtension = create;
    wrongExtension.Set("path", JsonValue("Masks/dry.txt"));
    EXPECT_EQ(ErrorCode(Send(wrongExtension, true)), "BAD_ARG");
}

/// @brief editor.transaction は Operator 由来の command を 1 つの Undo 単位へ束ねる。
TEST_F(AnimationOperatorBusTest, TransactionGroupsOperatorCommandsIntoOneUndoStep)
{
    JsonValue addParameter = Payload("animation.addParameter");
    addParameter.Set("name", JsonValue("speed"));
    JsonValue addLayer = Payload("animation.addLayer");
    addLayer.Set("name", JsonValue("Upper"));
    JsonValue addState = Payload("animation.addState");
    addState.Set("name", JsonValue("Idle"));

    JsonValue commands = JsonValue::MakeArray();
    commands.Push(addParameter);
    commands.Push(addLayer);
    commands.Push(addState);
    JsonValue transaction = JsonValue::MakeObject();
    transaction.Set("t", JsonValue("editor.transaction"));
    transaction.Set("label", JsonValue("Group"));
    transaction.Set("cmds", std::move(commands));

    ASSERT_TRUE(IsOk(Send(transaction)));
    EXPECT_EQ(m_animator->parameters.size(), 1u);
    EXPECT_EQ(m_animator->layers.size(), 1u);
    EXPECT_EQ(m_animator->states.size(), 1u);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_TRUE(m_animator->parameters.empty());
    EXPECT_TRUE(m_animator->layers.empty());
    EXPECT_TRUE(m_animator->states.empty());
}

/// @brief 失敗の符号は従来のバスの応答と同じ。失敗は履歴を残さない。
TEST_F(AnimationOperatorBusTest, FailuresKeepTheWireErrorCodes)
{
    AddIdleAndRun();
    JsonValue addTransition = Payload("animation.addTransition");
    addTransition.Set("from", JsonValue("Idle"));
    addTransition.Set("to", JsonValue("Run"));
    SendOk(addTransition);
    const size_t historyBefore = m_undo.GetHistorySize();

    JsonValue unknownNode = Payload("animation.addState");
    unknownNode.Set("id", JsonValue("00000000-0000-4000-8000-000000000000"));
    unknownNode.Set("name", JsonValue("X"));
    EXPECT_EQ(ErrorCode(Send(unknownNode)), "NODE_NOT_FOUND");

    auto& plain = m_scene->CreateGameObject("Plain");
    JsonValue noAnimator = Payload("animation.addState", &plain);
    noAnimator.Set("name", JsonValue("X"));
    EXPECT_EQ(ErrorCode(Send(noAnimator)), "NOT_PRESENT");

    JsonValue unknownLayer = Payload("animation.addState");
    unknownLayer.Set("layer", JsonValue("Nope"));
    unknownLayer.Set("name", JsonValue("X"));
    EXPECT_EQ(ErrorCode(Send(unknownLayer)), "LAYER_NOT_FOUND");

    JsonValue unnamed = Payload("animation.addState");
    EXPECT_EQ(ErrorCode(Send(unnamed)), "BAD_ARG");

    JsonValue duplicateState = Payload("animation.addState");
    duplicateState.Set("name", JsonValue("Idle"));
    EXPECT_EQ(ErrorCode(Send(duplicateState)), "DUPLICATE_STATE");

    JsonValue badMode = Payload("animation.addState");
    badMode.Set("name", JsonValue("X"));
    badMode.Set("mode", JsonValue("bogus"));
    EXPECT_EQ(ErrorCode(Send(badMode)), "BAD_ARG");

    JsonValue missingState = Payload("animation.removeState");
    missingState.Set("state", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(missingState)), "STATE_NOT_FOUND");

    JsonValue badType = Payload("animation.addParameter");
    badType.Set("name", JsonValue("p"));
    badType.Set("type", JsonValue("double"));
    EXPECT_EQ(ErrorCode(Send(badType)), "BAD_ARG");

    JsonValue badValue = Payload("animation.addParameter");
    badValue.Set("name", JsonValue("p"));
    badValue.Set("value", JsonValue(true));
    EXPECT_EQ(ErrorCode(Send(badValue)), "BAD_ARG");

    JsonValue missingParameter = Payload("animation.removeParameter");
    missingParameter.Set("name", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(missingParameter)), "PARAM_NOT_FOUND");

    JsonValue clipMotion = Payload("animation.addMotion");
    clipMotion.Set("state", JsonValue("Idle"));
    EXPECT_EQ(ErrorCode(Send(clipMotion)), "NOT_BLEND_TREE");

    JsonValue duplicateTransition = Payload("animation.addTransition");
    duplicateTransition.Set("from", JsonValue("Idle"));
    duplicateTransition.Set("to", JsonValue("Run"));
    EXPECT_EQ(ErrorCode(Send(duplicateTransition)), "DUPLICATE_TRANSITION");

    JsonValue unknownFrom = Payload("animation.addTransition");
    unknownFrom.Set("from", JsonValue("Nope"));
    unknownFrom.Set("to", JsonValue("Run"));
    EXPECT_EQ(ErrorCode(Send(unknownFrom)), "STATE_NOT_FOUND");

    JsonValue outOfRange = Payload("animation.removeTransition");
    outOfRange.Set("from", JsonValue("Idle"));
    outOfRange.Set("transitionIndex", JsonValue(5));
    EXPECT_EQ(ErrorCode(Send(outOfRange)), "TRANSITION_NOT_FOUND");

    JsonValue badAction = Payload("animation.setCondition");
    badAction.Set("from", JsonValue("Idle"));
    badAction.Set("transitionIndex", JsonValue(0));
    badAction.Set("action", JsonValue("bogus"));
    EXPECT_EQ(ErrorCode(Send(badAction)), "BAD_ARG");

    JsonValue unknownSlotLayer = Payload("animation.playSlot");
    unknownSlotLayer.Set("layer", JsonValue("Nope"));
    unknownSlotLayer.Set("clipName", JsonValue("Wave"));
    EXPECT_EQ(ErrorCode(Send(unknownSlotLayer)), "LAYER_NOT_FOUND");

    JsonValue unnamedLayer = Payload("animation.addLayer");
    EXPECT_EQ(ErrorCode(Send(unnamedLayer)), "BAD_ARG");

    EXPECT_EQ(m_undo.GetHistorySize(), historyBefore);

    Context().activeScene = nullptr;
    EXPECT_EQ(ErrorCode(Send(Payload("animation.addLayer"))), "NO_SCENE");
    Context().activeScene = m_scene;
}

/// @brief バスは対象の省略を許さない (Operator の「省略すると選択中」を暗黙に使わない)。
TEST_F(AnimationOperatorBusTest, BusRequiresAnExplicitTarget)
{
    Context().selectedEntities = { m_character->GetID() };

    JsonValue addState = JsonValue::MakeObject();
    addState.Set("t", JsonValue("animation.addState"));
    addState.Set("name", JsonValue("Idle"));
    EXPECT_EQ(ErrorCode(Send(addState)), "NODE_NOT_FOUND");
    EXPECT_TRUE(m_animator->states.empty());
}

/// @brief 型の合わないキーは従来どおり無視される (BAD_ARG にならず、指定なし扱い)。
TEST_F(AnimationOperatorBusTest, KeysOfTheWrongTypeAreIgnored)
{
    JsonValue addState = Payload("animation.addState");
    addState.Set("name", JsonValue("Idle"));
    addState.Set("speed", JsonValue("fast"));
    addState.Set("loop", JsonValue(3));
    ASSERT_TRUE(IsOk(Send(addState)));
    ASSERT_EQ(m_animator->states.size(), 1u);
    EXPECT_FLOAT_EQ(m_animator->states[0].speed, scene::AnimationState{}.speed);
    EXPECT_EQ(m_animator->states[0].loop, scene::AnimationState{}.loop);
}

/// @brief ステートマシンの編集 (遷移・条件・改名・削除) が従来どおり参照を追従する。
TEST_F(AnimationOperatorBusTest, StateMachineEditsKeepReferencesConsistent)
{
    AddIdleAndRun();
    JsonValue addParameter = Payload("animation.addParameter");
    addParameter.Set("name", JsonValue("speed"));
    SendOk(addParameter);

    JsonValue addTransition = Payload("animation.addTransition");
    addTransition.Set("from", JsonValue("Idle"));
    addTransition.Set("to", JsonValue("Run"));
    SendOk(addTransition);
    ASSERT_EQ(m_animator->states[0].transitions.size(), 1u);

    JsonValue addCondition = Payload("animation.setCondition");
    addCondition.Set("from", JsonValue("Idle"));
    addCondition.Set("transitionIndex", JsonValue(0));
    addCondition.Set("action", JsonValue("add"));
    addCondition.Set("parameter", JsonValue("speed"));
    addCondition.Set("op", JsonValue("greater"));
    addCondition.Set("threshold", JsonValue(0.5));
    SendOk(addCondition);
    ASSERT_EQ(m_animator->states[0].transitions[0].conditions.size(), 1u);
    EXPECT_FLOAT_EQ(m_animator->states[0].transitions[0].conditions[0].threshold, 0.5f);

    JsonValue rename = Payload("animation.setState");
    rename.Set("state", JsonValue("Run"));
    rename.Set("name", JsonValue("Sprint"));
    SendOk(rename);
    EXPECT_EQ(m_animator->states[1].name, "Sprint");
    EXPECT_EQ(m_animator->states[0].transitions[0].toStateName, "Sprint");

    JsonValue removeState = Payload("animation.removeState");
    removeState.Set("state", JsonValue("Sprint"));
    SendOk(removeState);
    EXPECT_EQ(m_animator->states.size(), 1u);
    EXPECT_TRUE(m_animator->states[0].transitions.empty());

    // 既定ステートを消すと、残りが無ければ既定ステート名は空になる。
    JsonValue removeIdle = Payload("animation.removeState");
    removeIdle.Set("state", JsonValue("Idle"));
    SendOk(removeIdle);
    EXPECT_TRUE(m_animator->states.empty());
    EXPECT_TRUE(m_animator->defaultStateName.empty());

    // 編集は 1 件ずつ Undo で戻せる。
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(m_animator->states.size(), 1u);
}

/// @brief レイヤーと Slot の編集。weight は 0 〜 1 に収まり、改名・削除ができる。
TEST_F(AnimationOperatorBusTest, LayerAndSlotEditsFollowTheLayerList)
{
    JsonValue addLayer = Payload("animation.addLayer");
    addLayer.Set("name", JsonValue("Upper"));
    addLayer.Set("weight", JsonValue(2.0));
    addLayer.Set("mode", JsonValue("additive"));
    SendOk(addLayer);
    ASSERT_EQ(m_animator->layers.size(), 1u);
    EXPECT_FLOAT_EQ(m_animator->layers[0].weight, 1.0f);
    EXPECT_EQ(m_animator->layers[0].mode, scene::AnimationLayerMode::Additive);

    JsonValue duplicate = Payload("animation.addLayer");
    duplicate.Set("name", JsonValue("Upper"));
    EXPECT_EQ(ErrorCode(Send(duplicate)), "DUPLICATE_LAYER");

    JsonValue setLayer = Payload("animation.setLayer");
    setLayer.Set("layer", JsonValue("Upper"));
    setLayer.Set("name", JsonValue("Torso"));
    setLayer.Set("weight", JsonValue(0.25));
    SendOk(setLayer);
    EXPECT_EQ(m_animator->layers[0].name, "Torso");
    EXPECT_FLOAT_EQ(m_animator->layers[0].weight, 0.25f);

    JsonValue playSlot = Payload("animation.playSlot");
    playSlot.Set("layer", JsonValue("Torso"));
    EXPECT_EQ(ErrorCode(Send(playSlot)), "BAD_ARG");

    JsonValue removeLayer = Payload("animation.removeLayer");
    removeLayer.Set("layer", JsonValue("Torso"));
    SendOk(removeLayer);
    EXPECT_TRUE(m_animator->layers.empty());
}

/// @brief animation.control と animation.setParameter は Undo に載らず、応答の形が従来と同じ。
TEST_F(AnimationOperatorBusTest, DirectCommandsReturnTheWireShapeWithoutHistory)
{
    JsonValue addParameter = Payload("animation.addParameter");
    addParameter.Set("name", JsonValue("speed"));
    SendOk(addParameter);
    JsonValue addTrigger = Payload("animation.addParameter");
    addTrigger.Set("name", JsonValue("jump"));
    addTrigger.Set("type", JsonValue("trigger"));
    SendOk(addTrigger);
    const size_t historyBefore = m_undo.GetHistorySize();

    JsonValue setParameter = Payload("animation.setParameter");
    setParameter.Set("name", JsonValue("speed"));
    setParameter.Set("value", JsonValue(3.0));
    const JsonValue setResult = ResultOf(Send(setParameter));
    ASSERT_NE(setResult.Find("value"), nullptr);
    EXPECT_EQ(setResult.Find("name")->AsString(), "speed");
    EXPECT_EQ(setResult.Find("type")->AsString(), "float");
    EXPECT_EQ(setResult.Find("id")->AsString(), m_character->instanceId);
    EXPECT_DOUBLE_EQ(setResult.Find("value")->AsNumber(), 3.0);
    EXPECT_FLOAT_EQ(m_animator->parameters[0].floatValue, 3.0f);

    // trigger は value 省略で発火する。数値パラメーターの value 省略は BAD_ARG。
    JsonValue fire = Payload("animation.setParameter");
    fire.Set("name", JsonValue("jump"));
    ASSERT_TRUE(IsOk(Send(fire)));
    EXPECT_TRUE(m_animator->parameters[1].boolValue);
    JsonValue missingValue = Payload("animation.setParameter");
    missingValue.Set("name", JsonValue("speed"));
    EXPECT_EQ(ErrorCode(Send(missingValue)), "BAD_ARG");
    JsonValue unknown = Payload("animation.setParameter");
    unknown.Set("name", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(unknown)), "PARAM_NOT_FOUND");

    JsonValue play = Payload("animation.control");
    play.Set("action", JsonValue("play"));
    const JsonValue playResult = ResultOf(Send(play));
    ASSERT_NE(playResult.Find("playing"), nullptr);
    EXPECT_TRUE(playResult.Find("playing")->AsBool());
    EXPECT_NE(playResult.Find("clips"), nullptr);
    EXPECT_TRUE(m_animator->playing);

    JsonValue badAction = Payload("animation.control");
    badAction.Set("action", JsonValue("rewind"));
    EXPECT_EQ(ErrorCode(Send(badAction)), "BAD_ARG");
    JsonValue seekWithoutTarget = Payload("animation.control");
    seekWithoutTarget.Set("action", JsonValue("seek"));
    EXPECT_EQ(ErrorCode(Send(seekWithoutTarget)), "BAD_ARG");
    JsonValue unknownState = Payload("animation.control");
    unknownState.Set("action", JsonValue("play"));
    unknownState.Set("state", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(unknownState)), "STATE_NOT_FOUND");

    JsonValue seek = Payload("animation.control");
    seek.Set("action", JsonValue("seek"));
    seek.Set("time", JsonValue(1.25));
    ASSERT_TRUE(IsOk(Send(seek)));
    EXPECT_FLOAT_EQ(m_animator->stateTime, 1.25f);

    EXPECT_EQ(m_undo.GetHistorySize(), historyBefore);
}

/// @brief Avatar Mask の作成・編集はファイルへ直接書き、応答は従来の形。dryRun はファイルを作らない。
TEST_F(AnimationOperatorBusTest, AvatarMaskWriteCreatesAndEditsTheAsset)
{
    testkit::TempDir project{"avatar-mask"};
    ASSERT_TRUE(project.IsValid());
    Context().projectRoot = util::FileSystem::PathToUtf8(project.Path());
    const std::filesystem::path file = project.Path() / "Masks" / "upper.mask";

    auto maskPayload = [](const std::string& path, const std::string& action) {
        JsonValue payload = JsonValue::MakeObject();
        payload.Set("t", JsonValue("avatarMask.write"));
        payload.Set("path", JsonValue(path));
        payload.Set("action", JsonValue(action));
        return payload;
    };

    ASSERT_TRUE(IsOk(Send(maskPayload("Masks/upper.mask", "create"), true)));
    EXPECT_FALSE(std::filesystem::exists(file));

    JsonValue create = maskPayload("Masks/upper.mask", "create");
    create.Set("name", JsonValue("Upper"));
    create.Set("defaultInclude", JsonValue(false));
    const JsonValue created = ResultOf(Send(create));
    ASSERT_NE(created.Find("path"), nullptr);
    EXPECT_EQ(created.Find("path")->AsString(), "Masks/upper.mask");
    EXPECT_EQ(created.Find("name")->AsString(), "Upper");
    EXPECT_TRUE(std::filesystem::exists(file));

    EXPECT_EQ(ErrorCode(Send(create)), "ALREADY_EXISTS");

    JsonValue setBone = maskPayload("Masks/upper.mask", "setBone");
    setBone.Set("bone", JsonValue("Spine"));
    setBone.Set("weight", JsonValue(2.0));
    const JsonValue edited = ResultOf(Send(setBone));
    ASSERT_NE(edited.Find("entries"), nullptr);
    ASSERT_EQ(edited.Find("entries")->AsArray().size(), 1u);
    EXPECT_DOUBLE_EQ(edited.Find("entries")->AsArray()[0].Find("weight")->AsNumber(), 1.0);

    JsonValue removeMissing = maskPayload("Masks/upper.mask", "removeBone");
    removeMissing.Set("bone", JsonValue("Nope"));
    EXPECT_EQ(ErrorCode(Send(removeMissing)), "BONE_NOT_FOUND");
    EXPECT_EQ(ErrorCode(Send(maskPayload("Masks/other.mask", "clear"))), "NOT_FOUND");
    EXPECT_EQ(ErrorCode(Send(maskPayload("Masks/upper.txt", "clear"))), "BAD_ARG");
    EXPECT_EQ(ErrorCode(Send(maskPayload("Masks/upper.mask", "bogus"))), "BAD_ARG");
    EXPECT_EQ(ErrorCode(Send(maskPayload("Masks/upper.mask", "setDefaultInclude"))), "BAD_ARG");

    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

} // namespace fbzz::tests
