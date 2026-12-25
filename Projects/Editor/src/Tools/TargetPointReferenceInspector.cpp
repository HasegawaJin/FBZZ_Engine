/// @file    TargetPointReferenceInspector.cpp
/// @brief   共通配置点の接続・明示解除・選択と作成を登録済みOpから表示する。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Tools/TargetPointReferenceEditing.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Physics/ConstraintComponents.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXBeamComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXLineComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <imgui.h>
#include <cstdint>
#include <string>

namespace fbzz::editor {
namespace {

struct IdScope {
    explicit IdScope(const char* id) { ImGui::PushID(id); }
    explicit IdScope(int id) { ImGui::PushID(id); }
    ~IdScope() { ImGui::PopID(); }
};

struct InspectorState {
    uint64_t generation = 0; ///< 表示中のシーン世代。
    std::string owner, message; ///< 対象の所有者の GUID と結果のメッセージ。
    int anchorMode = 0; ///< 「適用する方式」Combo の選択添字。0 = Position、1 = LookAt、2 = Parent (TransformConstraintMode に対応)。
    bool anchorModeInitialized = false; ///< アンカーの編集方式を初期化済みか。
};

OpArgs Args(const scene::GameObject& owner, const char* kind, const char* role = "target", int chainIndex = 0)
{
    OpArgs args;
    args.Set("node", owner.instanceId);
    args.Set("kind", std::string(kind));
    args.Set("role", std::string(role));
    args.Set("chainIndex", chainIndex);
    return args;
}

std::string Guid(scene::Scene& scene, const scene::EntityRef& reference)
{
    if (!reference.guid.empty()) {
        return reference.guid;
    }
    const auto* object = scene.GetGameObject(reference.id);
    return object ? object->instanceId : std::string{};
}

bool Invoke(EditorContext& ctx, InspectorState& state, const char* id, const OpArgs& args)
{
    const auto result = InvokeOperator(ctx, id, args);
    state.message = result.ok ? std::string{} : OperatorFailureReason(result);
    return true;
}

bool Button(EditorContext& ctx, InspectorState& state, const char* label, const char* id, const OpArgs& args)
{
    ImGui::BeginDisabled(!CanInvokeOperator(ctx, id, args));
    const bool pressed = ImGui::SmallButton(label);
    ImGui::EndDisabled();
    return pressed && Invoke(ctx, state, id, args);
}

int AnchorModeIndex(scene::TransformConstraintMode mode)
{
    if (mode == scene::TransformConstraintMode::LookAt) {
        return 1;
    }
    if (mode == scene::TransformConstraintMode::Parent) {
        return 2;
    }
    return 0;
}

const char* AnchorModeName(scene::TransformConstraintMode mode)
{
    if (mode == scene::TransformConstraintMode::LookAt) {
        return "LookAt";
    }
    if (mode == scene::TransformConstraintMode::Parent) {
        return "Parent";
    }
    if (mode == scene::TransformConstraintMode::Position) {
        return "Position";
    }
    return LOCT("Unsupported constraint mode");
}

bool DrawSlot(EditorContext& ctx, InspectorState& state, const char* label, const OpArgs& ownerArgs,
    const std::string& guid, const char* guidance, const char* unboundGuidance,
    bool markerOnly = false)
{
    IdScope id(label);
    auto* target = guid.empty() ? nullptr : ctx.activeScene->FindByGuid(guid);
    const char* current = target ? target->name.c_str() : guid.empty() ? LOCT("Not connected") : LOCT("Reference not found");
    if (guid.empty()) {
        ImGui::TextDisabled(LOCT("Status: not connected"));
        widgets::TextWrapped("%s", unboundGuidance);
    } else if (!target) {
        widgets::TextWrapped(LOCT("Status: reference not found. The saved GUID is kept: %s"), guid.c_str());
        widgets::TextWrapped(LOCT("Select the reference again from the same Scene, or clear the reference if it is not needed."));
    } else if (markerOnly && !target->GetComponent<scene::TargetPointComponent>()) {
        widgets::TextWrapped(LOCT("Status: %s is not a TargetPoint. This use is for TargetPoint only."), target->name.c_str());
    } else {
        widgets::TextWrapped(LOCT("Status: connected - %s"), target->name.c_str());
    }
    widgets::TextWrapped("%s", guidance);
    ImGui::BeginDisabled(!IsControlPointAuthoringAllowed(ctx));
    bool handled = false;
    if (ImGui::BeginCombo(LOC(label), current)) {
        for (auto& point : ctx.activeScene->GameObjects()) {
            if (point.IsRuntimeGenerated() || (markerOnly && !point.GetComponent<scene::TargetPointComponent>())) {
                continue;
            }
            IdScope pointId(point.instanceId.c_str());
            if (ImGui::Selectable(point.name.c_str(), point.instanceId == guid)) {
                auto args = ownerArgs;
                args.Set("target", point.instanceId);
                handled = Invoke(ctx, state, "target_point.bind_reference", args);
                break;
            }
        }
        ImGui::EndCombo();
    }
    if (!handled && !guid.empty()) {
        auto clear = ownerArgs;
        clear.Set("target", std::string{});
        handled = Button(ctx, state, LOC("Clear Reference"), "target_point.bind_reference", clear);
        ImGui::SameLine();
        if (!handled && target) {
            handled = Button(ctx, state, LOC("Select Reference"), "target_point.select_reference", ownerArgs);
        }
        if (!target) {
            ImGui::TextDisabled("GUID: %s", guid.c_str());
        }
    }
    if (!handled) {
        handled = Button(ctx, state, LOC("Create TargetPoint and Connect"), "target_point.create_and_bind", ownerArgs);
    }
    ImGui::EndDisabled();
    return handled;
}

bool DrawAnchor(EditorContext& ctx, InspectorState& state, scene::GameObject& owner, const char* kind)
{
    IdScope id(kind);
    ImGui::SeparatorText(kind[0] == 'l' ? LOC("Light Placement Reference") : LOC("FlowField Placement Reference"));
    widgets::TextWrapped(LOCT("Placement and look-at connect to the Target of a TransformConstraint. Creating a point or selecting an existing TargetPoint also connects it to that constraint."));
    widgets::TextWrapped(LOCT("The constraint moves the owner's Transform, so place the point at an independent root or sibling position, not on the owner itself or its children."));
    auto* constraint = owner.GetComponent<scene::TransformConstraintComponent>();
    const auto targetGuid = constraint ? Guid(*ctx.activeScene, constraint->target) : std::string{};
    auto* target = targetGuid.empty() ? nullptr : ctx.activeScene->FindByGuid(targetGuid);
    if (!state.anchorModeInitialized) {
        if (constraint) {
            state.anchorMode = AnchorModeIndex(constraint->mode);
        }
        state.anchorModeInitialized = true;
    }
    if (!constraint || targetGuid.empty()) {
        widgets::NoteText(LOCT("Status: not connected - select or create a placement reference."));
    } else if (!target) {
        widgets::TextWrapped(LOCT("Status: connection target not found. The saved GUID is kept: %s"), targetGuid.c_str());
    } else {
        widgets::TextWrapped(LOCT("Status: connected - %s (%s)"), target->name.c_str(),
            target->GetComponent<scene::TargetPointComponent>() ? "TargetPoint" : LOCT("Ordinary GameObject"));
        auto selectArgs = Args(owner, "constraint");
        if (Button(ctx, state, LOC("Select Connection Target"), "target_point.select_reference", selectArgs)) {
            return true;
        }
        if (target->GetComponent<scene::TargetPointComponent>()) {
            auto applyArgs = Args(owner, kind);
            applyArgs.Set("target", target->instanceId);
            applyArgs.Set("mode", std::string(state.anchorMode == 1 ? "LookAt" : state.anchorMode == 2 ? "Parent" : "Position"));
            if (state.anchorMode != AnchorModeIndex(constraint->mode)
                && Button(ctx, state, LOC("Apply Mode to Connected Point"), "target_point.configure_anchor", applyArgs)) {
                return true;
            }
            if (state.anchorMode == AnchorModeIndex(constraint->mode)) {
                widgets::NoteText(LOCT("The selected mode is the same as the current setting."));
            }
        } else {
            widgets::TextWrapped(LOCT("Select a TargetPoint to change the mode. Existing connections to ordinary GameObjects are kept."));
        }
    }
    if (constraint) {
        ImGui::TextDisabled(LOCT("Current mode: %s"), AnchorModeName(constraint->mode));
    }
    ImGui::BeginDisabled(!IsControlPointAuthoringAllowed(ctx));
    const char* const MODES[] = {LOCT("Follow position"), LOCT("Look at target"), LOCT("Follow position and orientation")};
    property::Combo(LOC("Mode to apply"), &state.anchorMode, MODES, 3);
    widgets::TextWrapped(LOCT("Choosing a mode does not change the existing constraint. It takes effect when you press \"Apply Mode to Connected Point\" or select the connection target again."));
    OpArgs args;
    args.Set("node", owner.instanceId);
    args.Set("kind", std::string(kind));
    args.Set("mode", std::string(state.anchorMode == 1 ? "LookAt" : state.anchorMode == 2 ? "Parent" : "Position"));
    bool handled = false;
    const char* current = target ? target->name.c_str() : targetGuid.empty() ? LOCT("Select a point to connect") : LOCT("Connection target not found");
    if (property::BeginCombo(LOC("Connect to Existing TargetPoint"), current)) {
        for (auto& point : ctx.activeScene->GameObjects()) {
            if (point.IsRuntimeGenerated() || !point.GetComponent<scene::TargetPointComponent>()) {
                continue;
            }
            IdScope pointId(point.instanceId.c_str());
            if (ImGui::Selectable(point.name.c_str())) {
                args.Set("target", point.instanceId);
                handled = Invoke(ctx, state, "target_point.configure_anchor", args);
                break;
            }
        }
        ImGui::EndCombo();
    }
    if (!handled) {
        args.Set("target", std::string{});
        handled = Button(ctx, state, LOC("Create Placement Reference and Connect"), "target_point.configure_anchor", args);
    }
    ImGui::EndDisabled();
    if (handled) {
        return true;
    }
    if (!targetGuid.empty()) {
        ImGui::BeginDisabled(!IsControlPointAuthoringAllowed(ctx));
        auto clearArgs = Args(owner, "constraint");
        clearArgs.Set("target", std::string{});
        if (Button(ctx, state, LOC("Disconnect"), "target_point.bind_reference", clearArgs)) {
            handled = true;
        }
        ImGui::EndDisabled();
    }
    return handled;
}

} // namespace

bool DrawTargetPointReferenceInspector(EditorContext& ctx, scene::GameObject& object)
{
    if (!ctx.activeScene) {
        return false;
    }
    auto* follow = object.GetComponent<scene::CameraFollowComponent>();
    auto* constraint = object.GetComponent<scene::TransformConstraintComponent>();
    auto* beam = object.GetComponent<scene::VFXBeamComponent>();
    auto* line = object.GetComponent<scene::VFXLineComponent>();
    auto* agent = object.GetComponent<scene::NavMeshAgentComponent>();
    auto* solver = object.GetComponent<scene::IKSolverComponent>();
    auto* warp = object.GetComponent<scene::MotionWarpComponent>();
    auto* lod = object.GetComponent<scene::LODGroupComponent>();
    auto* light = object.GetComponent<scene::LightComponent>();
    auto* flow = object.GetComponent<scene::FlowField>();
    const bool hasConstraintSlot = constraint && !light && !flow;
    if (!follow && !hasConstraintSlot && !beam && !line && !agent && (!solver || solver->chains.empty())
        && !warp && !lod && !light && !flow) {
        return false;
    }
    static InspectorState state;
    if (state.generation != ctx.activeScene->GetRenderSceneGeneration() || state.owner != object.instanceId) {
        state = {};
        state.generation = ctx.activeScene->GetRenderSceneGeneration();
        state.owner = object.instanceId;
    }
    IdScope ownerId(object.instanceId.c_str());
    IdScope sectionId("TargetPointReferences");
    ImGui::SeparatorText(LOC("Control Point Connections and Editing"));
    widgets::TextWrapped(LOCT("Steps: create and connect a point in the field for each use, or select an existing point. Select the connection target and move the gizmo in the Viewport to edit its position."));
    if (!IsControlPointAuthoringAllowed(ctx)) {
        widgets::TextWrapped(LOCT("The Scene is in a state that cannot be edited right now, so creating, connecting and disconnecting control points and gizmo editing are disabled."));
    }
    if (!state.message.empty()) {
        widgets::TextWrapped("%s", loc::RuntimeText(state.message.c_str()));
    }
    if (follow)
        if (DrawSlot(ctx, state, "Camera Follow Target", Args(object, "camera_follow"), Guid(*ctx.activeScene, follow->target),
            LOCT("You can select an existing GameObject or a bone GameObject. This reference moves the camera, so place the follow target at the root or as a sibling instead of making it a child of this Camera."),
            LOCT("Not connected. Create one or select an existing follow target."))) {
            return true;
        }
    if (hasConstraintSlot)
        if (DrawSlot(ctx, state, "Transform Constraint Target", Args(object, "constraint"), Guid(*ctx.activeScene, constraint->target),
            LOCT("You can select an existing GameObject or a bone GameObject. When the constraint moves the owner, place the target at the root or as a sibling instead of making it a descendant of the owner."),
            LOCT("Not connected. Connecting a target makes the selected constraint drive the owner."))) {
            return true;
        }
    if (beam) {
        if (DrawSlot(ctx, state, "Beam Start", Args(object, "vfx_beam", "from"), Guid(*ctx.activeScene, beam->fromEntity),
            LOCT("A GameObject or bone GameObject can be the start. To follow a moving part, you can place it as a child of that part."),
            LOCT("Not connected. Create a start point or select an existing Object."))) {
            return true;
        }
        if (DrawSlot(ctx, state, "Beam End", Args(object, "vfx_beam", "to"), Guid(*ctx.activeScene, beam->toEntity),
            LOCT("A GameObject or bone GameObject can be the end. To follow a moving part, you can place it as a child of that part."),
            LOCT("Not connected. Create an end point or select an existing Object."))) {
            return true;
        }
    }
    if (line) {
        if (DrawSlot(ctx, state, "VFX Start", Args(object, "vfx_line", "from"), Guid(*ctx.activeScene, line->fromEntity),
            LOCT("A GameObject or bone GameObject can be the start. To follow a moving part, you can place it as a child of that part."),
            LOCT("Not connected. Create a start point or select an existing Object."))) {
            return true;
        }
        if (DrawSlot(ctx, state, "VFX End", Args(object, "vfx_line", "to"), Guid(*ctx.activeScene, line->toEntity),
            LOCT("A GameObject or bone GameObject can be the end. To follow a moving part, you can place it as a child of that part."),
            LOCT("Not connected. Create an end point or select an existing Object."))) {
            return true;
        }
    }
    if (agent)
        if (DrawSlot(ctx, state, "Chase Target", Args(object, "nav_agent"), Guid(*ctx.activeScene, agent->target),
            LOCT("A GameObject or bone GameObject can be the chase target. Place it at an independent root or sibling position, not as a descendant of the Agent itself."),
            LOCT("Not connected. Create a chase target or select an existing Object."))) {
            return true;
        }
    if (solver) {
        for (size_t index = 0; index < solver->chains.size(); ++index) {
            IdScope chainId(static_cast<int>(index));
            const auto& chain = solver->chains[index];
            ImGui::Text("IK %zu : %s", index, chain.targetName.c_str());
            if (DrawSlot(ctx, state, "IK Target", Args(object, "ik", "target", static_cast<int>(index)), chain.targetReference.guid,
                LOCT("You can select a Marker, an ordinary GameObject or a bone GameObject. Put a point that follows another character under that bone, and a fixed goal at an independent position."),
                LOCT("Not connected. Create or select the target of this IK chain."))) {
                return true;
            }
            if (DrawSlot(ctx, state, "IK Pole", Args(object, "ik", "pole", static_cast<int>(index)), chain.poleReference.guid,
                LOCT("You can select a Marker, an ordinary GameObject or a bone GameObject. To make the Pole follow a moving rig, place it on that rig."),
                LOCT("Not connected. Create or select the Pole that sets the bend direction of this IK chain."))) {
                return true;
            }
        }
    }
    if (warp) {
        auto args = Args(object, "motion_warp");
        if (DrawSlot(ctx, state, "MotionWarp Target", args, warp->targetReference.guid,
            LOCT("Only a TargetPoint can be connected. It is the point that drives the Warp, so place it at an independent root or sibling position, not as a descendant of the Warp target."),
            LOCT("Not connected. Create a TargetPoint or select an existing point."), true)) {
            return true;
        }
        const int current = static_cast<int>(warp->targetPointMode);
        if (current < 0 || current > 1) {
            widgets::NoteText(LOCT("The follow method is invalid"));
        }
        int mode = current == 1 ? 1 : 0;
        ImGui::BeginDisabled(!IsControlPointAuthoringAllowed(ctx));
        const char* const MODES[] = {LOCT("Use the starting pose"), LOCT("Follow the point at runtime")};
        const bool changed = property::Combo(LOC("MotionWarp follow method"), &mode, MODES, 2);
        ImGui::EndDisabled();
        if (changed) {
            args.Set("target", warp->targetReference.guid);
            args.Set("mode", std::string(mode == 1 ? "LIVE" : "CAPTURED"));
            return Invoke(ctx, state, "target_point.bind_reference", args);
        }
    }
    if (lod) {
        if (DrawSlot(ctx, state, "LOD Distance Center", Args(object, "lod_center"), lod->centerTarget.guid,
            LOCT("Only a TargetPoint can be connected. If the center should move with the LOD target group, place it under that root; for a fixed position, place it independently."),
            scene::ControlPointTraitsOf(*lod).inlineNumeric
                ? LOCT("Not connected. The owner origin is currently used as the center. Create or select a TargetPoint to change the center.")
                : LOCT("Not connected. Create a TargetPoint or select an existing point."), true)) {
            return true;
        }
        if (scene::ControlPointTraitsOf(*lod).inlineNumeric) {
            widgets::NoteText(LOCT("Distance center: owner origin"));
        }
    }
    if (light && DrawAnchor(ctx, state, object, "light")) {
        return true;
    }
    return flow && DrawAnchor(ctx, state, object, "flow_field");
}

} // namespace fbzz::editor
