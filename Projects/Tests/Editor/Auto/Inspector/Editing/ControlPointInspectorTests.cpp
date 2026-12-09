/// @file    ControlPointInspectorTests.cpp
/// @brief   Control-point inspector content, connection status, and headless ImGui frame safety.
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Tools/TargetPointReferenceEditing.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Physics/ClothComponent.hpp>
#include <Engine/Scene/Components/Physics/ConstraintComponents.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXBeamComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXLineComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdint>
#include <string>

namespace fbzz::tests {
namespace {

class ControlPointInspectorTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        // 表示文言は英語の原文で照合する。既定の表示言語は日本語なので、このテストの間だけ英語にする。
        m_previousLanguage = editor::loc::GetLanguage();
        editor::loc::SetLanguage(editor::loc::Language::English);
        (void)AttachScene();
        Context().operators = &m_registry;
        Context().undoStack = &m_undo;
        editor::RegisterControlPointOperators(m_registry);
        editor::RegisterClothOperators(m_registry);
        editor::RegisterTargetPointReferenceOperators(m_registry);
        editor::RegisterTargetPointMoveOperator(m_registry);

        m_previousContext = ImGui::GetCurrentContext();
        m_imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(m_imgui);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1800.0f, 8000.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigInputTrickleEventQueue = false;
        unsigned char* pixels = nullptr;
        int width = 0;
        int height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }

    void TearDown() override
    {
        m_play.Cancel();
        editor::loc::SetLanguage(m_previousLanguage);
        Context().playMode = nullptr;
        Context().operators = nullptr;
        Context().undoStack = nullptr;
        Context().controlPointOwnerGuid.clear();
        m_undo.Clear();
        ImGui::DestroyContext(m_imgui);
        ImGui::SetCurrentContext(m_previousContext);
        EditorFixture::TearDown();
    }

    std::string Draw(scene::GameObject& object, const char* activateScope = nullptr,
        const char* activateLabel = nullptr, bool* handled = nullptr)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.0f, 0.0f});
        ImGui::SetNextWindowSize({1800.0f, 8000.0f});
        ImGui::Begin("Control-point inspector test",
            nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        if (activateScope && activateLabel) {
            ImGui::PushID(activateScope);
            const ImGuiID id = ImGui::GetID(activateLabel);
            ImGui::PopID();
            m_imgui->NavActivateId = id;
            m_imgui->NavActivateDownId = id;
            m_imgui->NavActivatePressedId = id;
            m_imgui->NavActivateFlags = ImGuiActivateFlags_None;
        }
        ImGui::LogToBuffer();
        const bool didHandle = editor::DrawControlPointInspector(Context(), object);
        const std::string text = m_imgui->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::End();
        ImGui::EndFrame();
        if (handled) {
            *handled = didHandle;
        }
        EXPECT_FALSE(m_imgui->WithinFrameScope);
        EXPECT_EQ(m_imgui->CurrentWindowStack.Size, 0);
        return text;
    }

    scene::GameObject& MakeMarker(const char* name, const math::Vector3& position)
    {
        auto& marker = AttachedScene()->CreateGameObject(name);
        marker.transform.position = position;
        marker.AddComponent<scene::TargetPointComponent>();
        return marker;
    }

    void AddWaterBinding(scene::WaterComponent& water, scene::GameObject& marker,
        std::uint32_t id, float width = 2.0f, float depth = 3.0f)
    {
        scene::WaterControlPointBinding binding;
        binding.id = id;
        binding.target.id = marker.GetID();
        binding.target.guid = marker.instanceId;
        binding.target.sceneGeneration = AttachedScene()->GetRenderSceneGeneration();
        binding.width = width;
        binding.depth = depth;
        water.pointBindings.push_back(binding);
    }

    static void ExpectContains(const std::string& text, const char* fragment)
    {
        EXPECT_NE(text.find(fragment), std::string::npos) << text;
    }

    editor::OperatorRegistry m_registry;
    editor::UndoStack m_undo;
    editor::PlayModeController m_play;
    ImGuiContext* m_previousContext = nullptr;
    editor::loc::Language m_previousLanguage = editor::loc::Language::Japanese; ///< SetUp 前の表示言語。TearDown で戻す。
    ImGuiContext* m_imgui = nullptr;
};

