/// @file    ViewportControlPointOverlay.cpp
/// @brief   Scene Viewで制御点編集を開始するための案内Overlay。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include "ViewportCommon.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/ControlPoints/NavigationControlPoints.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor {
namespace {

struct OverlayState {
    std::uint64_t sceneGeneration = 0;
    std::string identity;
    std::string message;
    std::string statusMessage;
    bool capturedMouse = false;
};

struct ComponentView {
    const char* kind = "";
    const char* label = "";
    scene::ControlPointSourceTraits source;
    scene::ControlPointRuntimeMode runtime = scene::ControlPointRuntimeMode::LIVE;
    std::size_t pointCount = 0;
    bool valid = true;
    bool stale = false;
    bool hasRuntimeMode = true;
    bool statusKnown = true;
};

OverlayState& State()
{
    static OverlayState state;
    return state;
}

bool HasPointOwner(scene::GameObject& object)
{
    const auto* water = object.GetComponent<scene::WaterComponent>();
    return (water && (IsLakeSurface(water->surfaceShape)
        || IsRiverSurface(water->surfaceShape)))
        || object.GetComponent<scene::SplineComponent>()
        || object.GetComponent<scene::LineRendererComponent>()
        || object.GetComponent<scene::NavMeshPatrolComponent>()
        || object.GetComponent<scene::NavMeshOffMeshLinkComponent>();
}

scene::GameObject* ResolveOwner(EditorContext& ctx)
{
    if (!ctx.activeScene) {
        return nullptr;
    }
    if (scene::GameObject* selected = ctx.GetSelectedGO(); selected && HasPointOwner(*selected)) {
        return selected;
    }
    if (ctx.controlPointOwnerGuid.empty()) {
        return nullptr;
    }
    scene::GameObject* owner = ctx.activeScene->FindByGuid(ctx.controlPointOwnerGuid);
    return owner && HasPointOwner(*owner) ? owner : nullptr;
}

const char* SourceLabel(const scene::ControlPointSourceTraits& source)
{
    if (source.inlineNumeric) {
        return LOCT("Numeric points");
    }
    if (source.targetObjects) {
        return LOCT("TargetPoint reference");
    }
    return LOCT("Invalid position source");
}

const char* RuntimeLabel(scene::ControlPointRuntimeMode mode)
{
    switch (mode) {
    case scene::ControlPointRuntimeMode::LIVE:
        return "LIVE";
    case scene::ControlPointRuntimeMode::BAKED_STATIC:
        return "BAKED_STATIC";
    default:
        return LOCT("Invalid run mode");
    }
}

/// @brief 点を持つコンポーネント 1 つの表示用の記述を作る。入力元の違いはアダプターが吸収する。
/// @param[in] statusKnown true なら制作時の読み取りで解決し、有効性とベイクの鮮度を確かめる。
template<class Component>
ComponentView MakeComponentView(scene::Scene& world, scene::GameObject& owner, Component& component,
                                const char* kind, const char* label, bool statusKnown)
{
    const scene::ControlPointSourceView source = scene::DescribeControlPointSource(component);
    ComponentView view;
    view.kind = kind;
    view.label = label;
    view.source = source.traits;
    view.runtime = source.runtimeMode;
    view.pointCount = source.pointCount;
    view.hasRuntimeMode = source.hasRuntimeMode;
    view.statusKnown = statusKnown;
    if (statusKnown) {
        const scene::OwnerControlPointList points = scene::ResolveOwnerControlPoints(world, owner.GetID(),
            component, scene::ControlPointResolveIntent::AUTHORING_READ);
        view.valid = points.valid;
        view.stale = points.stale;
    }
    return view;
}

void CollectComponentViews(scene::Scene& world, scene::GameObject& owner,
                           std::vector<ComponentView>& views, bool resolveStatus,
                           std::string_view resolveKind = {})
{
    const auto shouldResolveStatus = [resolveStatus, resolveKind](std::string_view kind) {
        return resolveStatus && (resolveKind.empty() || resolveKind == kind);
    };
    if (auto* water = owner.GetComponent<scene::WaterComponent>(); water
        && (IsLakeSurface(water->surfaceShape)
            || IsRiverSurface(water->surfaceShape))) {
        const char* label = IsLakeSurface(water->surfaceShape)
            ? "Water Lake" : "Water River";
        views.push_back(MakeComponentView(world, owner, *water, "water", label, shouldResolveStatus("water")));
    }
    if (auto* spline = owner.GetComponent<scene::SplineComponent>()) {
        views.push_back(MakeComponentView(world, owner, *spline, "spline", "Spline", shouldResolveStatus("spline")));
    }
    if (auto* line = owner.GetComponent<scene::LineRendererComponent>()) {
        views.push_back(MakeComponentView(world, owner, *line, "line", "Line Renderer", shouldResolveStatus("line")));
    }
    if (auto* patrol = owner.GetComponent<scene::NavMeshPatrolComponent>()) {
        views.push_back(MakeComponentView(world, owner, *patrol, "patrol", "NavMesh Patrol", shouldResolveStatus("patrol")));
    }
    if (auto* link = owner.GetComponent<scene::NavMeshOffMeshLinkComponent>()) {
        views.push_back(MakeComponentView(world, owner, *link, "nav_link", "NavMesh Off-Mesh Link", shouldResolveStatus("nav_link")));
    }
}

const char* UnavailableReason(const EditorContext& ctx, bool editable)
{
    if (!ctx.activeScene) {
        return LOCT("No Scene to edit");
    }
    if (!editable) {
        return LOCT("Cannot edit during Play / Pause");
    }
    if (ctx.playMode && ctx.playMode->HasPendingRestore()) {
        return LOCT("The Play Scene is being restored");
    }
    if (ctx.managedBuildBusy) {
        return LOCT("A Managed build is running");
    }
    if (!ctx.undoStack || !ctx.undoStack->IsRecordingEnabled()) {
        return LOCT("Undo recording is unavailable");
    }
    return nullptr;
}

OpArgs OwnerArgs(const scene::GameObject& owner, const char* kind)
{
    OpArgs args;
    args.Set("node", owner.instanceId);
    args.Set("kind", std::string(kind));
    return args;
}

bool InvokeAction(EditorContext& ctx, OverlayState& state, std::string_view opId,
                  const OpArgs& args)
{
    const OpResult result = InvokeOperator(ctx, opId, args);
    state.statusMessage.clear();
    state.message = result.ok ? std::string{} : OperatorFailureReason(result);
    return result.ok;
}

bool ConvertSource(EditorContext& ctx, OverlayState& state, scene::GameObject& owner,
                   const ComponentView& view)
{
    const std::string ownerGuid = owner.instanceId;
    OpArgs convert = OwnerArgs(owner, view.kind);
    const bool toObjects = !view.source.targetObjects;
    convert.Set("source", std::string(toObjects ? "POINT_OBJECTS" : "INLINE"));
    const OpResult converted = InvokeOperator(ctx, "control_points.convert", convert);
    state.statusMessage.clear();
    state.message = converted.ok ? std::string{} : OperatorFailureReason(converted);
    if (!converted.ok) {
        return true;
    }

    if (toObjects) {
        OpArgs edit;
        edit.Set("owner", ownerGuid);
        if (!InvokeAction(ctx, state, "control_points.edit", edit)) {
            return true;
        }
        const auto* targets = converted.data.Find("targets");
        if (targets && targets->IsArray() && !targets->AsArray().empty()
            && targets->AsArray().front().IsString()) {
            if (auto* target = ctx.activeScene->FindByGuid(targets->AsArray().front().AsString())) {
                RevealInHierarchy(ctx, target->GetID());
            }
        }
    } else if (ctx.controlPointOwnerGuid == ownerGuid) {
        OpArgs edit;
        edit.Set("owner", std::string{});
        static_cast<void>(InvokeAction(ctx, state, "control_points.edit", edit));
    }
    return true;
}

bool DrawOwnerView(EditorContext& ctx, OverlayState& state, scene::GameObject& owner,
                   ComponentView view, bool editable, bool blocked)
{
    const bool active = ctx.controlPointOwnerGuid == owner.instanceId;
    const bool objectSource = view.source.targetObjects;
    const bool authoringAllowed = IsControlPointAuthoringAllowed(ctx);
    const bool ownerLocked = ctx.IsLocked(owner.GetID());
    ImGui::PushID(view.kind);
    ImGui::Text(LOCT("%s · %zu point(s)"), view.label, view.pointCount);
    if (view.hasRuntimeMode) {
        ImGui::TextDisabled(LOCT("Position: %s | Run: %s"), SourceLabel(view.source), RuntimeLabel(view.runtime));
    } else {
        ImGui::TextDisabled(LOCT("Position: %s | Run: imported at NavMesh Bake"), SourceLabel(view.source));
    }
    if (!view.statusKnown) {
        ImGui::TextDisabled(LOCT("Constant analysis is skipped."));
        ImGui::BeginDisabled(!editable);
        const bool diagnosePressed = ImGui::SmallButton(LOC("Check status"));
        ImGui::EndDisabled();
        if (!editable) {
            ImGui::TextDisabled(LOCT("Status check is available in Edit mode."));
        }
        if (diagnosePressed) {
            std::vector<ComponentView> diagnosedViews;
            CollectComponentViews(*ctx.activeScene, owner, diagnosedViews, true, view.kind);
            for (const ComponentView& diagnosed : diagnosedViews) {
                if (std::string_view(diagnosed.kind) == view.kind) {
                    view = diagnosed;
                    break;
                }
            }
            if (view.statusKnown && view.stale) {
                state.statusMessage = LOCT("As of the check: the static bake is out of date");
            } else if (view.statusKnown && !view.valid) {
                state.statusMessage = LOCT("As of the check: check the point references or coordinates");
            } else if (view.statusKnown) {
                state.statusMessage = LOCT("As of the check: control points and bake are valid");
            } else {
                state.statusMessage = LOCT("Could not check the status");
            }
            widgets::TextWrapped("%s", loc::RuntimeText(state.statusMessage.c_str()));
            ImGui::TextDisabled(LOCT("Check the details and bake updates in the Inspector."));
            ImGui::PopID();
            return true;
        }
        if (!state.statusMessage.empty()) {
            widgets::TextWrapped("%s", loc::RuntimeText(state.statusMessage.c_str()));
        }
        ImGui::TextDisabled(LOCT("Check the details and bake updates in the Inspector."));
    } else if (view.stale) {
        ImGui::TextColored({1.0f, 0.72f, 0.25f, 1.0f}, LOCT("The static bake is out of date"));
    } else if (!view.valid) {
        ImGui::TextColored({1.0f, 0.72f, 0.25f, 1.0f}, LOCT("Check the point references or coordinates"));
    }

    const char* editLabel = active ? LOC("End point editing") : LOC("Start point editing");
    OpArgs edit;
    edit.Set("owner", active ? std::string{} : owner.instanceId);
    const bool editAllowed = editable && !blocked && authoringAllowed
        && (active || !ownerLocked);
    ImGui::BeginDisabled(!editAllowed || (objectSource && !CanInvokeOperator(ctx, "control_points.edit", edit)));
    const bool editPressed = ImGui::SmallButton(editLabel);
    ImGui::EndDisabled();
    if (editPressed) {
        if (!active && !objectSource) {
            static_cast<void>(ConvertSource(ctx, state, owner, view));
        } else {
            static_cast<void>(InvokeAction(ctx, state, "control_points.edit", edit));
        }
        ImGui::PopID();
        return true;
    }
    ImGui::SameLine();

    OpArgs convert = OwnerArgs(owner, view.kind);
    const bool toObjects = !objectSource;
    convert.Set("source", std::string(toObjects ? "POINT_OBJECTS" : "INLINE"));
    const char* convertLabel = toObjects ? LOC("Convert to TargetPoint") : LOC("Revert to Numeric Points");
    const bool convertAllowed = editable && !blocked && authoringAllowed && !ownerLocked;
    ImGui::BeginDisabled(!convertAllowed || !CanInvokeOperator(ctx, "control_points.convert", convert));
    const bool convertPressed = ImGui::SmallButton(convertLabel);
    ImGui::EndDisabled();
    if (convertPressed) {
        static_cast<void>(ConvertSource(ctx, state, owner, view));
        ImGui::PopID();
        return true;
    }
    ImGui::PopID();
    return false;
}

} // namespace

