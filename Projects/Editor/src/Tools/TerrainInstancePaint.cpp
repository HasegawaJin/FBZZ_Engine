/// @file    TerrainInstancePaint.cpp
/// @brief   配置ブラシのパレット・Mix・ライブプレビュー・ドラッグ・範囲指定・診断表示の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-scatter.md
#include "TerrainInstancePaint.hpp"
#include "TerrainInstanceEditor.hpp"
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

namespace terrain_instance_paint_draw {
ImVec2 Project(const renderer::Camera& camera,const ImVec2& origin,const ImVec2& size,const math::Vector3& point)
{
    const auto clip=camera.GetViewProjection()*math::Vector4{point,1};
    if(clip.w<=0.00001f) {
        return {-100000,-100000};
    }
    return {origin.x+(clip.x/clip.w+1)*0.5f*size.x,origin.y+(1-clip.y/clip.w)*0.5f*size.y};
}
ImU32 Color(TerrainPaintReason reason)
{
    switch(reason){
    case TerrainPaintReason::WATER:
        return IM_COL32(99, 169, 223, 210);
    case TerrainPaintReason::PATH:
        return IM_COL32(223, 185, 101, 210);
    case TerrainPaintReason::SLOPE:
        return IM_COL32(218, 125, 109, 210);
    case TerrainPaintReason::SPACING:
    case TerrainPaintReason::OCCUPIED:
        return IM_COL32(190, 151, 213, 210);
    default:
        return IM_COL32(179, 185, 189, 180);
    }
}
} // namespace terrain_instance_paint_draw

TerrainInstancePaint::TerrainInstancePaint(TerrainToolState& state, TerrainScatterSection& scatter)
    : m_state(state)
    , m_scatter(scatter)
    , m_editor(std::make_unique<TerrainInstanceEditor>(state, *this, scatter))
{
}

TerrainInstancePaint::~TerrainInstancePaint() = default;

TerrainInstanceEditor& TerrainInstancePaint::Editor()
{
    return *m_editor;
}

bool TerrainInstancePaint::ConsumeFocusRequest()
{
    const bool requested = m_focusPaintPalette;
    m_focusPaintPalette = false;
    return requested;
}

void TerrainInstancePaint::Deactivate()
{
    m_scatterStroke.clear();
    m_paintPreviewTerrainId.clear();
}

void TerrainInstancePaint::ResetForScene()
{
    m_scatterStroke.clear();
    m_paintPreviewTerrainId.clear();
    m_paintArea.clear();
    m_editor->ClearSelection();
}

bool TerrainInstancePaint::UpdateBrush(EditorContext& context, const renderer::Camera& camera, const ImVec2& origin,
    const ImVec2& size, bool pressed, bool held, bool hovered)
{
    // 範囲指定は点を足すだけで、ブラシ円は出さない。
    if (m_instanceMode == 2) {
        UpdateArea(context, camera, origin, size, pressed, hovered);
        UpdatePreview(context, hovered);
        DrawDiagnostics(camera, origin, size);
        return false;
    }
    UpdateStroke(context, pressed, held);
    UpdatePreview(context, hovered);
    DrawDiagnostics(camera, origin, size);
    const bool overTarget = m_state.hitTerrain && m_state.hitTerrain->instanceId == m_state.targetTerrainId;
    return !m_paintPalette.empty() && overTarget;
}

TerrainBrushRing TerrainInstancePaint::MakeBrushRing(bool ctrlHeld) const
{
    // ドラッグ中は開始時に決めた Add / Erase と半径を使い、ドラッグ前は Ctrl で一時的に反転する。
    const bool erase = m_scatterStroke.empty() ? (m_scatterErase != ctrlHeld) : m_scatterStrokeErase;
    const float radius = !m_scatterStroke.empty() ? m_scatterStrokeRadius : m_state.brush.radius;
    char label[48];
    std::snprintf(label, sizeof(label), "%s  /  %.1f m", erase ? "Erase" : "Add", radius);

    TerrainBrushRing ring;
    ring.terrain = m_state.hitTerrain;
    ring.centerWorld = m_state.hitPoint;
    ring.radius = radius;
    ring.compensateScale = true;
    ring.color = erase ? IM_COL32(255, 112, 105, 245) : IM_COL32(136, 232, 145, 245);
    ring.label = label;
    return ring;
}