/// @brief Ordinary game object does not show an empty point panel.
TEST_F(ControlPointInspectorTest, OrdinaryGameObjectDoesNotShowAnEmptyPointPanel)
{
    auto& object = AttachedScene()->CreateGameObject("Ordinary");
    bool handled = true;
    const std::string text = Draw(object, nullptr, nullptr, &handled);

    EXPECT_FALSE(handled);
    EXPECT_EQ(text.find("Control Points"), std::string::npos) << text;
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief Water rectangle explains spline workflow and only point objects can enter point edit.
TEST_F(ControlPointInspectorTest, WaterRectangleExplainsSplineWorkflowAndOnlyPointObjectsCanEnterPointEdit)
{
    auto& owner = AttachedScene()->CreateGameObject("Water Owner");
    auto& water = owner.AddComponent<scene::WaterComponent>();
    water.surfaceShape = scene::WaterSurfaceShape::RECTANGLE;
    const std::size_t originalObjectCount = AttachedScene()->GameObjectCount();
    bool handled = false;
    const std::string rectangleText = Draw(owner, nullptr, nullptr, &handled);
    EXPECT_FALSE(handled);
    ExpectContains(rectangleText, "The shape of a Rectangle water surface");
    ExpectContains(rectangleText, "Spline Lake or Spline River");
    EXPECT_EQ(rectangleText.find("Edit Points"), std::string::npos) << rectangleText;

    water.surfaceShape = scene::WaterSurfaceShape::SPLINE_RIVER;
    water.splinePoints = {
        {1, {-2.0f, 0.0f, 0.0f}, 2.0f, 3.0f, 0.0f},
        {2, {2.0f, 0.0f, 0.0f}, 2.0f, 3.0f, 0.0f},
    };
    scene::FlushWorldTransforms(*AttachedScene());
    const std::string inlineText = Draw(owner, "water", "Edit Points", &handled);
    EXPECT_FALSE(handled);
    ExpectContains(inlineText, "Numeric point");
    EXPECT_TRUE(Context().controlPointOwnerGuid.empty());

    auto& first = MakeMarker("River Point A", {-2.0f, 0.0f, 0.0f});
    auto& second = MakeMarker("River Point B", {2.0f, 0.0f, 0.0f});
    water.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    AddWaterBinding(water, first, 1);
    AddWaterBinding(water, second, 2);
    scene::FlushWorldTransforms(*AttachedScene());
    const auto beforeBindings = water.pointBindings;
    const std::size_t beforeHistory = m_undo.GetHistorySize();
    const std::string objectText = Draw(owner, "water", "Edit Points", &handled);
    EXPECT_TRUE(handled);
    ExpectContains(objectText, "TargetPoint");
    EXPECT_EQ(Context().controlPointOwnerGuid, owner.instanceId);
    EXPECT_EQ(AttachedScene()->GameObjectCount(), originalObjectCount + 2);
    EXPECT_EQ(water.pointBindings, beforeBindings);
    EXPECT_EQ(m_undo.GetHistorySize(), beforeHistory);
}

/// @brief Target point shows and confirms its connected consumer.
TEST_F(ControlPointInspectorTest, TargetPointShowsAndConfirmsItsConnectedConsumer)
{
    auto& marker = MakeMarker("Camera Target", {1.0f, 2.0f, 3.0f});
    auto& camera = AttachedScene()->CreateGameObject("Camera Rig");
    auto& follow = camera.AddComponent<scene::CameraFollowComponent>();
    follow.target = scene::EntityRef{marker.GetID(), marker.instanceId,
        AttachedScene()->GetRenderSceneGeneration()};

    const auto originalObjectCount = AttachedScene()->GameObjectCount();
    bool handled = false;
    const std::string before = Draw(marker, nullptr, nullptr, &handled);
    EXPECT_FALSE(handled);
    ExpectContains(before, "Check Connections");
    ExpectContains(before, "references it");

    const std::size_t history = m_undo.GetHistorySize();
    const std::string clicked = Draw(marker, "MarkerConnections", "Check Connections", &handled);
    EXPECT_TRUE(handled);
    const std::string confirmed = Draw(marker, nullptr, nullptr, &handled);
    ExpectContains(confirmed, "Objects referencing this point");
    ExpectContains(confirmed, "Camera Rig");
    EXPECT_EQ(AttachedScene()->GameObjectCount(), originalObjectCount);
    EXPECT_EQ(m_undo.GetHistorySize(), history);
    ExpectContains(clicked, "Check Connections");
}

/// @brief Cloth shows the fixed target creation and connection path.
TEST_F(ControlPointInspectorTest, ClothShowsTheFixedTargetCreationAndConnectionPath)
{
    auto& owner = AttachedScene()->CreateGameObject("Cloth Owner");
    auto& cloth = owner.AddComponent<scene::ClothComponent>();
    cloth.segments = 2;
    bool handled = false;
    const std::string before = Draw(owner, nullptr, nullptr, &handled);

    EXPECT_FALSE(handled);
    ExpectContains(before, "Cloth Pin Targets");
    ExpectContains(before, "Cloth Motion");
    // 左の列は幅に合わせてラベルを省略表示 ("...") するので、先頭部分で照合する。
    ExpectContains(before, "Bend Compli");
    ExpectContains(before, "Apply Motion");
    ExpectContains(before, "Edit Pins On Screen");
    ExpectContains(before, "Create TargetPoint and Pin");
    ExpectContains(before, "An existing TargetPoint, Bone or ordinary GameObject");
    ExpectContains(before, "physics particle of the cloth needs to be a child object");
    EXPECT_TRUE(cloth.attachments.empty());
    EXPECT_EQ(AttachedScene()->GameObjectCount(), 1u);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    const std::string clicked = Draw(owner, "cloth", "Create TargetPoint and Pin", &handled);
    ASSERT_TRUE(handled) << clicked;
    ASSERT_EQ(owner.GetChildCount(), 1);
    ASSERT_EQ(AttachedScene()->GameObjectCount(), 2u);
    ASSERT_EQ(m_undo.GetHistorySize(), 1u);
    ASSERT_EQ(m_undo.GetCursor(), 1u);

    auto* marker = owner.GetChild(0);
    ASSERT_NE(marker, nullptr);
    EXPECT_NE(marker->GetComponent<scene::TargetPointComponent>(), nullptr);
    auto* boundCloth = owner.GetComponent<scene::ClothComponent>();
    ASSERT_NE(boundCloth, nullptr);
    ASSERT_EQ(boundCloth->attachments.size(), 1u);
    EXPECT_EQ(boundCloth->attachments.front().particle, 0);
    EXPECT_EQ(boundCloth->attachments.front().targetReference.guid, marker->instanceId);
    EXPECT_NE(boundCloth->attachments.front().topologySignature, 0u);

    ASSERT_TRUE(m_undo.Undo()) << m_undo.LastDiagnostic();
    EXPECT_TRUE(owner.GetComponent<scene::ClothComponent>()->attachments.empty());
    EXPECT_EQ(owner.GetChildCount(), 0);
    EXPECT_EQ(AttachedScene()->GameObjectCount(), 1u);
    EXPECT_EQ(m_undo.GetCursor(), 0u);
}

/// @brief Cloth motion draft applies once and undo resynchronizes the panel.
TEST_F(ControlPointInspectorTest, ClothMotionDraftAppliesOnceAndUndoResynchronizesThePanel)
{
    auto& owner = AttachedScene()->CreateGameObject("Adjustable Cloth");
    auto& cloth = owner.AddComponent<scene::ClothComponent>();
    cloth.settings.bendCompliance = 0.02f;
    cloth.settings.damping = 7.0f;
    cloth.settings.windVelocity = {0.0f, 0.0f, 5.0f};
    bool handled = false;
    Draw(owner);
    Draw(owner, "clothMotion", "Reset Draft to Defaults", &handled);
    EXPECT_FALSE(handled);
    EXPECT_FLOAT_EQ(cloth.settings.bendCompliance, 0.02f);
    EXPECT_FLOAT_EQ(cloth.settings.damping, 7.0f);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
    Draw(owner, "clothMotion", "Apply Motion", &handled);
    EXPECT_TRUE(handled);
    EXPECT_FLOAT_EQ(cloth.settings.bendCompliance, physics::ClothSettings{}.bendCompliance);
    EXPECT_FLOAT_EQ(cloth.settings.damping, physics::ClothSettings{}.damping);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);
    ASSERT_TRUE(m_undo.Undo()) << m_undo.LastDiagnostic();
    Draw(owner, "clothMotion", "Apply Motion", &handled);
    EXPECT_FALSE(handled);
    EXPECT_FLOAT_EQ(cloth.settings.bendCompliance, 0.02f);
    EXPECT_FLOAT_EQ(cloth.settings.damping, 7.0f);
    EXPECT_EQ(m_undo.GetCursor(), 0u);
}