bool DrawControlPointOverlay(EditorContext& ctx, const ImVec2& viewportMin,
                             const ImVec2& viewportSize, bool editable, bool blocked)
{
    auto& state = State();
    // カード非表示中のrelease eventを取り逃がしても、再表示時にmouse占有を残さない。
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        state.capturedMouse = false;
    }
    if (!ctx.activeScene) {
        return false;
    }
    scene::GameObject* owner = ResolveOwner(ctx);
    scene::GameObject* selectedPoint = nullptr;
    for (const scene::EntityID id : ctx.selectedEntities) {
        scene::GameObject* selected = ctx.activeScene->GetGameObject(id);
        if (selected && selected->GetComponent<scene::TargetPointComponent>()) {
            selectedPoint = selected;
            break;
        }
    }
    if (!owner && !selectedPoint) {
        return false;
    }

    const std::uint64_t generation = ctx.activeScene->GetRenderSceneGeneration();
    const std::string identity = owner ? owner->instanceId : selectedPoint->instanceId;
    if (state.sceneGeneration != generation || state.identity != identity) {
        state = {};
        state.sceneGeneration = generation;
        state.identity = identity;
    }

    std::vector<ComponentView> views;
    if (owner) {
        CollectComponentViews(*ctx.activeScene, *owner, views, false);
    }

    const float margin = 6.0f;
    const float width = (std::min)(340.0f, viewportSize.x - margin * 2.0f);
    const float toolbarRows = ctx.mapEditingMode ? 2.0f : 1.0f;
    const float top = margin + toolbarRows * ImGui::GetFrameHeight() + 12.0f;
    const float height = (std::min)(196.0f, viewportSize.y - top - margin);
    const float minimumHeight = owner ? 160.0f : 62.0f;
    if (width < 180.0f || height < minimumHeight) {
        return false;
    }

    const ImVec2 cardMin{viewportMin.x + margin, viewportMin.y + top};
    const ImVec2 cardMax{cardMin.x + width, cardMin.y + height};
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(cardMin, cardMax, IM_COL32(19, 23, 30, 232), 5.0f);
    draw->AddRect(cardMin, cardMax, IM_COL32(115, 133, 153, 235), 5.0f, 0, 1.0f);
    ImGui::PushClipRect(cardMin, cardMax, true);
    const ImVec2 savedCursor = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos({cardMin.x + 8.0f, cardMin.y + 6.0f});
    const float wrapWidth = width - 16.0f;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrapWidth);

    ImGui::TextUnformatted(LOCT("Control points"));
    const char* unavailable = UnavailableReason(ctx, editable);
    if (unavailable) {
        ImGui::TextColored({1.0f, 0.72f, 0.25f, 1.0f}, LOCT("Cannot edit: %s"), unavailable);
    } else if (blocked) {
        ImGui::TextDisabled(LOCT("Another Viewport tool is receiving input"));
    }

    bool handled = false;
    if (owner) {
        if (!views.empty()) {
            handled = DrawOwnerView(ctx, state, *owner, views.front(), editable, blocked);
        }
        if (!handled && views.size() > 1) {
            ImGui::TextDisabled(LOCT("Other point-list settings are shown in the Inspector"));
        }
        if (!state.message.empty()) {
            ImGui::TextColored({1.0f, 0.62f, 0.48f, 1.0f}, "%s", loc::RuntimeText(state.message.c_str()));
        }
        if (!handled && !views.empty()) {
            const auto& first = views.front();
            const char* help = nullptr;
            if (first.source.inlineNumeric) {
                help = LOCT("Converting creates TargetPoints at the current positions and connects them as ordered references.");
            } else if (std::string_view(first.kind) == "line") {
                const auto* line = owner->GetComponent<scene::LineRendererComponent>();
                help = line && line->space == scene::LineSpace::Local
                    ? LOCT("Points of a Local Line are children of the owner. Click a point to select it and adjust with the Move Gizmo.")
                    : LOCT("Points of a World Line are independent Objects at the Scene root. Click to select and adjust with the Move Gizmo.");
            } else if (std::string_view(first.kind) == "patrol"
                || std::string_view(first.kind) == "nav_link") {
                help = LOCT("Points are independent Objects at the Scene root. Click a point to select it and adjust with the Move Gizmo.");
            } else {
                help = LOCT("Click a point to select it and drag the Move Gizmo. For rotation and scaling, choose the corresponding Gizmo.");
            }
            const float remainingHeight = cardMax.y - ImGui::GetCursorScreenPos().y - 6.0f;
            const float helpHeight = ImGui::CalcTextSize(help, nullptr, false, wrapWidth).y
                + ImGui::GetStyle().ItemSpacing.y;
            if (remainingHeight >= helpHeight) {
                widgets::TextWrapped("%s", help);
            }
        }
    } else if (!state.message.empty()) {
        ImGui::TextColored({1.0f, 0.62f, 0.48f, 1.0f}, "%s", loc::RuntimeText(state.message.c_str()));
    }

    if (!handled && selectedPoint) {
        ImGui::Separator();
        const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
        if (cardMax.y - ImGui::GetCursorScreenPos().y - 6.0f >= lineHeight) {
            ImGui::Text(LOCT("Selected: %s"), selectedPoint->name.c_str());
            const char* instructions = LOCT("Click to select, Shift to add, Ctrl to toggle. Drag the Move Gizmo to adjust positions.");
            const float instructionHeight = ImGui::CalcTextSize(instructions, nullptr, false, wrapWidth).y
                + ImGui::GetStyle().ItemSpacing.y;
            if (cardMax.y - ImGui::GetCursorScreenPos().y - 6.0f >= instructionHeight) {
                widgets::TextWrapped("%s", instructions);
            }
        }
    }

    const bool hovered = ImGui::IsMouseHoveringRect(cardMin, cardMax);
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state.capturedMouse = true;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        state.capturedMouse = false;
    }
    ImGui::PopTextWrapPos();
    ImGui::SetCursorScreenPos(savedCursor);
    ImGui::PopClipRect();
    return hovered || state.capturedMouse || handled;
}

} // namespace fbzz::editor
