/// @file    TerrainInstanceEditor.cpp
/// @brief   配置済みの個体の選択・ギズモ編集・範囲調整の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-scatter.md
#include "TerrainInstanceEditor.hpp"
#include "TerrainInstancePaint.hpp"
#include "TerrainScatterSection.hpp"
#include "TerrainToolWidgets.hpp"
#include "TerrainInstanceEditing.hpp"
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <ImGuizmo.h>
#include "TerrainAuthoring.hpp"
#include "TerrainHistory.hpp"
#include "TerrainScatter.hpp"
#include "WorldAuthoring.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <imgui.h>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

namespace terrain_instance_editor_math {
bool RayBox(const math::Vector3& origin,const math::Vector3& direction,const math::Vector3& center,const math::Vector3& extents,float& near)
{
    const float p[]{origin.x-center.x,origin.y-center.y,origin.z-center.z},d[]{direction.x,direction.y,direction.z},e[]{extents.x,extents.y,extents.z};
    float low=0,high=near;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 0.0000001f) {
            if (std::abs(p[i]) > e[i]) {
                return false;
            }
            continue;
        }
        float a=(-e[i]-p[i])/d[i],b=(e[i]-p[i])/d[i];
        if(a>b) {
            std::swap(a,b);
        }
        low=std::max(low,a);
        high=std::min(high,b);
        if (low > high) {
            return false;
        }
    }
    near=low;
    return true;
}
bool ValidScale(const math::Vector3& p)
{
    return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z)&&std::abs(p.x)>=0.00001f&&std::abs(p.y)>=0.00001f&&std::abs(p.z)>=0.00001f;
}
} // namespace terrain_instance_editor_math

TerrainInstanceEditor::TerrainInstanceEditor(TerrainToolState& state, TerrainInstancePaint& paint, TerrainScatterSection& scatter)
    : m_state(state)
    , m_paint(paint)
    , m_scatter(scatter)
{
}

bool TerrainInstanceEditor::IsSelectable(EditorContext& context, const std::string& ownerId, std::uint32_t id) const
{
    auto* owner = context.activeScene ? context.activeScene->FindByGuid(ownerId) : nullptr;
    const auto* component = owner ? owner->GetComponent<scene::InstancedMeshComponent>() : nullptr;
    const auto snapshot = component ? component->Snapshot() : nullptr;
    if (!snapshot) {
        return false;
    }
    return std::any_of(snapshot->placements.begin(), snapshot->placements.end(), [&](const auto& p) { return p.active && p.id == id; });
}

void TerrainInstanceEditor::BeginSelection(EditorContext& context, const std::string& ownerId, std::uint32_t id)
{
    auto* owner = context.activeScene->FindByGuid(ownerId);
    m_instanceOwner = ownerId;
    m_instanceId = id;
    m_instanceRevision = 0;
    m_instanceDragging = false;
    m_instanceLifetime = context.activeScene->GetComponentLifetime<scene::InstancedMeshComponent>(owner->GetID());

    // 個体の選択は配置ブラシの "Select object" モードとして扱うため、ツールをそのモードで有効にする。
    m_state.active = true;
    m_state.mode = TerrainToolMode::Paint;
    m_state.paintTarget = TerrainPaintTarget::Instances;
    m_paint.m_instanceMode = 1;
    m_editScope = 3;
    RefreshSelection(context);
    PublishPreview(context);
}

void TerrainInstanceEditor::ClearSelection()
{
    m_instanceOwner.clear();
    m_instanceId = 0;
    m_instanceDragging = false;
}