/// @brief Reference and additional consumers render their authoring sections.
TEST_F(ControlPointInspectorTest, ReferenceAndAdditionalConsumersRenderTheirAuthoringSections)
{
    auto& owner = AttachedScene()->CreateGameObject("Consumers");
    owner.AddComponent<scene::CameraFollowComponent>();
    owner.AddComponent<scene::TransformConstraintComponent>();
    owner.AddComponent<scene::VFXBeamComponent>();
    owner.AddComponent<scene::VFXLineComponent>();
    owner.AddComponent<scene::NavMeshAgentComponent>();
    owner.AddComponent<scene::IKSolverComponent>().chains.push_back(scene::IKChain{});
    owner.AddComponent<scene::MotionWarpComponent>();
    owner.AddComponent<scene::LODGroupComponent>();
    owner.AddComponent<scene::NavMeshPatrolComponent>();
    owner.AddComponent<scene::LineRendererComponent>();
    owner.AddComponent<scene::NavMeshOffMeshLinkComponent>();
    bool handled = false;
    const std::string text = Draw(owner, nullptr, nullptr, &handled);

    EXPECT_FALSE(handled);
    for (const char* section : {
        "Camera Follow Target", "Transform Constraint Target", "Beam Start", "Beam End", "VFX Start", "VFX End",
        "Chase Target", "IK Target", "IK Pole", "MotionWarp Target", "LOD Distance Center",
        "Line Renderer", "NavMesh Patrol Route", "NavMesh Off-Mesh Link"}) ExpectContains(text, section);

    auto& anchorOwner = AttachedScene()->CreateGameObject("Anchors");
    anchorOwner.AddComponent<scene::LightComponent>();
    anchorOwner.AddComponent<scene::FlowField>();
    const std::string anchorText = Draw(anchorOwner, nullptr, nullptr, &handled);
    EXPECT_FALSE(handled);
    ExpectContains(anchorText, "Light Placement Reference");
    ExpectContains(anchorText, "FlowField Placement Reference");
    ExpectContains(anchorText, "Target of a TransformConstraint");
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief Play disables point editing and leaves the ImGui frame balanced.
TEST_F(ControlPointInspectorTest, PlayDisablesPointEditingAndLeavesTheImGuiFrameBalanced)
{
    auto& owner = AttachedScene()->CreateGameObject("Live Water");
    auto& water = owner.AddComponent<scene::WaterComponent>();
    water.surfaceShape = scene::WaterSurfaceShape::SPLINE_RIVER;
    water.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    auto& first = MakeMarker("Point A", {-2.0f, 0.0f, 0.0f});
    auto& second = MakeMarker("Point B", {2.0f, 0.0f, 0.0f});
    AddWaterBinding(water, first, 1);
    AddWaterBinding(water, second, 2);
    scene::FlushWorldTransforms(*AttachedScene());
    const auto beforeBindings = water.pointBindings;
    const auto beforeObjects = AttachedScene()->GameObjectCount();

    m_play.Play(*AttachedScene());
    ASSERT_TRUE(m_play.IsPlaying()) << m_play.Diagnostic();
    Context().playMode = &m_play;
    bool handled = true;
    const std::string text = Draw(owner, "water", "Edit Points", &handled);

    EXPECT_FALSE(handled);
    ExpectContains(text, "Play");
    EXPECT_TRUE(Context().controlPointOwnerGuid.empty());
    EXPECT_EQ(AttachedScene()->GameObjectCount(), beforeObjects);
    EXPECT_EQ(water.pointBindings, beforeBindings);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
    EXPECT_FALSE(m_imgui->WithinFrameScope);
    EXPECT_EQ(m_imgui->CurrentWindowStack.Size, 0);
}

} /// @note namespace
} /// @note namespace fbzz::tests