void TerrainInstancePaint::SetPalette(std::vector<std::string> sources, bool focusWindow)
{
    std::vector<PaintSource> palette;
    for (auto& reference : sources) {
        const auto guid = asset::AssetDatabase::GuidFromRef(reference);
        const auto previous = std::find_if(m_paintPalette.begin(), m_paintPalette.end(), [&](const PaintSource& source) {
            return asset::AssetDatabase::GuidFromRef(source.reference) == guid;
        });
        palette.push_back({std::move(reference), previous == m_paintPalette.end() ? 100.0f : previous->weight});
    }
    m_paintPalette = std::move(palette);
    m_nextPaintPreviewTime = 0.0;
    m_paintPreview.clear();
    m_paintPreviewInputs.clear();
    m_paintPreviewTotal = 0;
    m_paintDiagnostics={};
    m_paintPreviewError.clear();
    m_focusPaintPalette = focusWindow;
    m_scatterStroke.clear();
    m_scatter.Status().clear();
    m_scatterErase = false;
    m_state.paintTarget = TerrainPaintTarget::Instances;
    m_state.mode = TerrainToolMode::Paint;
    m_state.active = true;
}

void TerrainInstancePaint::OpenAssetCreation(const std::string& directory)
{
    m_state.active = true;
    m_state.mode = TerrainToolMode::Paint;
    m_state.paintTarget = TerrainPaintTarget::Instances;
    m_paintLibrary.OpenCreate(directory);
    m_focusPaintPalette = true;
}

void TerrainInstancePaint::DrawAssetInspector(EditorContext& context, const std::string& path)
{
    m_paintLibrary.DrawInspector(context, path);
}

std::span<const scene::RenderInstancePreview> TerrainInstancePaint::PreviewInputs(const scene::Scene& scene) const
{
    if (!m_state.active || m_state.mode != TerrainToolMode::Paint || m_state.paintTarget != TerrainPaintTarget::Instances || (!m_showPaintPreview&&m_instanceMode!=1)
        || m_paintPreviewGeneration != scene.GetRenderSceneGeneration()) {
        return {};
    }
    return m_paintPreviewInputs;
}

TerrainPaintMix TerrainInstancePaint::CaptureMix(const std::string& name) const
{
    TerrainPaintMix mix;
    mix.name = name;
    mix.radius = m_state.brush.radius;
    mix.avoidWater = m_paintAvoidWater;
    mix.excludedLayer = m_paintExcludedLayer;
    mix.avoidPaths = m_paintAvoidPaths;
    mix.excludedMaterials=m_paintExcludedMaterials;
    mix.feather=m_paintFeather;
    for (const auto& source : m_paintPalette) {
        mix.sources.push_back({source.reference, source.weight});
    }
    m_scatter.ExportTo(mix.settings);
    mix.settings.minimumDistance = m_paintMinimumDistance;
    return mix;
}

void TerrainInstancePaint::ApplyMix(const TerrainPaintMix& mix)
{
    std::vector<std::string> sources;
    for (const auto& source : mix.sources) {
        sources.push_back(source.reference);
    }
    SetPalette(std::move(sources), false);
    for (size_t i = 0; i < m_paintPalette.size(); ++i) {
        m_paintPalette[i].weight = mix.sources[i].weight;
    }
    m_paintMixName = mix.name;
    m_state.brush.radius = mix.radius;
    m_paintAvoidWater = mix.avoidWater;
    m_paintExcludedLayer = mix.excludedLayer;
    m_paintAvoidPaths = mix.avoidPaths;
    m_paintExcludedMaterials=mix.excludedMaterials;
    m_paintFeather=mix.feather;
    m_scatter.ImportFrom(mix.settings);
    m_paintMinimumDistance = mix.settings.minimumDistance;
    m_nextPaintPreviewTime = 0.0;
}