void TerrainInstanceEditor::RefreshSelection(EditorContext& context)
{
    auto* owner=context.activeScene?context.activeScene->FindByGuid(m_instanceOwner):nullptr;
    const auto* component=owner?owner->GetComponent<scene::InstancedMeshComponent>():nullptr;
    const auto snapshot=component?component->Snapshot():nullptr;
    // 配置を編集できる所有者を確認してから、点を選択したときと同じコンポーネントか照合する。
    const bool hasEditablePlacement = owner && owner->activeInHierarchy() && component && component->m_enabled
        && snapshot && terrain_instance_editor_math::ValidScale(owner->transform.worldScale);
    if (!hasEditablePlacement
        || context.activeScene->GetComponentLifetime<scene::InstancedMeshComponent>(owner->GetID()) != m_instanceLifetime) {
        m_instanceOwner.clear();
        m_instanceId=0;
        m_paint.m_paintPreviewInputs.clear();
        return;
    }
    if(snapshot->revision==m_instanceRevision) {
        return;
    }
    const auto found = std::find_if(snapshot->placements.begin(), snapshot->placements.end(), [&](const auto& p) { return p.id == m_instanceId && p.active; });
    if(found==snapshot->placements.end()) {
        m_instanceOwner.clear();
        m_instanceId=0;
        m_paint.m_paintPreviewInputs.clear();
        return;
    }
    if(m_instanceDragging) {
        m_instanceDragging=false;
        m_scatter.Status()=LOCT("Placement changed; the pending transform was cancelled.");
    }
    m_instanceDraft=m_instanceOriginal=*found;
    m_instanceRevision=snapshot->revision;
}

