/// @file    AdditionalControlPointInspector.cpp
/// @brief   Patrol、Line、Off-Mesh Linkの制御点sourceとordered bindingをInspectorへ表示する。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Tools/AdditionalControlPointEditing.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/ControlPoints/NavigationControlPoints.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <imgui.h>
#include <array>
#include <cstdint>
#include <string>
#include <type_traits>

namespace fbzz::editor {
namespace {

struct PanelState {
    std::uint64_t sceneGeneration = 0; ///< 表示中のシーン世代。
    std::string ownerGuid; ///< 対象の所有者の GUID。
    std::string message; ///< 結果のメッセージ。
    math::Vector3 newPosition{}; ///< 新しい制御点の位置。
    std::array<math::Vector3, 2> linkEndpointPositions{}; ///< ナビリンクの始点と終点の位置。
};

OpArgs OwnerArgs(const scene::GameObject& owner, const char* kind)
{
    OpArgs args;
    args.Set("node", owner.instanceId);
    args.Set("kind", std::string(kind));
    return args;
}

bool Invoke(EditorContext& ctx, PanelState& state, const char* opId, const OpArgs& args)
{
    const auto result = InvokeOperator(ctx, opId, args);
    state.message = result.ok ? std::string{} : result.message;
    return true;
}

bool Button(EditorContext& ctx, PanelState& state, const char* label,
    const char* opId, const OpArgs& args)
{
    ImGui::BeginDisabled(!CanInvokeOperator(ctx, opId, args));
    const bool pressed = ImGui::Button(label);
    ImGui::EndDisabled();
    return pressed && Invoke(ctx, state, opId, args);
}

const char* AuthoringUnavailableReason(const EditorContext& ctx)
{
    if (!ctx.activeScene) {
        return LOCT("There is no Scene to edit.");
    }
    if (ctx.playMode && !ctx.playMode->IsInEditor()) {
        return "Control points cannot be edited during Play or Pause. Stop Play first.";
    }
    if (ctx.playMode && ctx.playMode->HasPendingRestore()) {
        return LOCT("The Play Scene is being restored. You can edit after it finishes.");
    }
    if (ctx.managedBuildBusy) {
        return "Control points cannot be edited while a managed build is running.";
    }
    if (!ctx.undoStack || !ctx.undoStack->IsRecordingEnabled()) {
        return "Control points cannot be edited because undo recording is unavailable.";
    }
    return nullptr;
}

const char* PointSourceLabel(const scene::ControlPointSourceTraits& source)
{
    if (source.inlineNumeric) {
        return LOCT("Numeric array (INLINE)");
    }
    if (source.targetObjects) {
        return LOCT("TargetPoint reference (POINT_OBJECTS)");
    }
    return LOCT("Invalid source setting");
}

const char* RuntimeModeLabel(scene::ControlPointRuntimeMode mode)
{
    if (mode == scene::ControlPointRuntimeMode::LIVE) {
        return "LIVE";
    }
    if (mode == scene::ControlPointRuntimeMode::BAKED_STATIC) {
        return "BAKED_STATIC";
    }
    return LOCT("Invalid runtime mode");
}

struct IdScope {
    explicit IdScope(const char* value) { ImGui::PushID(value); }
    explicit IdScope(int value) { ImGui::PushID(value); }
    ~IdScope() { ImGui::PopID(); }
};

bool ChooseTarget(EditorContext& ctx, PanelState& state, const OpArgs& ownerArgs,
    const scene::ObjectReference& reference, std::uint32_t id, const char* label)
{
    auto* selected = reference.guid.empty() ? nullptr : ctx.activeScene->FindByGuid(reference.guid);
    const char* preview = selected ? selected->name.c_str()
        : reference.guid.empty() ? LOCT("Not connected") : LOCT("Reference not found");
    if (ImGui::BeginCombo(label, preview)) {
        bool handled = false;
        for (auto& target : ctx.activeScene->GameObjects()) {
            if (!target.GetComponent<scene::TargetPointComponent>()) {
                continue;
            }
            IdScope targetId(target.instanceId.c_str());
            if (ImGui::Selectable(target.name.c_str(), target.instanceId == reference.guid)) {
                auto args = ownerArgs;
                args.Set("id", static_cast<int>(id));
                args.Set("target", target.instanceId);
                handled = Invoke(ctx, state, "control_points.bind", args);
                break;
            }
        }
        ImGui::EndCombo();
        if (handled) {
            return true;
        }
    }
    if (selected) {
        OpArgs args;
        args.Set("target", selected->instanceId);
        if (Button(ctx, state, LOC("Select Point"), "control_points.select", args)) {
            return true;
        }
    }
    return false;
}

template<typename Component>
bool DrawSourceControls(EditorContext& ctx, scene::GameObject& owner,
    Component& component, const char* kind, std::size_t effectivePointCount,
    bool effectivePointsValid, PanelState& state)
{
    const auto ownerArgs = OwnerArgs(owner, kind);
    if constexpr (std::is_same_v<Component, scene::NavMeshPatrolComponent>
        || std::is_same_v<Component, scene::LineRendererComponent>
        || std::is_same_v<Component, scene::NavMeshOffMeshLinkComponent>) {
        const bool objectSource = scene::ControlPointTraitsOf(component).targetObjects;
        const bool alreadyEditing = ctx.controlPointOwnerGuid == owner.instanceId;
        OpArgs edit;
        edit.Set("owner", alreadyEditing ? std::string{} : owner.instanceId);
        ImGui::BeginDisabled(!objectSource && !alreadyEditing);
        const bool editHandled = Button(ctx, state,
            alreadyEditing ? LOC("End Point Editing") : LOC("Start Point Editing"), "control_points.edit", edit);
        ImGui::EndDisabled();
        if (editHandled) {
            return true;
        }
        ImGui::SameLine();
    }
    const bool objectSource = scene::ControlPointTraitsOf(component).targetObjects;
    auto sourceArgs = ownerArgs;
    sourceArgs.Set("source", std::string(objectSource ? "INLINE" : "POINT_OBJECTS"));
    if (Button(ctx, state, objectSource ? LOC("Revert to Numeric") : LOC("Convert to TargetPoint"),
        "control_points.convert", sourceArgs)) {
        return true;
    }

    const std::size_t sourceRowCount = [&] {
        if constexpr (std::is_same_v<Component, scene::LineRendererComponent>)
            return objectSource ? component.pointBindings.size() : component.points.size();
        else if constexpr (std::is_same_v<Component, scene::NavMeshPatrolComponent>)
            return objectSource ? component.waypointBindings.size() : component.waypoints.size();
        else {
            return std::size_t{2};
        }
    }();
    ImGui::TextDisabled(LOCT("Position source: %s"), PointSourceLabel(scene::ControlPointTraitsOf(component)));
    if (effectivePointsValid) {
        ImGui::TextDisabled(LOCT("Valid points: %zu"), effectivePointCount);
    } else {
        ImGui::TextColored({1.0f, 0.7f, 0.25f, 1.0f}, LOCT("Cannot resolve the valid points (input rows: %zu)"), sourceRowCount);
    }

    if constexpr (std::is_same_v<Component, scene::LineRendererComponent>) {
        const char* space = component.space == scene::LineSpace::Local ? "Local" :
            component.space == scene::LineSpace::World ? "World" : LOCT("Invalid");
        ImGui::TextDisabled(LOCT("Runtime mode: %s | Coordinate space: %s"), RuntimeModeLabel(component.pointRuntimeMode), space);
        if (component.space == scene::LineSpace::Local) {
            ImGui::TextWrapped(LOCT("TargetPoints of a Local Line are created and connected as children of the owner and move together with it."));
        } else {
            ImGui::TextWrapped(LOCT("TargetPoints of a World Line are created and connected as independent GameObjects at the Scene root."));
        }
    } else if constexpr (std::is_same_v<Component, scene::NavMeshPatrolComponent>) {
        ImGui::TextDisabled(LOCT("Runtime mode: %s"), RuntimeModeLabel(component.pointRuntimeMode));
        ImGui::TextWrapped(LOCT("TargetPoints of a Patrol are created and connected as independent GameObjects at the Scene root."));
    } else {
        ImGui::TextDisabled(LOCT("Runtime mode: endpoints are captured at NavMesh Bake (no individual LIVE/BAKED_STATIC setting)."));
        ImGui::TextWrapped(LOCT("TargetPoints of an Off-Mesh Link are created and connected as independent GameObjects at the Scene root."));
    }

    if (!objectSource) {
        ImGui::TextWrapped(LOCT("Numeric points are in use. Converting to TargetPoint creates point GameObjects from the current positions and connects them as ordered references. Gizmo editing can start after the conversion."));
    } else {
        ImGui::TextWrapped(LOCT("Select a reference and press \"Select Point\" to select it in the Hierarchy. Start point editing to move it with the Viewport Gizmo."));
    }

    if constexpr (std::is_same_v<Component, scene::NavMeshPatrolComponent>
        || std::is_same_v<Component, scene::LineRendererComponent>) {
        const bool baked = component.pointRuntimeMode == scene::ControlPointRuntimeMode::BAKED_STATIC;
        auto runtime = ownerArgs;
        runtime.Set("mode", std::string(baked ? "LIVE" : "BAKED_STATIC"));
        if (baked && Button(ctx, state, LOC("Follow TargetPoint"), "control_points.set_runtime", runtime)) {
            return true;
        }
        if (baked) {
            ImGui::SameLine();
        }
        if (Button(ctx, state, baked ? LOC("Update Bake") : LOC("Static Bake"),
            "control_points.bake", ownerArgs)) {
            return true;
        }
        if (baked) {
            ImGui::TextDisabled(LOCT("At runtime the numeric snapshot saved last is used."));
        }
    }
    return false;
}

bool DrawLineRows(EditorContext& ctx, scene::GameObject& owner,
    scene::LineRendererComponent& line, PanelState& state)
{
    const auto ownerArgs = OwnerArgs(owner, "line");
    for (std::size_t index = 0; index < line.pointBindings.size(); ++index) {
        const auto& row = line.pointBindings[index];
        IdScope rowScope(static_cast<int>(row.id));
        if (!ImGui::TreeNode("LinePoint", LOCT("Point %zu · ID %u"), index + 1, row.id)) {
            continue;
        }
        bool handled = ChooseTarget(ctx, state, ownerArgs, row.target, row.id, LOCT("Connection target"));
        auto args = ownerArgs;
        args.Set("id", static_cast<int>(row.id));
        if (!handled && ImGui::SmallButton(LOC("Clear Reference"))) {
            handled = Invoke(ctx, state, "control_points.unbind", args);
        }
        ImGui::SameLine();
        if (!handled && ImGui::SmallButton(LOC("Delete Row"))) {
            handled = Invoke(ctx, state, "control_points.remove", args);
        }
        ImGui::SameLine();
        if (!handled && index > 0 && ImGui::SmallButton(LOC("Up"))) {
            args.Set("toIndex", static_cast<int>(index - 1));
            handled = Invoke(ctx, state, "control_points.reorder", args);
        }
        ImGui::SameLine();
        if (!handled && index + 1 < line.pointBindings.size() && ImGui::SmallButton(LOC("Down"))) {
            args.Set("toIndex", static_cast<int>(index + 1));
            handled = Invoke(ctx, state, "control_points.reorder", args);
        }
        ImGui::TreePop();
        if (handled) {
            return true;
        }
    }
    return false;
}

bool DrawPatrolRows(EditorContext& ctx, scene::GameObject& owner,
    scene::NavMeshPatrolComponent& patrol, PanelState& state)
{
    const auto ownerArgs = OwnerArgs(owner, "patrol");
    for (std::size_t index = 0; index < patrol.waypointBindings.size(); ++index) {
        const auto& row = patrol.waypointBindings[index];
        IdScope rowScope(static_cast<int>(row.id));
        if (!ImGui::TreeNode("PatrolPoint", LOCT("Waypoint %zu · ID %u"), index + 1, row.id)) {
            continue;
        }
        bool handled = ChooseTarget(ctx, state, ownerArgs, row.target, row.id, LOCT("Connection target"));
        auto args = ownerArgs;
        args.Set("id", static_cast<int>(row.id));
        if (!handled && ImGui::SmallButton(LOC("Clear Reference"))) {
            handled = Invoke(ctx, state, "control_points.unbind", args);
        }
        ImGui::SameLine();
        if (!handled && ImGui::SmallButton(LOC("Delete Row"))) {
            handled = Invoke(ctx, state, "control_points.remove", args);
        }
        ImGui::SameLine();
        if (!handled && index > 0 && ImGui::SmallButton(LOC("Up"))) {
            args.Set("toIndex", static_cast<int>(index - 1));
            handled = Invoke(ctx, state, "control_points.reorder", args);
        }
        ImGui::SameLine();
        if (!handled && index + 1 < patrol.waypointBindings.size() && ImGui::SmallButton(LOC("Down"))) {
            args.Set("toIndex", static_cast<int>(index + 1));
            handled = Invoke(ctx, state, "control_points.reorder", args);
        }
        if (!handled) {
            float wait = row.waitTime, speed = row.speed;
            if (property::InputFloat(LOC("Wait time (s)"), &wait, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                args.Set("waitTime", wait);
                args.Set("speed", speed);
                handled = Invoke(ctx, state, "control_points.set_patrol_attributes", args);
            }
            if (!handled && property::InputFloat(LOC("Move speed (m/s)"), &speed, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                args.Set("waitTime", wait);
                args.Set("speed", speed);
                handled = Invoke(ctx, state, "control_points.set_patrol_attributes", args);
            }
        }
        ImGui::TreePop();
        if (handled) {
            return true;
        }
    }
    return false;
}

bool DrawNavLink(EditorContext& ctx, scene::GameObject& owner,
    scene::NavMeshOffMeshLinkComponent& link, PanelState& state)
{
    const auto ownerArgs = OwnerArgs(owner, "nav_link");
    for (std::uint32_t id = 1; id <= 2; ++id) {
        IdScope endpoint(static_cast<int>(id));
        const char* label = id == 1 ? LOCT("Start") : LOCT("End");
        const auto& reference = id == 1 ? link.startTarget : link.endTarget;
        bool handled = ChooseTarget(ctx, state, ownerArgs, reference, id, label);
        auto args = ownerArgs;
        args.Set("id", static_cast<int>(id));
        if (!handled && !reference.guid.empty() && ImGui::SmallButton(LOC("Clear Reference"))) {
            handled = Invoke(ctx, state, "control_points.unbind", args);
        }
        if (!handled && reference.guid.empty()) {
            ImGui::InputFloat3(id == 1 ? LOC("New start world position") : LOC("New end world position"),
                &state.linkEndpointPositions[id - 1].x);
            args.Set("worldPosition", state.linkEndpointPositions[id - 1]);
            handled = Button(ctx, state, id == 1 ? LOC("Create Start Point") : LOC("Create End Point"), "control_points.add", args);
        }
        if (handled) {
            return true;
        }
    }
    ImGui::TextWrapped(LOCT("Select the start and the end, then use \"Select Point\" to jump to the Hierarchy and edit with the Viewport Gizmo."));
    return false;
}

} // namespace

bool DrawAdditionalControlPointInspector(EditorContext& ctx, scene::GameObject& object)
{
    if (!ctx.activeScene) {
        return false;
    }
    auto* patrol = object.GetComponent<scene::NavMeshPatrolComponent>();
    auto* line = object.GetComponent<scene::LineRendererComponent>();
    auto* link = object.GetComponent<scene::NavMeshOffMeshLinkComponent>();
    if (!patrol && !line && !link) {
        return false;
    }

    static PanelState state;
    const auto generation = ctx.activeScene->GetRenderSceneGeneration();
    if (state.sceneGeneration != generation || state.ownerGuid != object.instanceId) {
        state = {};
        state.sceneGeneration = generation;
        state.ownerGuid = object.instanceId;
    }
    scene::FlushWorldTransforms(*ctx.activeScene);
    ImGui::SeparatorText(LOC("Control Points"));
    if (!state.message.empty()) {
        ImGui::TextWrapped("%s", LOCT(state.message.c_str()));
    }
    const char* unavailableReason = AuthoringUnavailableReason(ctx);
    if (unavailableReason) {
        ImGui::TextColored({1.0f, 0.7f, 0.25f, 1.0f}, LOCT("Cannot edit: %s"), unavailableReason);
    }
    ImGui::BeginDisabled(unavailableReason != nullptr);
    bool handled = false;
    if (line) {
        ImGui::TextUnformatted("Line Renderer");
        const auto snapshot = scene::ResolveLineControlPoints(*ctx.activeScene, object.GetID(), *line,
            scene::ControlPointReadContext::AUTHORING);
        if (snapshot.bakeStale) {
            ImGui::TextColored({1.0f, 0.7f, 0.25f, 1.0f}, LOCT("Points have changed. Update the bake before running."));
        }
        if (!snapshot.valid) {
            ImGui::TextWrapped(LOCT("Check the number of points, the references or the coordinates of the Line."));
        }
        handled = DrawSourceControls(ctx, object, *line, "line", snapshot.points.size(), snapshot.valid, state);
        if (!handled && scene::ControlPointTraitsOf(*line).targetObjects) {
            handled = DrawLineRows(ctx, object, *line, state);
        }
        if (!handled && scene::ControlPointTraitsOf(*line).targetObjects) {
            const bool worldSpace = line->space == scene::LineSpace::World;
            ImGui::InputFloat3(worldSpace ? LOC("New point world position") : LOC("New point Owner Local position"), &state.newPosition.x);
            auto args = OwnerArgs(object, "line");
            args.Set(worldSpace ? "worldPosition" : "localPosition", state.newPosition);
            handled = Button(ctx, state, LOC("Add Point"), "control_points.add", args);
        }
    }
    if (!handled && patrol) {
        ImGui::SeparatorText(LOC("NavMesh Patrol Route"));
        const auto snapshot = scene::ResolveNavMeshPatrolPoints(*ctx.activeScene,
            object.GetID(), *patrol, scene::ControlPointReadContext::AUTHORING);
        if (snapshot.bakeStale) {
            ImGui::TextColored({1.0f, 0.7f, 0.25f, 1.0f}, LOCT("Points have changed. Update the bake before running."));
        }
        if (!snapshot.valid) {
            ImGui::TextWrapped(LOCT("Check the references, coordinates or attributes of the patrol points."));
        }
        handled = DrawSourceControls(ctx, object, *patrol, "patrol", snapshot.points.size(), snapshot.valid, state);
        if (!handled && scene::ControlPointTraitsOf(*patrol).targetObjects) {
            handled = DrawPatrolRows(ctx, object, *patrol, state);
        }
        if (!handled && scene::ControlPointTraitsOf(*patrol).targetObjects) {
            property::InputFloat3(LOC("New patrol point world position"), &state.newPosition.x);
            auto args = OwnerArgs(object, "patrol");
            args.Set("worldPosition", state.newPosition);
            args.Set("waitTime", patrol->waitTime);
            args.Set("speed", 0.0f);
            handled = Button(ctx, state, LOC("Add Patrol Point"), "control_points.add", args);
        }
    }
    if (!handled && link) {
        ImGui::SeparatorText("NavMesh Off-Mesh Link");
        const auto snapshot = scene::ResolveNavMeshOffMeshLinkEndpoints(*ctx.activeScene, object.GetID(), *link);
        if (!snapshot.valid) {
            ImGui::TextWrapped(LOCT("Check the references or coordinates of the start and end."));
        }
        handled = DrawSourceControls(ctx, object, *link, "nav_link", snapshot.valid ? 2u : 0u, snapshot.valid, state);
        if (!handled && scene::ControlPointTraitsOf(*link).targetObjects) {
            handled = DrawNavLink(ctx, object, *link, state);
        }
    }
    ImGui::EndDisabled();
    return handled;
}

} // namespace fbzz::editor