void TerrainInstancePaint::UpdateStroke(EditorContext& context, bool pressed, bool held)
{
    auto& scene = *context.activeScene;
    const bool overTerrain = m_state.hitTerrain && m_state.hitTerrain->instanceId == m_state.targetTerrainId;
    if (pressed && overTerrain && !m_paintPalette.empty()) {
        m_scatterStroke = {m_state.hitPoint};
        m_scatterStrokeTerrainId = m_state.targetTerrainId;
        m_scatterTerrainLifetime = scene.GetComponentLifetime<scene::TerrainComponent>(m_state.hitTerrain->GetID());
        m_scatterStrokeRadius = m_state.brush.radius;
        m_scatterStrokeErase = m_scatterErase != ImGui::GetIO().KeyCtrl;
        m_scatterStrokeContinuous = true;
    }
    if (m_scatterStroke.empty()) {
        return;
    }
    const auto* terrain = scene.FindByGuid(m_scatterStrokeTerrainId);
    if (!terrain || m_scatterStrokeTerrainId != m_state.targetTerrainId
        || scene.GetComponentLifetime<scene::TerrainComponent>(terrain->GetID()) != m_scatterTerrainLifetime) {
        m_scatterStroke.clear();
        return;
    }
    if (held) {
        if (overTerrain) {
            const auto last = m_scatterStroke.back();
            const auto delta = m_state.hitPoint - last;
            const float distance = delta.Length();
            const float spacing = m_scatterStrokeRadius * 0.5f;
            const float steps = m_scatterStrokeContinuous ? std::floor(distance / spacing) : 1.0f;
            if (steps > static_cast<float>(TERRAIN_SCATTER_STROKE_LIMIT - m_scatterStroke.size())) {
                m_scatter.Status() = LOCT("Error: Stroke is too long. Use a shorter drag or a larger brush.");
                m_scatterStroke.clear();
                return;
            }
            for (int i = 1; i <= static_cast<int>(steps); ++i) {
                m_scatterStroke.push_back(m_scatterStrokeContinuous ? last + delta * (static_cast<float>(i) * spacing / distance) : m_state.hitPoint);
            }
        }
        m_scatterStrokeContinuous = overTerrain;
        return;
    }
    auto args = StrokeArguments(m_scatterStrokeTerrainId, m_scatterStroke, m_scatterStrokeRadius, m_scatterStrokeErase);
    m_scatterStroke.clear();
    m_scatter.Status() = TerrainToolOpStatus(InvokeOperator(context, "terrain.paint_instances", args));
    m_nextPaintPreviewTime = 0.0;
}

OpArgs TerrainInstancePaint::StrokeArguments(const std::string& terrainId,
    std::span<const math::Vector3> centers, float radius, bool erase) const
{
    auto args = m_scatter.MakeArguments(terrainId, {});
    auto sources = OpData::MakeArray();
    auto weights = OpData::MakeArray();
    for (const auto& source : m_paintPalette) {
        sources.Push(OpData(source.reference));
        weights.Push(OpData(source.weight));
    }
    args.Set("sources", std::move(sources));
    args.Set("weights", std::move(weights));
    if (std::any_of(m_paintPalette.begin(), m_paintPalette.end(), [](const PaintSource& source) {
        return IsTerrainPaintReference(source.reference);
    })) {
        args.Set("minSlope", 0.0f);
        args.Set("maxSlope", 90.0f);
    }
    auto stroke = OpData::MakeArray();
    for (const auto& point : centers) {
        stroke.Push(OpData(point));
    }
    args.Set("stroke", std::move(stroke));
    args.Set("brushRadius", radius);
    args.Set("erase", erase);
    args.Set("avoidWater", m_paintAvoidWater);
    args.Set("avoidPaths", m_paintAvoidPaths);
    args.Set("excludedLayer", m_paintExcludedLayer);
    args.Set("minimumDistance", m_paintMinimumDistance);
    args.Set("feather",m_paintFeather);
    args.Set("polygon",m_instanceMode==2);
    auto excluded=OpData::MakeArray();
    for(const auto& ref:m_paintExcludedMaterials) {
        excluded.Push(OpData(ref));
    }
    args.Set("excludedMaterials",std::move(excluded));
    return args;
}