void TerrainInstanceEditor::PublishPreview(EditorContext& context)
{
    m_paint.m_paintPreviewInputs.clear();
    auto* owner=context.activeScene?context.activeScene->FindByGuid(m_instanceOwner):nullptr;
    const auto* component=owner?owner->GetComponent<scene::InstancedMeshComponent>():nullptr;
    if(!component||!m_instanceId) {
        return;
    }
    const auto finite = [](const math::Vector3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
    if(!finite(m_instanceDraft.position)||!finite(m_instanceDraft.eulerRadians)||!finite(m_instanceDraft.scale)
        ||std::abs(m_instanceDraft.scale.x)<0.00001f||std::abs(m_instanceDraft.scale.y)<0.00001f||std::abs(m_instanceDraft.scale.z)<0.00001f) {
        return;
    }
    const bool changed=m_instanceDraft.position!=m_instanceOriginal.position||m_instanceDraft.eulerRadians!=m_instanceOriginal.eulerRadians||m_instanceDraft.scale!=m_instanceOriginal.scale;
    auto data=std::make_shared<renderer::InstanceSetData>();
    data->placements.push_back(m_instanceDraft);
    m_paint.m_paintPreviewInputs.push_back({component->m_instanceSetRef.path,data,owner->transform.GetWorldMatrix(),0x7fffffffffffffffull,!changed,true});
    m_paint.m_paintPreviewGeneration=context.activeScene->GetRenderSceneGeneration();
}

void TerrainInstanceEditor::ApplyAdjustment(EditorContext& context,const std::string& action)
{
    if(m_state.targetTerrainId.empty()) {
        m_scatter.Status()=LOCT("Choose a terrain first.");
        return;
    }
    OpArgs args;
    args.Set("terrain",m_state.targetTerrainId);
    args.Set("action",action);
    auto sources=OpData::MakeArray();
    for(const auto& source:m_paint.m_paintPalette) {
        sources.Push(OpData(source.reference));
    }
    args.Set("sources",std::move(sources));
    const bool single=m_editScope==3||action=="transform";
    if(single){
        if(m_instanceOwner.empty()||!m_instanceId) {
            m_scatter.Status()=LOCT("Select an object in the viewport first.");
            return;
        }
        args.Set("owner",m_instanceOwner);
        args.Set("instanceId",static_cast<int>(m_instanceId));
        args.Set("expectedRevision",std::to_string(m_instanceRevision));
    }else if(m_editScope!=2){
        const auto points=m_editScope==1?std::span<const math::Vector3>(m_paint.m_paintArea):std::span<const math::Vector3>(&m_paint.m_paintPreviewCenter,1);
        if((m_editScope==1&&points.size()<3)||(m_editScope==0&&m_paint.m_paintPreviewTerrainId!=m_state.targetTerrainId)) {
            m_scatter.Status()=LOCT("Mark an area or point the brush at the terrain first.");
            return;
        }
        auto stroke=OpData::MakeArray();
        for(const auto& p:points) {
            stroke.Push(OpData(p));
        }
        args.Set("stroke",std::move(stroke));
        args.Set("brushRadius",m_state.brush.radius);
        args.Set("polygon",m_editScope==1);
    }
    args.Set("keep",m_editKeep);
    args.Set("scaleFactor",m_editScale);
    args.Set("heightFactor",m_editHeight);
    args.Set("seed",m_scatter.Params().seed);
    if(action=="replace"){
        if(m_paint.m_paintPalette.empty()) {
            m_scatter.Status()=LOCT("Choose the replacement asset first.");
            return;
        }
        args.Set("replacement",m_paint.m_paintPalette.front().reference);
    }
    if(action=="transform") {
        args.Set("position",OpData(m_instanceDraft.position));
        args.Set("rotation",OpData(m_instanceDraft.eulerRadians));
        args.Set("scale",OpData(m_instanceDraft.scale));
    }
    const auto result=InvokeOperator(context,"terrain.edit_instances",args);
    m_scatter.Status() = TerrainToolOpStatus(result);
    m_paint.m_nextPaintPreviewTime=0;
    if(result.ok) {
        m_instanceRevision=0;
        RefreshSelection(context);
        PublishPreview(context);
    }
}

void TerrainInstanceEditor::DrawSelectionControls(EditorContext& context)
{
    RefreshSelection(context);
    widgets::TextWrapped("%s", LOCT("Click a tree, grass clump or stone. The selected palette filters picking. W / E / R: move / rotate / scale."));
    if(m_instanceOwner.empty()) {
        return;
    }
    ImGui::Text(LOCT("Selected object ID: %u"),m_instanceId);
    ImGui::DragFloat3(LOC("Position [local m]"),&m_instanceDraft.position.x,0.05f);
    math::Vector3 angles{math::ToDeg(m_instanceDraft.eulerRadians.x),math::ToDeg(m_instanceDraft.eulerRadians.y),math::ToDeg(m_instanceDraft.eulerRadians.z)};
    if(ImGui::DragFloat3(LOC("Rotation [deg]"),&angles.x,0.5f)) {
        m_instanceDraft.eulerRadians={math::ToRad(angles.x),math::ToRad(angles.y),math::ToRad(angles.z)};
    }
    ImGui::DragFloat3(LOC("Scale"),&m_instanceDraft.scale.x,0.01f);
    if(ImGui::Button(LOC("Apply Transform"))) {
        ApplyAdjustment(context,"transform");
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Reset Preview"))) {
        m_instanceDraft = m_instanceOriginal;
    }
    if(ImGui::Button(LOC("Delete Object"))) {
        const float previous=m_editKeep;
        m_editKeep=0;
        ApplyAdjustment(context,"thin");
        m_editKeep=previous;
    }
    const char* gizmos[]{"Move","Rotate","Scale"};
    for (int i = 0; i < 3; ++i) {
        if (i) {
            ImGui::SameLine();
        }
        if (ImGui::RadioButton(LOC(gizmos[i]), m_instanceGizmo == i)) {
            m_instanceGizmo = i;
        }
    }
    PublishPreview(context);
    if(m_paint.m_paintPalette.empty()) {
        DrawAdjustments(context);
    }
}

void TerrainInstanceEditor::DrawAdjustments(EditorContext& context)
{
    if(!ImGui::CollapsingHeader(LOC("Adjust existing objects"))) {
        return;
    }
    const char* scopes[]{"Last brush position","Outlined area","Whole terrain","Selected object"};
    widgets::ItemCombo(LOC("Edit scope"),&m_editScope,scopes,4);
    if(m_editScope!=3) {
        widgets::TextWrapped("%s", LOCT("Applies to the selected palette within this scope. Whole terrain includes all its matching objects."));
    }
    ImGui::BeginDisabled((m_editScope!=3&&m_paint.m_paintPalette.empty())||m_state.targetTerrainId.empty());
    if(ImGui::Button(LOC("Reground Objects"))) {
        ApplyAdjustment(context,"reground");
    }
    ImGui::SetItemTooltip("%s", LOCT("Fits roots to edited ground. IDs and size stay fixed; asset rules control slope alignment."));
    float percent=m_editKeep*100;
    if(ImGui::SliderFloat(LOC("Keep density"),&percent,0,100,"%.0f%%",ImGuiSliderFlags_AlwaysClamp)) {
        m_editKeep=percent/100;
    }
    if(ImGui::Button(LOC("Thin Objects"))) {
        ApplyAdjustment(context,"thin");
    }
    ImGui::DragFloat(LOC("Size multiplier"),&m_editScale,0.01f,0.01f,100,"%.2f",ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloat(LOC("Height multiplier"),&m_editHeight,0.01f,0.01f,100,"%.2f",ImGuiSliderFlags_AlwaysClamp);
    if(ImGui::Button(LOC("Resize Objects"))) {
        ApplyAdjustment(context,"scale");
    }
    ImGui::BeginDisabled(m_paint.m_paintPalette.empty());
    if(ImGui::Button(LOC("Replace With First Palette Asset"))) {
        ApplyAdjustment(context,"replace");
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
}

void TerrainInstanceEditor::UpdateSelection(EditorContext& context,const renderer::Camera& camera,const ImVec2& origin,const ImVec2& size,bool hovered)
{
    using namespace terrain_instance_editor_math;
    scene::FlushWorldTransforms(*context.activeScene);
    RefreshSelection(context);
    if(hovered&&!ImGui::GetIO().WantTextInput&&!ImGui::IsMouseDown(ImGuiMouseButton_Right)){
        if(ImGui::IsKeyPressed(ImGuiKey_W)) {
            m_instanceGizmo=0;
        }
        if(ImGui::IsKeyPressed(ImGuiKey_E)) {
            m_instanceGizmo=1;
        }
        if(ImGui::IsKeyPressed(ImGuiKey_R)) {
            m_instanceGizmo=2;
        }
    }
    bool over=false;
    if(auto* owner=context.activeScene->FindByGuid(m_instanceOwner)){
        ImGuizmo::PushID(this);
        const bool other=ImGuizmo::IsUsingAny()&&!ImGuizmo::IsUsing();
        if(!other){
            auto view=math::Matrix4::Transpose(camera.GetViewMatrix()),projection=math::Matrix4::Transpose(camera.GetProjectionMatrix());
            auto matrix=math::Matrix4::Transpose(owner->transform.GetWorldMatrix()*math::Matrix4::TRS(m_instanceDraft.position,math::Quaternion::FromEuler(m_instanceDraft.eulerRadians),m_instanceDraft.scale));
            ImGuizmo::SetDrawlist();
            ImGuizmo::SetOrthographic(IsOrthographicProjection(camera.m_projection));
            ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);
            const ImGuizmo::OPERATION ops[]{ImGuizmo::TRANSLATE,ImGuizmo::ROTATE,ImGuizmo::SCALE};
            ImGuizmo::Manipulate(&view.m[0][0],&projection.m[0][0],ops[m_instanceGizmo],m_instanceGizmo==0?ImGuizmo::WORLD:ImGuizmo::LOCAL,&matrix.m[0][0]);
            over=ImGuizmo::IsOver();
            const bool usingGizmo=ImGuizmo::IsUsing();
            if (usingGizmo) {
                auto candidate = m_instanceDraft;
                const auto local = math::Matrix4::Inverse(owner->transform.GetWorldMatrix()) * math::Matrix4::Transpose(matrix);
                if (DecomposeTerrainPlacement(local, candidate)) {
                    m_instanceDraft = candidate;
                }
            }
            if (m_instanceDragging && !usingGizmo) {
                m_instanceDragging = false;
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                    ApplyAdjustment(context, "transform");
                } else {
                    m_instanceDraft = m_instanceOriginal;
                }
            }
            m_instanceDragging=usingGizmo;
        }ImGuizmo::PopID();
    }
    if(hovered&&!over&&!m_instanceDragging&&!ImGui::GetIO().KeyAlt&&ImGui::IsMouseClicked(ImGuiMouseButton_Left)&&context.resources){
        const auto mouse = ImGui::GetMousePos();
        const auto ray = camera.MakeScreenRay({mouse.x - origin.x, mouse.y - origin.y}, {size.x, size.y});
        float nearest=std::numeric_limits<float>::max();
        std::string picked;
        uint32_t pickedId=0;
        for(auto id:context.activeScene->GetEntities<scene::InstancedMeshComponent>()){
            auto* owner=context.activeScene->GetGameObject(id);
            const auto* component=context.activeScene->GetComponent<scene::InstancedMeshComponent>(id);
            if(!owner||!owner->activeInHierarchy()||!component||!component->m_enabled) {
                continue;
            }
            const auto* definition=asset::ResolveMeshInstanceDefinition(component->m_instanceSetRef.path);
            const auto snapshot=component->Snapshot();
            if(!definition||!snapshot) {
                continue;
            }
            const auto file=asset::AssetManager::ResolveAssetPath(component->m_instanceSetRef.path);
            const auto* stored=asset::ClassifyAssetPath(file) == asset::AssetKind::MeshInstances?asset::AssetManager::Get(asset::AssetManager::Load<asset::MeshInstancesAsset>(file)):nullptr;
            bool eligible=m_paint.m_paintPalette.empty();
            for(const auto& source:m_paint.m_paintPalette){
                if(stored&&!stored->terrainPaintRef.empty()){
                    const auto sourcePath=asset::AssetManager::ResolveAssetPath(source.reference),storedPath=asset::AssetManager::ResolveAssetPath(stored->terrainPaintRef);
                    eligible=eligible||(!sourcePath.empty()&&!storedPath.empty()&&util::path_util::SamePathText(sourcePath,storedPath));
                    continue;
                }
                const auto* candidate=asset::ResolveMeshInstanceDefinition(source.reference);
                if(!candidate) {
                    continue;
                }
                eligible = eligible || std::all_of(definition->Parts().begin(), definition->Parts().end(), [&](const auto& p) { return std::any_of(candidate->Parts().begin(), candidate->Parts().end(), [&](const auto& q) { return p.meshPath == q.meshPath && p.materialPath == q.materialPath; }); });
            }if(!eligible) {
                continue;
            }
            math::Vector3 low{INFINITY,INFINITY,INFINITY},high{-INFINITY,-INFINITY,-INFINITY};
            for(const auto& part:definition->Parts())if(part.lod==0)if(const auto* mesh=scene::ResolveMeshPath(part.meshPath,*context.resources)){
                auto extents=mesh->boundsExtents;
                if(extents.LengthSq()<0.000001f) {
                    extents={mesh->boundsRadius,mesh->boundsRadius,mesh->boundsRadius};
                }
                low.x=std::min(low.x,mesh->boundsCenter.x-extents.x);
                low.y=std::min(low.y,mesh->boundsCenter.y-extents.y);
                low.z=std::min(low.z,mesh->boundsCenter.z-extents.z);
                high.x=std::max(high.x,mesh->boundsCenter.x+extents.x);
                high.y=std::max(high.y,mesh->boundsCenter.y+extents.y);
                high.z=std::max(high.z,mesh->boundsCenter.z+extents.z);
            }if(!std::isfinite(low.x)) {
                continue;
            }
            if(!ValidScale(owner->transform.worldScale)) {
                continue;
            }
            const auto inverse=math::Matrix4::Inverse(owner->transform.GetWorldMatrix());
            const auto o=inverse*math::Vector4{ray.origin,1},d=inverse*math::Vector4{ray.direction,0};
            for(const auto& placement:snapshot->placements){if(!placement.active||!ValidScale(placement.scale))continue;const auto rotation=math::Quaternion::FromEuler(placement.eulerRadians).Inverse();
                auto a=rotation*(math::Vector3{o.x,o.y,o.z}-placement.position),b=rotation*math::Vector3{d.x,d.y,d.z};
                a={a.x/placement.scale.x,a.y/placement.scale.y,a.z/placement.scale.z};
                b={b.x/placement.scale.x,b.y/placement.scale.y,b.z/placement.scale.z};
                float distance=nearest;
                if(RayBox(a,b,(low+high)*0.5f,(high-low)*0.5f,distance)&&distance<nearest) {
                    nearest=distance;
                    picked=owner->instanceId;
                    pickedId=placement.id;
                }
            }
        }
        m_instanceOwner=picked;
        m_instanceId=pickedId;
        m_instanceRevision=0;
        if(auto* owner=context.activeScene->FindByGuid(picked)) {
            m_instanceLifetime=context.activeScene->GetComponentLifetime<scene::InstancedMeshComponent>(owner->GetID());
        }
        RefreshSelection(context);
    }
    PublishPreview(context);
}

} // namespace fbzz::editor
