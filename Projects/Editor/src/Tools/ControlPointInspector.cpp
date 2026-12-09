/// @file    ControlPointInspector.cpp
/// @brief   制御点の接続、変換、Bakeを登録済みOpから編集するInspector。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Editor/Tools/AdditionalControlPointEditing.hpp>
#include <Editor/Tools/TargetPointReferenceEditing.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Physics/ClothComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <imgui.h>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace fbzz::editor {
namespace {
struct IdScope {
    explicit IdScope(const char* id) { ImGui::PushID(id); }
    explicit IdScope(int id) { ImGui::PushID(id); }
    ~IdScope() { ImGui::PopID(); }
};

struct PanelState {
    uint64_t scene = 0; ///< 表示中のシーン世代。
    std::string owner, message, target; ///< 対象の所有者、メッセージ、対象。
    math::Vector3 newPosition{}; ///< 新しい制御点の位置。
    int particle = 0; ///< 編集中の粒子の番号。
    float radius = 0.0f; ///< 編集中の半径。
    math::Vector3 offset{}; ///< 編集中のオフセット。
    uint32_t attachmentId = 0; ///< 固定点の ID。
    std::vector<std::string> referencingOwners; ///< この制御点を参照している所有者の一覧。
    bool connectionsChecked = false; ///< 接続の確認を済ませたか。
    bool motionInitialized = false; ///< 動作設定の編集を始めているか。
    uint64_t motionLifetime = 0; ///< 動作設定の編集中のコンポーネント寿命。
    physics::ClothSettings motionBaseline; ///< 動作設定の編集前の値。
    physics::ClothSettings motionDraft; ///< 動作設定の編集中の値。
};

OpArgs OwnerArgs(const scene::GameObject& object, const char* kind)
{
    OpArgs result;
    result.Set("node", object.instanceId);
    result.Set("kind", std::string(kind));
    return result;
}

bool Invoke(EditorContext& ctx, PanelState& state, const char* id, const OpArgs& args)
{
    const auto result = InvokeOperator(ctx, id, args);
    state.message = result.ok ? std::string{} : result.message;
    if (result.ok && std::string_view(id) == "target_point.inspect_connections") {
        state.referencingOwners.clear();
        if (const auto* owners = result.data.Find("owners"); owners && owners->IsArray()) {
            for (const auto& owner : owners->AsArray()) {
                if (const auto* guid = owner.Find("guid"); guid && guid->IsString()) {
                    state.referencingOwners.push_back(guid->AsString());
                }
            }
        }
        state.connectionsChecked = true;
    }
    if (result.ok && std::string_view(id) == "control_points.create_cloth_anchor") {
        if (const auto* target = result.data.Find("target"); target && target->IsString()) {
            state.target = target->AsString();
            if (auto* point = ctx.activeScene->FindByGuid(state.target)) {
                RevealInHierarchy(ctx, point->GetID());
            }
        }
        if (const auto* binding = result.data.Find("id"); binding && binding->IsInt()) {
            state.attachmentId = static_cast<uint32_t>(binding->AsInt());
        }
    }
    if (result.ok && (std::string_view(id) == "control_points.convert" || std::string_view(id) == "control_points.add")) {
        if (const auto* targets = result.data.Find("targets"); targets && targets->IsArray() && !targets->AsArray().empty()) {
            if (auto* point = ctx.activeScene->FindByGuid(targets->AsArray().front().AsString())) {
                RevealInHierarchy(ctx, point->GetID());
            }
        }
    }
    return true;
}

bool Button(EditorContext& ctx, PanelState& state, const char* label, const char* id, const OpArgs& args)
{
    ImGui::BeginDisabled(!CanInvokeOperator(ctx, id, args));
    const bool pressed = ImGui::Button(label);
    ImGui::EndDisabled();
    return pressed && Invoke(ctx, state, id, args);
}

bool DrawMarkerConnections(EditorContext& ctx, scene::GameObject& object, PanelState& state)
{
    IdScope scope("MarkerConnections");
    ImGui::SeparatorText(LOC("Target Point"));
    ImGui::TextWrapped(LOCT("Select a point in the Scene View and drag the move gizmo. Release to confirm; press Esc to cancel."));
    ImGui::TextWrapped(LOCT("Target points that use orientation can also be edited with the rotate and scale tools. Water width and depth are changed in the control point section of the consumer."));
    ImGui::TextWrapped(LOCT("Parenting only sets the placement reference. The point is connected only once a consumer's Inspector references it."));
    OpArgs query;
    query.Set("target", object.instanceId);
    if (Button(ctx, state, state.connectionsChecked ? LOC("Recheck Connections") : LOC("Check Connections"),
        "target_point.inspect_connections", query)) {
        return true;
    }
    if (state.connectionsChecked) {
        ImGui::TextDisabled(LOCT("Objects referencing this point at check time: %zu"), state.referencingOwners.size());
        if (state.referencingOwners.empty()) {
            ImGui::TextWrapped(LOCT("No connections found. Select a consumer and specify this TargetPoint in its control point or target field."));
        }
        for (const auto& guid : state.referencingOwners) {
            IdScope ownerId(guid.c_str());
            auto* owner = ctx.activeScene->FindByGuid(guid);
            ImGui::TextUnformatted(owner ? owner->name.c_str() : LOCT("Referencing object not found"));
            if (!owner) {
                continue;
            }
            ImGui::SameLine();
            OpArgs select;
            select.Set("target", guid);
            if (Button(ctx, state, LOC("Select Consumer"), "control_points.select", select)) {
                return true;
            }
        }
    }
    return false;
}

bool ChooseTarget(EditorContext& ctx, PanelState& state, const OpArgs& ownerArgs,
                  const scene::ObjectReference& reference, uint32_t id)
{
    auto* target = reference.guid.empty() ? nullptr : ctx.activeScene->FindByGuid(reference.guid);
    const char* label = target ? target->name.c_str() : reference.guid.empty() ? LOCT("Not connected") : LOCT("Reference not found");
    if (property::BeginCombo("TargetPoint", label)) {
        bool handled = false;
        for (auto& point : ctx.activeScene->GameObjects()) {
            if (!point.GetComponent<scene::TargetPointComponent>()) {
                continue;
            }
            IdScope pointId(point.instanceId.c_str());
            if (ImGui::Selectable(point.name.c_str(), point.instanceId == reference.guid)) {
                auto args = ownerArgs;
                args.Set("id", static_cast<int>(id));
                args.Set("target", point.instanceId);
                handled = Invoke(ctx, state, "control_points.bind", args);
                break;
            }
        }
        ImGui::EndCombo();
        if (handled) {
            return true;
        }
    }
    if (target) {
        OpArgs args;
        args.Set("target", reference.guid);
        if (Button(ctx, state, LOC("Select Point"), "control_points.select", args)) {
            return true;
        }
    }
    return false;
}

template<typename Component>
bool DrawPointOwner(EditorContext& ctx, scene::GameObject& object, Component& component,
                    const char* kind, PanelState& state)
{
    IdScope scope(kind);
    const auto args = OwnerArgs(object, kind);
    const scene::ControlPointSourceView source = scene::DescribeControlPointSource(component);
    const bool objects = source.traits.targetObjects;
    const size_t pointCount = source.pointCount;
    ImGui::SeparatorText(std::is_same_v<Component, scene::WaterComponent> ? LOC("Water Shape Points") : LOC("Spline Control Points"));
    ImGui::TextDisabled(LOCT("Position source: %s / %zu points"), objects ? "TargetPoint" : LOCT("Numeric point"), pointCount);
    OpArgs edit;
    edit.Set("owner", ctx.controlPointOwnerGuid == object.instanceId ? std::string{} : object.instanceId);
    ImGui::BeginDisabled(!objects && ctx.controlPointOwnerGuid != object.instanceId);
    const bool editingChanged = Button(ctx, state, ctx.controlPointOwnerGuid == object.instanceId ? LOC("End Point Editing") : LOC("Edit Points"), "control_points.edit", edit);
    ImGui::EndDisabled();
    if (editingChanged) {
        return true;
    }
    ImGui::SameLine();
    auto convert = args;
    convert.Set("source", std::string(objects ? "INLINE" : "POINT_OBJECTS"));
    if (Button(ctx, state, objects ? LOC("Revert to Numeric Points") : LOC("Convert to TargetPoint"), "control_points.convert", convert)) {
        return true;
    }
    if (!objects) {
        ImGui::TextWrapped(LOCT("\"Convert to TargetPoint\" creates ControlPoints and each point as children of the parent and connects them automatically. Then press \"Edit Points\"."));
        return false;
    }
    ImGui::TextWrapped(LOCT("Select the Hierarchy parent, then ControlPoints, then Point, or click a point in the Scene View and edit it with the move gizmo."));
    ImGui::TextWrapped(LOCT("To connect to existing points, open each row below and select a TargetPoint. The order of the points is the order of the rows."));
    const bool baked = component.pointRuntimeMode == scene::ControlPointRuntimeMode::BAKED_STATIC;
    ImGui::TextDisabled(LOCT("Runtime: %s"), baked ? LOCT("Static bake") : LOCT("Follows points (LIVE)"));
    auto runtime = args;
    runtime.Set("mode", std::string(baked ? "LIVE" : "BAKED_STATIC"));
    if (baked && Button(ctx, state, LOC("Follow Points at Runtime"), "control_points.set_runtime", runtime)) {
        return true;
    }
    if (baked) {
        ImGui::SameLine();
    }
    if (Button(ctx, state, baked ? LOC("Update Bake") : LOC("Static Bake"), "control_points.bake", args)) {
        return true;
    }
    if (baked) {
        ImGui::TextDisabled(LOCT("At runtime the baked shape is used."));
    }
    for (size_t index = 0; index < component.pointBindings.size(); ++index) {
        const auto& row = component.pointBindings[index];
        IdScope pointId(static_cast<int>(row.id));
        if (!ImGui::TreeNode("Point", LOCT("Point %zu"), index + 1)) {
            continue;
        }
        bool handled = ChooseTarget(ctx, state, args, row.target, row.id);
        auto action = args;
        action.Set("id", static_cast<int>(row.id));
        if (!handled && ImGui::SmallButton(LOC("Clear Reference"))) {
            handled = Invoke(ctx, state, "control_points.unbind", action);
        }
        ImGui::SameLine();
        if (!handled && ImGui::SmallButton(LOC("Delete Row"))) {
            handled = Invoke(ctx, state, "control_points.remove", action);
        }
        ImGui::SameLine();
        if (!handled && index > 0 && ImGui::SmallButton(LOC("Up"))) {
            action.Set("toIndex", static_cast<int>(index - 1));
            handled = Invoke(ctx, state, "control_points.reorder", action);
        }
        ImGui::SameLine();
        if (!handled && index + 1 < component.pointBindings.size() && ImGui::SmallButton(LOC("Down"))) {
            action.Set("toIndex", static_cast<int>(index + 1));
            handled = Invoke(ctx, state, "control_points.reorder", action);
        }
        if constexpr (std::is_same_v<Component, scene::WaterComponent>) {
            if (!handled) {
                float width = row.width, depth = row.depth, speed = row.flowSpeed;
                if (IsRiverSurface(component.surfaceShape)
                    && property::InputFloat(LOC("Width (local)"), &width, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                    action.Set("width", width);
                    handled = Invoke(ctx, state, "control_points.set_water_attributes", action);
                }
                if (!handled && property::InputFloat(LOC("Depth (m)"), &depth, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                    action.Set("depth", depth);
                    handled = Invoke(ctx, state, "control_points.set_water_attributes", action);
                }
                if (!handled && property::InputFloat(LOC("Flow speed (m/s)"), &speed, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                    action.Set("flowSpeed", speed);
                    handled = Invoke(ctx, state, "control_points.set_water_attributes", action);
                }
            }
        }
        ImGui::TreePop();
        if (handled) {
            return true;
        }
    }
    if constexpr (std::is_same_v<Component, scene::WaterComponent>) {
        if (IsLakeSurface(component.surfaceShape)) {
            float position[]{state.newPosition.x, state.newPosition.z};
            ImGui::InputFloat2(LOC("New point local XZ"), position);
            state.newPosition = {position[0], component.lakePlaneHeight, position[1]};
        } else {
            property::InputFloat3(LOC("New point local position"), &state.newPosition.x);
        }
    } else {
        property::InputFloat3(LOC("New point local position"), &state.newPosition.x);
    }
    auto add = args;
    add.Set("localPosition", state.newPosition);
    return Button(ctx, state, LOC("Add Point"), "control_points.add", add);
}

bool SameClothMotion(const physics::ClothSettings& first, const physics::ClothSettings& second)
{
    return first.bendCompliance == second.bendCompliance && first.stretchCompliance == second.stretchCompliance
        && first.damping == second.damping && first.windVelocity == second.windVelocity;
}

bool DrawClothMotion(EditorContext& ctx, scene::GameObject& object, const scene::ClothComponent& cloth, PanelState& state)
{
    IdScope scope("clothMotion");
    const auto lifetime = ctx.activeScene->GetComponentLifetime<scene::ClothComponent>(object.GetID());
    if (!state.motionInitialized || state.motionLifetime != lifetime || !SameClothMotion(state.motionBaseline, cloth.settings)) {
        state.motionBaseline = state.motionDraft = cloth.settings;
        state.motionInitialized = true;
        state.motionLifetime = lifetime;
    }
    ImGui::SeparatorText(LOC("Cloth Motion"));
    ImGui::TextWrapped(LOCT("Bending and stretching get softer toward the right, and sway settles faster toward the right. Check it with Play after applying."));
    property::SliderFloat(LOC("Bend Compliance"), &state.motionDraft.bendCompliance, 0.0f, 0.1f, "%.5f", ImGuiSliderFlags_Logarithmic);
    property::SliderFloat(LOC("Stretchability"), &state.motionDraft.stretchCompliance, 0.0f, 0.001f, "%.8f", ImGuiSliderFlags_Logarithmic);
    property::SliderFloat(LOC("Sway damping"), &state.motionDraft.damping, 0.0f, 20.0f, "%.2f");
    property::InputFloat3(LOC("Wind (world m/s)"), &state.motionDraft.windVelocity.x);
    if (ImGui::SmallButton(LOC("Reset Draft to Defaults"))) {
        state.motionDraft = physics::ClothSettings{};
    }
    OpArgs motion;
    motion.Set("node", object.instanceId);
    motion.Set("bendCompliance", state.motionDraft.bendCompliance);
    motion.Set("stretchCompliance", state.motionDraft.stretchCompliance);
    motion.Set("damping", state.motionDraft.damping);
    motion.Set("windVelocity", state.motionDraft.windVelocity);
    ImGui::BeginDisabled(SameClothMotion(state.motionDraft, cloth.settings));
    const bool handled = Button(ctx, state, LOC("Apply Motion"), "cloth.set_motion", motion);
    ImGui::EndDisabled();
    if (handled && state.message.empty()) {
        state.motionBaseline = state.motionDraft = cloth.settings;
    }
    return handled;
}

bool DrawClothAnchors(EditorContext& ctx, scene::GameObject& object, scene::ClothComponent& cloth, PanelState& state)
{
    IdScope scope("cloth");
    ImGui::SeparatorText(LOC("Cloth Pin Targets"));
    ImGui::TextWrapped(LOCT("To pick points on screen, choose \"Edit Pins on Screen\" then \"Place Pin Target\", and click points on the cloth. You can move the pin target with the gizmo."));
    if (Button(ctx, state, ctx.clothPinPainting ? LOC("End On-Screen Pin Editing") : LOC("Edit Pins On Screen"), "cloth.paint_mode", {})) {
        return true;
    }
    ImGui::TextWrapped(LOCT("Specify the particle to pin and use \"Create TargetPoint and Pin\" to create and connect a point. Select a pin target to move it with the gizmo."));
    ImGui::TextWrapped(LOCT("An existing TargetPoint, Bone or ordinary GameObject can also be chosen as a pin target. Not every physics particle of the cloth needs to be a child object."));
    ImGui::TextDisabled(LOCT("Connections: %zu"), cloth.attachments.size());
    for (const auto& row : cloth.attachments) {
        IdScope rowId(row.bindingId ? static_cast<int>(row.bindingId) : row.particle);
        auto* target = row.targetReference.guid.empty() ? ctx.activeScene->GetGameObject(row.target) : ctx.activeScene->FindByGuid(row.targetReference.guid);
        ImGui::Text(LOCT("Particle %d : %s"), row.particle, target ? target->name.c_str()
            : row.targetReference.guid.empty() && !row.target.IsValid() ? LOCT("Not connected") : LOCT("Reference not found"));
        if (row.topologySignature == 0) {
            ImGui::TextDisabled(LOCT("Legacy connection: reconnecting validates the current particle layout."));
        }
        if (ImGui::SmallButton(LOC("Edit Connection"))) {
            state.attachmentId = row.bindingId;
            state.particle = row.particle;
            state.radius = row.maxDistance;
            state.offset = row.localPosition;
            state.target = target ? target->instanceId : row.targetReference.guid;
        }
        ImGui::SameLine();
        if (target) {
            OpArgs select;
            select.Set("target", target->instanceId);
            if (Button(ctx, state, LOC("Select Pin Target"), "control_points.select", select)) {
                return true;
            }
            ImGui::SameLine();
        }
        auto remove = OwnerArgs(object, "cloth");
        remove.Set("id", static_cast<int>(row.bindingId));
        remove.Set("particle", row.particle);
        if (Button(ctx, state, LOC("Disconnect"), "control_points.unbind", remove)) {
            return true;
        }
    }
    property::InputInt(LOC("Particle to connect"), &state.particle);
    property::InputFloat(LOC("Max travel distance (m)"), &state.radius);
    property::InputFloat3(LOC("Pin target local offset"), &state.offset.x);
    auto* selected = state.target.empty() ? nullptr : ctx.activeScene->FindByGuid(state.target);
    if (property::BeginCombo(LOC("Pin target"), selected ? selected->name.c_str() : LOCT("Select a TargetPoint"))) {
        for (auto& point : ctx.activeScene->GameObjects()) {
            IdScope pointId(point.instanceId.c_str());
            if (ImGui::Selectable(point.name.c_str(), point.instanceId == state.target)) {
                state.target = point.instanceId;
            }
        }
        ImGui::EndCombo();
    }
    auto bind = OwnerArgs(object, "cloth");
    bind.Set("particle", state.particle);
    bind.Set("target", state.target);
    if (state.attachmentId != 0) {
        bind.Set("id", static_cast<int>(state.attachmentId));
    }
    bind.Set("localPosition", state.offset);
    bind.Set("maxDistance", state.radius);
    if (Button(ctx, state, LOC("Connect / Reconnect to Pin Target"), "control_points.bind", bind)) {
        return true;
    }
    if (ImGui::SmallButton(LOC("New Connection"))) {
        state.attachmentId = 0;
        state.target.clear();
        state.offset = {};
    }
    property::InputFloat3(LOC("Local position of the pin to create"), &state.newPosition.x);
    auto create = OwnerArgs(object, "cloth");
    create.Set("particle", state.particle);
    create.Set("localPosition", state.offset);
    create.Set("maxDistance", state.radius);
    create.Set("markerPosition", state.newPosition);
    if (state.attachmentId != 0) {
        create.Set("id", static_cast<int>(state.attachmentId));
    }
    return Button(ctx, state, LOC("Create TargetPoint and Pin"), "control_points.create_cloth_anchor", create);
}
} // namespace

bool DrawControlPointInspector(EditorContext& ctx, scene::GameObject& object)
{
    if (!ctx.activeScene) {
        return false;
    }
    static PanelState state;
    const auto generation = ctx.activeScene->GetRenderSceneGeneration();
    if (state.scene != generation || state.owner != object.instanceId) {
        state = {};
        state.scene = generation;
        state.owner = object.instanceId;
    }
    if (object.GetComponent<scene::TargetPointComponent>()) {
        if (!state.message.empty()) {
            ImGui::TextWrapped("%s", LOCT(state.message.c_str()));
        }
        if (DrawMarkerConnections(ctx, object, state)) {
            return true;
        }
    }
    if (DrawTargetPointReferenceInspector(ctx, object)) {
        return true;
    }
    if (DrawAdditionalControlPointInspector(ctx, object)) {
        return true;
    }
    auto* water = object.GetComponent<scene::WaterComponent>();
    auto* spline = object.GetComponent<scene::SplineComponent>();
    auto* cloth = object.GetComponent<scene::ClothComponent>();
    const bool splineWater = water && IsSplineSurface(water->surfaceShape);
    if (!water && !spline && !cloth) {
        return false;
    }
    ImGui::SeparatorText(LOC("Control Points"));
    if (!state.message.empty()) {
        ImGui::TextWrapped("%s", LOCT(state.message.c_str()));
    }
    if (water && !splineWater) {
        ImGui::TextWrapped(LOCT("The shape of a Rectangle water surface is set by its bounds settings. To edit the outline or channel with points, change Water > Surface Shape > Shape to Spline Lake or Spline River."));
    }
    if (!IsControlPointAuthoringAllowed(ctx)) {
        ImGui::TextWrapped(LOCT("Creating, connecting and moving control points is done in edit mode. Wait until Play, restoration and the script build have finished."));
    }
    ImGui::BeginDisabled(!IsControlPointAuthoringAllowed(ctx));
    bool handled = false;
    if (splineWater) {
        const auto snapshot = scene::ResolveWaterControlPoints(*ctx.activeScene, object.GetID(), *water);
        if (snapshot.bakeStale) {
            ImGui::TextColored({1.0f, 0.7f, 0.25f, 1.0f}, LOCT("Points have changed. Update the bake before Play."));
        }
        if (!snapshot.valid) {
            ImGui::TextWrapped(LOCT("Check point connections, the lake height, and positions, widths and depths."));
        }
        handled = DrawPointOwner(ctx, object, *water, "water", state);
        if (!handled && scene::ControlPointTraitsOf(*water).targetObjects
            && IsLakeSurface(water->surfaceShape)) {
            float height = water->lakePlaneHeight;
            if (property::InputFloat(LOC("Lake height"), &height, 0.0f, 0.0f, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                auto args = OwnerArgs(object, "water");
                args.Set("height", height);
                handled = Invoke(ctx, state, "control_points.set_lake_height", args);
            }
        }
    }
    if (!handled && spline) {
        const auto snapshot = scene::ResolveSplinePoints(*ctx.activeScene, object.GetID(), *spline);
        if (snapshot.bakeStale) {
            ImGui::TextColored({1.0f, 0.7f, 0.25f, 1.0f}, LOCT("Points have changed. Update the bake before Play."));
        }
        if (!snapshot.valid) {
            ImGui::TextWrapped(LOCT("Check point connections and Transforms."));
        }
        handled = DrawPointOwner(ctx, object, *spline, "spline", state);
    }
    if (!handled && cloth) {
        handled = DrawClothMotion(ctx, object, *cloth, state);
    }
    if (!handled && cloth) {
        handled = DrawClothAnchors(ctx, object, *cloth, state);
    }
    ImGui::EndDisabled();
    return handled;
}
} // namespace fbzz::editor