void TerrainInstancePaint::UpdatePreview(EditorContext& context, bool viewportHovered)
{
    const bool dragging = !m_scatterStroke.empty();
    const bool erase = dragging ? m_scatterStrokeErase : (m_scatterErase != ImGui::GetIO().KeyCtrl);
    if (viewportHovered) {
        if (m_state.hitTerrain && m_state.hitTerrain->instanceId == m_state.targetTerrainId) {
            m_paintPreviewTerrainId = m_state.targetTerrainId;
            m_paintPreviewCenter = m_state.hitPoint;
        } else {
            m_paintPreviewTerrainId.clear();
        }
    }
    if(m_instanceMode==2&&m_paintArea.size()>=3) {
        m_paintPreviewTerrainId=m_state.targetTerrainId;
    }
    if (!m_showPaintPreview || m_paintPalette.empty() || m_paintPreviewTerrainId.empty()
        || m_paintPreviewTerrainId != m_state.targetTerrainId || (m_instanceMode==2&&m_paintArea.size()<3)) {
        m_paintPreview.clear();
        m_paintPreviewInputs.clear();
        m_paintPreviewTotal = 0;
        m_paintDiagnostics={};
        m_paintPreviewError.clear();
        m_nextPaintPreviewTime = 0.0;
        return;
    }
    const double now = ImGui::GetTime();
    if (now < m_nextPaintPreviewTime) {
        return;
    }
    // シーン側の占有格子の照会は描画フレームごとに繰り返さない。
    m_nextPaintPreviewTime = now + 0.1;
    const auto centers = m_instanceMode==2 ? std::span<const math::Vector3>(m_paintArea) : dragging ? std::span<const math::Vector3>(m_scatterStroke)
        : std::span<const math::Vector3>(&m_paintPreviewCenter, 1);
    const auto args = StrokeArguments(m_paintPreviewTerrainId, centers,
        dragging ? m_scatterStrokeRadius : m_state.brush.radius, erase);
    (void)BuildTerrainPaintPreview(context, args, m_paintPreview, m_paintPreviewTotal, m_paintPreviewError, &m_paintDiagnostics);
    m_paintPreviewInputs.clear();
    m_paintPreviewGeneration = context.activeScene->GetRenderSceneGeneration();
    std::vector<std::shared_ptr<renderer::InstanceSetData>> data;
    for (const auto& point : m_paintPreview) {
        size_t group = 0;
        for (; group < m_paintPreviewInputs.size(); ++group)
            if (m_paintPreviewInputs[group].definition == point.definition
                && std::memcmp(&m_paintPreviewInputs[group].world, &point.world, sizeof(point.world)) == 0) {
                break;
            }
        if (group == m_paintPreviewInputs.size()) {
            data.push_back(std::make_shared<renderer::InstanceSetData>());
            m_paintPreviewInputs.push_back({point.definition, data.back(), point.world, group + 1, erase});
        }
        auto placement = point.placement;
        placement.id = static_cast<uint32_t>(data[group]->placements.size() + 1);
        data[group]->placements.push_back(placement);
    }
}

