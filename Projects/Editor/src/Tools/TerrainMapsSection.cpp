/// @file    TerrainMapsSection.cpp
/// @brief   形状・密度マップのプレビュー・書き出し・焼き込みと、Scene View への重ね描きの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainMapsSection.hpp"
#include "TerrainFlowSection.hpp"
#include "TerrainRecipeSection.hpp"
#include "TerrainToolWidgets.hpp"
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

TerrainMapsSection::TerrainMapsSection(TerrainToolState& state)
    : m_state(state)
{
}

void TerrainMapsSection::ClearStatus()
{
    m_mapPreview.clear();
    m_densityPreview = {};
    m_mapStatus.clear();
}

bool TerrainMapsSection::ShowDensityMask(const std::string& projectRoot, const char* path, const scene::TerrainComponent* terrain)
{
    m_densityPreview = {};
    if (!terrain || !LoadTerrainScatterDensityMap(projectRoot, path, *terrain, m_densityPreview)) {
        return false;
    }
    m_densityPreviewPath = path;
    m_mapOverlayCache.samples.clear();
    m_mapOverlay = MapOverlay::DENSITY_MASK;
    return true;
}

bool TerrainMapsSection::DrawHabitat(scene::GameObject* target)
{
    if (!ImGui::TreeNode(LOC("Vegetation Patches & Edges"))) {
        return false;
    }
    bool changed = false;
    const auto preset = [&](float patchMin, float patchMax, TerrainHabitatBand water, float pathMin, const std::array<float, 5>& preferences) {
        if (m_habitat.patchScale == 0.0f) {
            m_habitat.patchScale = 120.0f;
        }
        m_habitat.patchMin = patchMin;
        m_habitat.patchMax = patchMax;
        m_habitat.avoidWater = true;
        m_habitat.water = water;
        m_habitat.path = {pathMin, 0.0f, 5.0f};
        m_mapSettings.preferences = preferences;
        changed = true;
    };
    if (ImGui::Button(LOC("Tall Trees"))) {
        preset(0.48f, 1.0f, {6, 0, 10}, 7, {-0.15f, -0.8f, 0.4f, -0.4f, -0.4f});
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Shrubs"))) {
        preset(0.28f, 0.72f, {2, 0, 7}, 3, {0, -0.6f, 0.35f, -0.2f, -0.25f});
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Ferns"))) {
        preset(0.33f, 0.86f, {1, 55, 8}, 1, {-0.35f, -0.7f, 0.9f, 0.25f, -0.45f});
    }
    changed |= ImGui::DragFloat(LOC("Patch size [m]"), &m_habitat.patchScale, 1.0f, 0.0f, 2048.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::DragInt(LOC("Patch seed"), &m_habitat.seed, 1.0f, 0, (std::numeric_limits<int>::max)(), "%d", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::DragFloatRange2(LOC("Patch range"), &m_habitat.patchMin, &m_habitat.patchMax, 0.01f, 0.0f, 1.0f, "%.2f", "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::Checkbox(LOC("Avoid submerged ground"), &m_habitat.avoidWater);
    ImGui::TextDisabled("%s", LOCT("Distance maximum 0 means unlimited."));
    const auto drawBand = [&](const char* id, TerrainHabitatBand& band) {
        ImGui::PushID(id);
        ImGui::SeparatorText(id);
        changed |= ImGui::DragFloat(LOC("Min [m]"), &band.minimum, 0.5f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Max [m]"), &band.maximum, 0.5f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Edge fade [m]"), &band.fade, 0.25f, 0.0f, 500.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
    };
    drawBand(LOCT("Water distance"), m_habitat.water);
    const int oldPath = m_habitat.pathLayer;
    TerrainToolLayerCombo("Path layer", target ? target->GetComponent<scene::TerrainComponent>() : nullptr,
        m_habitat.pathLayer, true, "Disabled");
    changed |= oldPath != m_habitat.pathLayer;
    if (m_habitat.pathLayer >= 0) {
        drawBand(LOCT("Path distance"), m_habitat.path);
    }
    ImGui::TreePop();
    return changed;
}

void TerrainMapsSection::Draw(EditorContext& context, scene::GameObject* target, TerrainRecipeSection& recipe, TerrainFlowSection& flow)
{
    if (!ImGui::CollapsingHeader(LOC("Shape & Density Maps"))) {
        return;
    }
    ImGui::PushID("TerrainMaps");
    // 1) レシピの保存・読み込みと、シーン上へ重ねるオーバーレイの選択。
    recipe.Draw(context, target, *this, flow);
    const auto* terrain = target ? target->GetComponent<scene::TerrainComponent>() : nullptr;
    const char* const overlays[]{"Off", "Generated map", "Saved terrain layer", "Placement density mask"};
    int overlay = static_cast<int>(m_mapOverlay);
    if (widgets::ItemCombo(LOC("Scene overlay"), &overlay, overlays, 4)) {
        m_mapOverlay = static_cast<MapOverlay>(overlay);
    }
    if (m_mapOverlay == MapOverlay::SAVED_LAYER) {
        TerrainToolLayerCombo("Displayed layer", terrain, m_mapOverlayLayer);
    }
    if (m_mapOverlay != MapOverlay::OFF) {
        ImGui::TextColored({0.27f, 0.57f, 1.0f, 1.0f}, "%s", LOCT("0   Low"));
        ImGui::SameLine();
        ImGui::TextColored({1.0f, 0.86f, 0.27f, 1.0f}, "%s", LOCT("High   1"));
    }
    // 2) マップの種類と解析の設定。変更があればプレビューを捨てる。
    widgets::TextWrapped("%s", LOCT("Preview how terrain shape controls ground materials and placement density."));
    bool changed = widgets::ItemCombo(LOC("Map"), &m_mapChannel, TERRAIN_MAP_NAMES.data(), static_cast<int>(TERRAIN_MAP_NAMES.size()));
    changed |= ImGui::Checkbox(LOC("Include connected terrain tiles"), &m_mapIncludeNeighbors);
    changed |= ImGui::SliderInt(LOC("Max samples per axis"), &m_mapSettings.resolution, 2, 513);
    changed |= ImGui::DragFloat(LOC("Relief radius [m]"), &m_mapSettings.radius, 0.5f, 0.25f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::DragFloat(LOC("Flow white area [m2]"), &m_mapSettings.flowFullArea, 100.0f, 1.0f, 1.0e12f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::DragFloat(LOC("Flow detail region [m]"), &m_mapSettings.flowRegion.size, 8.0f, 0.0f, 100000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("%s", LOCT("0 uses the regional grid. Enter a smaller square to resolve local streams."));
    if (m_mapSettings.flowRegion.size > 0.0f) {
        changed |= ImGui::Checkbox(LOC("Set world X/Z center"), &m_flowCustomCenter);
        if (m_flowCustomCenter) {
            float xz[]{m_mapSettings.flowRegion.center.x, m_mapSettings.flowRegion.center.z};
            if (ImGui::DragFloat2(LOC("Center X/Z [m]"), xz, 1.0f)) {
                m_mapSettings.flowRegion.center = {xz[0], 0.0f, xz[1]};
                changed = true;
            }
        }
    }
    // 3) 密度マップのときだけ、プリセットと各チャンネルの好み・生息域の設定を出す。
    if (m_mapChannel == static_cast<int>(TerrainMapChannel::DENSITY)) {
        if (ImGui::Button(LOC("Grass"))) {
            m_mapSettings.preferences = TerrainMapSettings{}.preferences;
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(LOC("Forest"))) {
            m_mapSettings.preferences = {-0.25f, -0.8f, 0.65f, 0.15f, -0.5f};
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(LOC("Rock"))) {
            m_mapSettings.preferences = {0.15f, 1.0f, -0.65f, 0.0f, 0.7f};
            changed = true;
        }
        widgets::TextWrapped("%s", LOCT("Negative favors black. Positive favors white. Zero ignores the map."));
        for (std::size_t i = 0; i < m_mapSettings.preferences.size(); ++i) {
            changed |= ImGui::SliderFloat(TERRAIN_MAP_NAMES[i], &m_mapSettings.preferences[i], -1.0f, 1.0f, "%.2f");
        }
        changed |= ImGui::SliderFloat(LOC("Max density"), &m_mapSettings.density, 0.0f, 1.0f);
        changed |= DrawHabitat(target);
    }
    // 4) 設定が変わった、または対象が無ければ、プレビューと流路のプレビューを捨てる。
    if (changed || !target) {
        m_mapPreview.clear();
        flow.ClearPreview();
    }

    // 5) 設定をオペレーターの引数へ集める。mapArgs は解析範囲の共通部分で、args はチャンネルと密度・生息域を足したもの。
    OpArgs mapArgs;
    mapArgs.Set("node", target ? target->instanceId : std::string{});
    mapArgs.Set("includeNeighbors", m_mapIncludeNeighbors);
    mapArgs.Set("resolution", m_mapSettings.resolution);
    mapArgs.Set("radius", m_mapSettings.radius);
    mapArgs.Set("flowFullArea", m_mapSettings.flowFullArea);
    mapArgs.Set("flowSize", m_mapSettings.flowRegion.size);
    if (m_flowCustomCenter) {
        mapArgs.Set("flowCenter", m_mapSettings.flowRegion.center);
    }
    auto args = mapArgs;
    args.Set("channel", std::string(TERRAIN_MAP_NAMES[static_cast<std::size_t>(m_mapChannel)]));
    args.Set("density", m_mapSettings.density);
    for (std::size_t i = 0; i < m_mapSettings.preferences.size(); ++i) {
        args.Set(TERRAIN_MAP_NAMES[i], m_mapSettings.preferences[i]);
    }
    args.Set("patchScale", m_habitat.patchScale);
    args.Set("patchMin", m_habitat.patchMin);
    args.Set("patchMax", m_habitat.patchMax);
    args.Set("patchSeed", m_habitat.seed);
    args.Set("avoidWater", m_habitat.avoidWater);
    args.Set("waterMin", m_habitat.water.minimum);
    args.Set("waterMax", m_habitat.water.maximum);
    args.Set("waterFade", m_habitat.water.fade);
    args.Set("pathLayer", m_habitat.pathLayer);
    args.Set("pathMin", m_habitat.path.minimum);
    args.Set("pathMax", m_habitat.path.maximum);
    args.Set("pathFade", m_habitat.path.fade);

    // 6) プレビューを生成し、結果の濃淡画像と、そのときの地形の版を控える。
    ImGui::BeginDisabled(!target || !CanInvokeOperator(context, "terrain.maps.preview", args));
    if (ImGui::Button(LOC("Generate Preview"))) {
        const auto result = InvokeOperator(context, "terrain.maps.preview", args);
        m_mapStatus = TerrainToolOpStatus(result);
        const auto* pixels = result.data.Find("previewGray8Hex");
        m_mapPreview = pixels ? pixels->AsString() : std::string{};
        m_mapOverlayCache.samples.clear();
        if (result.ok && target && terrain) {
            m_mapPreviewLifetime = context.activeScene->GetComponentLifetime<scene::TerrainComponent>(target->GetID());
            m_mapPreviewSurface = terrain->surfaceRevision;
            m_mapPreviewVegetation = terrain->vegetationRevision;
            m_mapPreviewUndo = context.undoStack ? context.undoStack->GetRevision() : 0;
            m_mapPreviewWorld = target->transform.GetWorldMatrix();
        }
    }
    ImGui::EndDisabled();
    // 7) 控えたプレビューを、地形の縦横比に合わせた濃淡の矩形で描く。
    constexpr int SIZE = TERRAIN_MAP_PREVIEW_SIZE;
    if (terrain && m_mapPreview.size() == SIZE * SIZE * 2) {
        const float previewWidth = (std::min)(ImGui::GetContentRegionAvail().x, 240.0f);
        if (previewWidth > 0.0f) {
            const float ratio = static_cast<float>(terrain->rows - 1) / (terrain->columns - 1);
            const float previewHeight = std::clamp(previewWidth * ratio, 32.0f, 240.0f);
            const auto origin = ImGui::GetCursorScreenPos();
            ImGui::Dummy({previewWidth, previewHeight});
            auto* draw = ImGui::GetWindowDrawList();
            const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
            const float stepX = previewWidth / SIZE, stepY = previewHeight / SIZE;
            for (int z = 0; z < SIZE; ++z) {
                for (int x = 0; x < SIZE; ++x) {
                    const int offset = (z * SIZE + x) * 2;
                    const int gray = nibble(m_mapPreview[offset]) * 16 + nibble(m_mapPreview[offset + 1]);
                    draw->AddRectFilled({origin.x + x * stepX, origin.y + z * stepY},
                        {origin.x + (x + 1) * stepX, origin.y + (z + 1) * stepY}, IM_COL32(gray, gray, gray, 255));
                }
            }
        }
    }
    // 8) マップを 16 bit PNG として書き出す。
    ImGui::TextDisabled("%s", LOCT("PNG path under Assets (optional)"));
    ImGui::InputText("##MapExportPath", m_mapExportPath, sizeof(m_mapExportPath));
    auto exportArgs = args;
    exportArgs.Set("path", std::string(m_mapExportPath));
    ImGui::BeginDisabled(!target || !CanInvokeOperator(context, "terrain.maps.export", exportArgs));
    if (ImGui::Button(LOC("Export 16-bit PNG"))) {
        m_mapStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.maps.export", exportArgs));
    }
    ImGui::EndDisabled();

    // 9) マップを指定した層へ焼き込む。
    TerrainToolLayerCombo("Bake layer", terrain, m_mapLayer);
    ImGui::SliderFloat(LOC("Blend strength"), &m_mapStrength, 0.0f, 1.0f);
    args.Set("layer", m_mapLayer);
    args.Set("strength", m_mapStrength);
    ImGui::BeginDisabled(!terrain || m_mapLayer >= terrain->LayerCount() || !CanInvokeOperator(context, "terrain.maps.bake", args));
    if (ImGui::Button(LOC("Bake Map into Layer"))) {
        m_mapStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.maps.bake", args));
    }
    ImGui::EndDisabled();
    TerrainToolStatus(m_mapStatus);
    // 10) 流路のセクションを描く。戻り値が真ならマップのプレビューも捨てる。
    if (flow.Draw(context, target, mapArgs)) {
        m_mapPreview.clear();
    }
    ImGui::PopID();
}

void TerrainMapsSection::DrawOverlay(EditorContext& context, const renderer::Camera& camera,
    const ImVec2& origin, const ImVec2& size, const char* densityMapPath)
{
    if (m_mapOverlay == MapOverlay::OFF || !context.activeScene
        || m_state.targetSceneGeneration != context.activeScene->GetRenderSceneGeneration()) {
        return;
    }
    const auto* target = context.activeScene->FindByGuid(m_state.targetTerrainId);
    const auto* terrain = target ? context.activeScene->GetComponent<scene::TerrainComponent>(target->GetID()) : nullptr;
    if (!terrain || !terrain->enabled || !target->activeInHierarchy()) {
        return;
    }

    // マップ上の点を地形へ写せるよう、サンプル格子とセル間隔を確認する。
    if (terrain->columns < 2 || terrain->rows < 2 || !std::isfinite(terrain->cellSize) || terrain->cellSize <= 0.0f) {
        return;
    }
    if (terrain->heightData.size() != static_cast<std::size_t>(terrain->columns) * terrain->rows) {
        return;
    }

    constexpr int SIZE = TERRAIN_MAP_PREVIEW_SIZE;
    const bool generated = m_mapOverlay == MapOverlay::GENERATED;
    const bool densityMask = m_mapOverlay == MapOverlay::DENSITY_MASK;
    const auto lifetime = context.activeScene->GetComponentLifetime<scene::TerrainComponent>(target->GetID());
    const auto world = target->transform.GetWorldMatrix();
    if (generated) {
        if (m_mapPreview.size() != SIZE * SIZE * 2) {
            return;
        }
        bool sameWorld = true;
        for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col)
            sameWorld &= world.m[row][col] == m_mapPreviewWorld.m[row][col];
        if (!sameWorld || m_mapPreviewLifetime != lifetime || m_mapPreviewSurface != terrain->surfaceRevision
            || m_mapPreviewVegetation != terrain->vegetationRevision
            || (context.undoStack && m_mapPreviewUndo != context.undoStack->GetRevision())) {
            m_mapPreview.clear();
            m_mapStatus = LOCT("Generate Preview again after changing the terrain.");
            return;
        }
    } else if (densityMask) {
        if (m_densityPreview.pixels.empty() || m_densityPreviewPath != densityMapPath
            || m_densityPreview.width != std::clamp(terrain->columns, 2, 513)
            || m_densityPreview.height != std::clamp(terrain->rows, 2, 513)) {
            return;
        }
    } else if (!terrain->HasValidSplat() || m_mapOverlayLayer < 0 || m_mapOverlayLayer >= terrain->LayerCount()) {
        return;
    }

    auto& cache = m_mapOverlayCache;
    const int layer = generated || densityMask ? -1 : m_mapOverlayLayer;
    if (cache.samples.empty() || cache.source != m_mapOverlay || cache.terrain != target->instanceId
        || cache.lifetime != lifetime || cache.surface != terrain->surfaceRevision
        || cache.vegetation != terrain->vegetationRevision || cache.layer != layer) {
        cache.source = m_mapOverlay;
        cache.terrain = target->instanceId;
        cache.lifetime = lifetime;
        cache.surface = terrain->surfaceRevision;
        cache.vegetation = terrain->vegetationRevision;
        cache.layer = layer;
        cache.samples.resize(SIZE * SIZE);
        const float width = (terrain->columns - 1) * terrain->cellSize;
        const float depth = (terrain->rows - 1) * terrain->cellSize;
        if (!std::isfinite(width) || !std::isfinite(depth)) {
            cache.samples.clear();
            return;
        }
        const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        for (int z = 0; z < SIZE; ++z) for (int x = 0; x < SIZE; ++x) {
            const int index = z * SIZE + x;
            auto& sample = cache.samples[index];
            const float u = static_cast<float>(x) / (SIZE - 1), v = static_cast<float>(z) / (SIZE - 1);
            const float localX = u * width, localZ = v * depth;
            const float height = terrain->GetHeightAt(localX, localZ);
            sample.valid = std::isfinite(height) && !terrain->IsHoleAtLocal(localX, localZ);
            sample.local = {localX, height, localZ};
            if (generated) {
                sample.value = (nibble(m_mapPreview[index * 2]) * 16 + nibble(m_mapPreview[index * 2 + 1])) / 255.0f;
            } else if (densityMask) {
                sample.value = m_densityPreview.Sample(u, v);
            } else {
                sample.value = SampleTerrainLayerWeight(*terrain, localX, localZ, layer);
            }
        }
    }
    const auto projection = camera.GetViewProjection() * world;
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
    const MapOverlaySample* hovered = nullptr;
    float closest = 49.0f;
    const auto mouse = ImGui::GetMousePos();
    const bool hover = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(origin, {origin.x + size.x, origin.y + size.y});
    for (const auto& sample : cache.samples) {
        if (!sample.valid || !std::isfinite(sample.value)) {
            continue;
        }
        const auto clip = projection * math::Vector4{sample.local, 1.0f};
        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
            continue;
        }
        if (clip.w <= 0.0001f || clip.z < 0.0f || clip.z > clip.w || std::abs(clip.x) > clip.w || std::abs(clip.y) > clip.w) {
            continue;
        }
        const ImVec2 screen{origin.x + (0.5f + clip.x / clip.w * 0.5f) * size.x,
            origin.y + (0.5f - clip.y / clip.w * 0.5f) * size.y};
        const float value = std::clamp(sample.value, 0.0f, 1.0f);
        const ImU32 color = IM_COL32(static_cast<int>(std::lerp(69.0f, 255.0f, value)),
            static_cast<int>(std::lerp(145.0f, 219.0f, value)), static_cast<int>(std::lerp(255.0f, 69.0f, value)), 200);
        draw->AddCircleFilled(screen, 2.8f, color, 8);
        if (hover) {
            const float dx = mouse.x - screen.x, dy = mouse.y - screen.y;
            if (const float distance = dx * dx + dy * dy; distance < closest) {
                closest = distance;
                hovered = &sample;
            }
        }
    }
    if (hovered) {
        const auto point = world * math::Vector4{hovered->local, 1.0f};
        const char* label = generated ? TERRAIN_MAP_NAMES[m_mapChannel] : densityMask ? "Density mask" : "Layer weight";
        ImGui::SetTooltip(LOCT("%s  %.3f\nX %.2f  Y %.2f  Z %.2f"), label,
            hovered->value, point.x, point.y, point.z);
    }
    draw->PopClipRect();
}

} // namespace fbzz::editor