void TerrainInstancePaint::UpdateArea(EditorContext& context,const renderer::Camera& camera,const ImVec2& origin,const ImVec2& size,bool pressed,bool hovered)
{
    if(pressed&&m_state.hitTerrain&&m_state.hitTerrain->instanceId==m_state.targetTerrainId&&m_paintArea.size()<TERRAIN_SCATTER_STROKE_LIMIT) {
        m_paintArea.push_back(m_state.hitPoint);
        m_paintPreviewTerrainId=m_state.targetTerrainId;
        m_nextPaintPreviewTime=0;
    }
    const bool keyboard=hovered&&!ImGui::GetIO().WantTextInput;
    if(keyboard&&ImGui::IsKeyPressed(ImGuiKey_Backspace)&&!m_paintArea.empty()) {
        m_paintArea.pop_back();
        m_nextPaintPreviewTime=0;
    }
    if(keyboard&&ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        m_paintArea.clear();
        m_nextPaintPreviewTime=0;
    }
    if(keyboard&&ImGui::IsKeyPressed(ImGuiKey_Enter)&&m_paintArea.size()>=3&&!m_paintPalette.empty()){
        const auto result=InvokeOperator(context,"terrain.paint_instances",StrokeArguments(m_state.targetTerrainId,m_paintArea,m_state.brush.radius,m_scatterErase!=ImGui::GetIO().KeyCtrl));
        m_scatter.Status() = TerrainToolOpStatus(result);
        m_nextPaintPreviewTime=0;
    }
    auto* draw = ImGui::GetForegroundDrawList();
    draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
    for(size_t i=0;i<m_paintArea.size();++i){const auto a=terrain_instance_paint_draw::Project(camera,origin,size,m_paintArea[i]);draw->AddCircleFilled(a,4,IM_COL32(99,181,138,255));
        if(m_paintArea.size()>1) {
            const auto b=terrain_instance_paint_draw::Project(camera,origin,size,m_paintArea[(i+1)%m_paintArea.size()]);
            draw->AddLine(a,b,IM_COL32(99,181,138,220),2);
        }}
    draw->PopClipRect();
}

void TerrainInstancePaint::DrawDiagnostics(const renderer::Camera& camera,const ImVec2& origin,const ImVec2& size) const
{
    if(!m_paintShowDiagnostics||!m_showPaintPreview) {
        return;
    }
    auto* draw = ImGui::GetForegroundDrawList();
    draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
    for(const auto& point:m_paintDiagnostics.points){
        const auto screen=terrain_instance_paint_draw::Project(camera,origin,size,point.position+math::Vector3{0,0.05f,0});
        const auto color=terrain_instance_paint_draw::Color(point.reason);
        draw->AddLine({screen.x-3,screen.y-3},{screen.x+3,screen.y+3},color,1.5f);
        draw->AddLine({screen.x-3,screen.y+3},{screen.x+3,screen.y-3},color,1.5f);
    }draw->PopClipRect();
}

void TerrainInstancePaint::DrawDiagnosticSummary() const
{
    if(!m_paintShowDiagnostics||m_instanceMode==1) {
        return;
    }
    for(size_t i=1;i<static_cast<size_t>(TerrainPaintReason::COUNT);++i)if(m_paintDiagnostics.counts[i])
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(terrain_instance_paint_draw::Color(static_cast<TerrainPaintReason>(i))),"%s: %zu",TerrainPaintReasonLabel(static_cast<TerrainPaintReason>(i)),m_paintDiagnostics.counts[i]);
}

void TerrainInstancePaint::DrawWorkspace(EditorContext& context)
{
    const char* names[]{"Paint","Select object","Outline area"};
    for(int i=0;i<3;++i){if(i)ImGui::SameLine();if(ImGui::RadioButton(LOC(names[i]),m_instanceMode==i)){
        m_instanceMode=i;
        m_scatterStroke.clear();
        m_paintPreviewInputs.clear();
        m_nextPaintPreviewTime=0;
        if(i==1) {
            m_editor->SetEditScope(3);
        } else if(i==2) {
            m_editor->SetEditScope(1);
        } else {
            m_editor->SetEditScope(0);
        }
    }}
    if(m_instanceMode==2){
        widgets::TextWrapped("%s", LOCT("Click corners on the terrain. Enter fills the outline. Backspace removes a corner; Esc clears it."));
        ImGui::Text(LOCT("Area corners: %zu"),m_paintArea.size());
        ImGui::BeginDisabled(m_paintArea.size()<3||m_paintPalette.empty());
        if(ImGui::Button(LOC("Fill Area"))){
            auto args=StrokeArguments(m_state.targetTerrainId,m_paintArea,m_state.brush.radius,m_scatterErase!=ImGui::GetIO().KeyCtrl);
            const auto result=InvokeOperator(context,"terrain.paint_instances",args);
            m_scatter.Status() = TerrainToolOpStatus(result);
            m_nextPaintPreviewTime=0;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(LOC("Clear Area"))) {
            m_paintArea.clear();
            m_nextPaintPreviewTime = 0;
        }
    }
    if(m_instanceMode==1) {
        m_editor->DrawSelectionControls(context);
    }
}

void TerrainInstancePaint::DrawContent(EditorContext& context, scene::GameObject* terrain)
{
    DrawWorkspace(context);
    // 1) 現在のパレットのアセットを選び直す。変更があれば SetPalette で差し替える。
    std::vector<std::string> selected, next;
    for (const auto& source : m_paintPalette) {
        selected.push_back(source.reference);
    }
    if(ImGui::CollapsingHeader(LOC("Add / change assets"),m_paintPalette.empty()?ImGuiTreeNodeFlags_DefaultOpen:0))
        if (m_paintLibrary.Draw(context, selected, next)) {
            SetPalette(std::move(next), false);
        }
    // 2) 保存済みの Mix を一覧から読み込む。選んだ Mix は Operator で適用する。
    ImGui::SeparatorText(LOC("Saved Mixes"));
    AssetSearch::SetProjectRoot(context.projectRoot);
    std::string useMix;
    if (ImGui::BeginCombo(LOC("Load Mix"), m_paintMixName.c_str())) {
        for (const auto& entry : AssetSearch::Entries()) {
            if (asset::ClassifyAssetExtension(entry.extension) != asset::AssetKind::TerrainMix) {
                continue;
            }
            TerrainPaintMix mix;
            if(!LoadTerrainPaintMix(entry.absolutePath,mix)) {
                continue;
            }
            std::vector<std::string> refs;
            std::vector<float> weights;
            for(const auto& source:mix.sources) {
                refs.push_back(source.reference);
                weights.push_back(source.weight);
            }
            ImGui::PushID(entry.absolutePath.c_str());
            if(void* image=m_paintLibrary.MixThumbnail(context,entry.absolutePath,refs,weights)) {
                ImGui::Image(widgets::ToImTextureID(image),{64,64});
            } else {
                ImGui::Dummy({64,64});
            }
            ImGui::SameLine();
            if (ImGui::Selectable(mix.name.c_str(), m_paintMixPath == entry.relativePath,0,{0,64})) {
                useMix = entry.relativePath;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!useMix.empty()) {
        OpArgs args;
        args.Set("path", useMix);
        const auto result = InvokeOperator(context, "terrain.paint_mix.use", args);
        m_scatter.Status() = TerrainToolOpStatus(result);
        if (result.ok) {
            m_paintMixPath = useMix;
        }
    }
    // 3) 現在のパレットを Mix として保存する。ファイル名に使えない文字は置き換える。
    widgets::InputString("Mix Name", m_paintMixName);
    ImGui::BeginDisabled(m_paintPalette.empty() || m_paintMixName.empty());
    if (ImGui::Button(LOC("Save Mix"))) {
        std::string filename = m_paintMixName;
        for (char& c : filename) if (static_cast<unsigned char>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) c = '_';
        m_paintMixPath = "Assets/Terrain/Paint/Mixes/" + filename + ".terrainmix";
        OpArgs args;
        args.Set("path", m_paintMixPath);
        args.Set("name", m_paintMixName);
        m_scatter.Status() = TerrainToolOpStatus(InvokeOperator(context, "terrain.paint_mix.save", args));
    }
    ImGui::EndDisabled();
    // 4) パレットの各アセットの重みを調整する。パレットが空ならここで終わる。
    ImGui::SeparatorText(LOC("Placement Palette"));
    if (m_paintPalette.empty()) {
        widgets::TextWrapped("%s", LOCT("Choose a thumbnail above, or create a Paint asset from a mesh and material."));
        return;
    }
    float totalWeight=0;
    for(const auto& source:m_paintPalette) {
        totalWeight+=source.weight;
    }
    size_t removeIndex=m_paintPalette.size();
    ImGui::TextDisabled("%s", LOCT("Weight controls the mix. Counts also depend on each asset's spacing."));
    if(ImGui::BeginChild("##ActivePaintAssets",{0,std::min(260.0f,static_cast<float>(m_paintPalette.size())*88.0f)},true)) {
        for(size_t index=0;index<m_paintPalette.size();++index){
            auto& source=m_paintPalette[index];
            const auto* paint=IsTerrainPaintReference(source.reference)?asset::AssetManager::Get(asset::AssetManager::Load<asset::TerrainPaintAsset>(source.reference)):nullptr;
            const auto path=asset::AssetManager::ResolveAssetPath(source.reference);
            const std::string name=paint?paint->name:util::path_util::ToUtf8(util::path_util::FromUtf8(path).stem());
            ImGui::PushID(static_cast<int>(index));
            if(ImGui::BeginTable("##SourceCard",2,ImGuiTableFlags_SizingStretchProp)){
                ImGui::TableSetupColumn(LOC("Preview"), ImGuiTableColumnFlags_WidthFixed, 64);
                ImGui::TableSetupColumn(LOC("Settings"));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if(void* image=m_paintLibrary.Thumbnail(context,source.reference)) {
                    ImGui::Image(widgets::ToImTextureID(image),{64,64});
                } else {
                    ImGui::Dummy({64,64});
                }
                ImGui::TableNextColumn();
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(TerrainPaintColor(index)), "%s", name.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("x##RemovePaintSource")) {
                    removeIndex = index;
                }
                ImGui::SetNextItemWidth(-1);
                if(ImGui::SliderFloat("##weight",&source.weight,0,100,LOCT("Weight %.0f"),ImGuiSliderFlags_AlwaysClamp)) {
                    m_nextPaintPreviewTime=0;
                }
                ImGui::TextDisabled(LOCT("Mix %.0f%%    Preview %zu"),totalWeight>0?source.weight/totalWeight*100:0,m_paintDiagnostics.sources[index]);
                ImGui::EndTable();
            }
            ImGui::PopID();
        }
    }ImGui::EndChild();
    // 5) 削除が押されたアセットをパレットから外し、プレビューを作り直す。
    if (removeIndex < m_paintPalette.size()) {
        m_paintPalette.erase(m_paintPalette.begin() + static_cast<std::ptrdiff_t>(removeIndex));
        m_scatterStroke.clear();
        m_paintPreview.clear();
        m_paintPreviewInputs.clear();
        m_paintPreviewTotal = 0;
        m_paintPreviewError.clear();
        m_nextPaintPreviewTime = 0.0;
    }
    // 6) ライブプレビューの切り替えと、重みのリセット。
    if (ImGui::Checkbox(LOC("Live Preview"), &m_showPaintPreview)) {
        m_nextPaintPreviewTime = 0.0;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Equal Weights"))) {
        for (auto& source : m_paintPalette) {
            source.weight = 100.0f;
        }
        m_nextPaintPreviewTime = 0.0;
    }
    if (m_showPaintPreview && !m_paintPreviewTerrainId.empty()) {
        if (!m_paintPreviewError.empty()) {
            TerrainToolStatus("Error: " + m_paintPreviewError);
        } else if (m_paintPreviewTotal > m_paintPreview.size()) {
            ImGui::TextDisabled(LOCT("Preview: %zu placements (%zu models shown)"), m_paintPreviewTotal, m_paintPreview.size());
        } else {
            ImGui::TextDisabled(LOCT("Preview: %zu placements"), m_paintPreviewTotal);
        }
    }
    // 7) 配置・消去の切り替えと、間隔・密度の設定。
    ImGui::Spacing();
    if (ImGui::RadioButton(LOC("Add"), !m_scatterErase)) {
        m_scatterErase = false;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(LOC("Erase"), m_scatterErase)) {
        m_scatterErase = true;
    }
    if (m_instanceMode == 0) {
        widgets::TextWrapped("%s", LOCT(terrain ? "Drag on the terrain. Ctrl+drag switches Add / Erase."
                                              : "Choose a terrain to begin painting."));
    }
    const bool native = std::any_of(m_paintPalette.begin(), m_paintPalette.end(), [](const PaintSource& source) {
        return IsTerrainPaintReference(source.reference);
    });
    if (!native) {
        ImGui::DragFloat(LOC("Spacing [m]"), &m_scatter.Params().spacing, 0.1f, 0.25f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    ImGui::SliderFloat(native ? LOC("Density Multiplier") : LOC("Density"), &m_scatter.Params().density, 0.0f, 1.0f);
    // 8) 配置の境界 (水・道・避ける地面マテリアル) の設定。
    if(ImGui::CollapsingHeader(LOC("Placement boundaries"))) {
        ImGui::Checkbox(LOC("Avoid Water"), &m_paintAvoidWater);
        ImGui::Checkbox(LOC("Avoid Paths"), &m_paintAvoidPaths);
        ImGui::SetItemTooltip("%s", LOCT("Named Path / Road / Trail layers are detected. Choose any additional ground materials below."));
        ImGui::DragFloat(LOC("Minimum Separation [m]"), &m_paintMinimumDistance, 0.1f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat(LOC("Soft edge"),&m_paintFeather,0,1,"%.2f");
        const auto* ground=terrain?terrain->GetComponent<scene::TerrainComponent>():nullptr;
        if(ground&&m_paintExcludedLayer>=0&&m_paintExcludedLayer<ground->LayerCount()){
            m_paintExcludedMaterials.push_back(ground->layerMaterials[m_paintExcludedLayer]);
            m_paintExcludedLayer=-1;
        }
        ImGui::TextDisabled("%s", LOCT("Avoid these ground materials:"));
        for(int i=0;ground&&i<ground->LayerCount();++i){
            const auto& reference=ground->layerMaterials[i];
            if(reference.empty()) {
                continue;
            }
            auto found=std::find(m_paintExcludedMaterials.begin(),m_paintExcludedMaterials.end(),reference);
            bool checked=found!=m_paintExcludedMaterials.end();
            ImGui::PushID(i);
            if(void* image=m_paintLibrary.GroundThumbnail(context,reference)) {
                ImGui::Image(widgets::ToImTextureID(image),{32,32});
                ImGui::SameLine();
            }
            const auto path=asset::AssetManager::ResolveAssetPath(reference);
            const auto name=util::path_util::ToUtf8(util::path_util::FromUtf8(path).stem());
            if(ImGui::Checkbox(name.empty()?reference.c_str():name.c_str(),&checked)){
                if(checked) {
                    m_paintExcludedMaterials.push_back(reference);
                } else if (found != m_paintExcludedMaterials.end()) {
                    m_paintExcludedMaterials.erase(found);
                }
                m_nextPaintPreviewTime = 0;
            }
            ImGui::PopID();
        }
        widgets::TextWrapped("%s", LOCT("Water / path clearance is set per asset in Edit Paint Asset."));
    }
    // 9) 配置理由の診断と、配置ルール・範囲の絞り込み。
    ImGui::Checkbox(LOC("Show placement reasons"),&m_paintShowDiagnostics);
    DrawDiagnosticSummary();
    if (native) {
        widgets::TextWrapped("%s", LOCT("Each Paint asset supplies its spacing, scale, orientation and slope rules."));
        if (ImGui::CollapsingHeader(LOC("Area Filters"))) {
            ImGui::DragInt(LOC("Instance Limit"),&m_scatter.Params().maxInstances,100,1,1000000,"%d",ImGuiSliderFlags_AlwaysClamp);
            ImGui::DragFloatRange2(LOC("Height [world m]"), &m_scatter.Params().minHeight, &m_scatter.Params().maxHeight, 1.0f, -100000.0f, 100000.0f);
            ImGui::DragInt(LOC("Seed"), &m_scatter.Params().seed, 1.0f, 0, (std::numeric_limits<int>::max)(), "%d", ImGuiSliderFlags_AlwaysClamp);
        }
    } else if (ImGui::CollapsingHeader(LOC("Placement Rules"))) {
        m_scatter.DrawSettings(terrain);
    }
    // 10) 既存の個体の調整と、結果の表示。
    m_editor->DrawAdjustments(context);
    TerrainToolStatus(m_scatter.Status());
}

} // namespace fbzz::editor
