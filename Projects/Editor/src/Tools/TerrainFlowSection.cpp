/// @file    TerrainFlowSection.cpp
/// @brief   流路の切り出しと素材ルールの焼き込みセクションの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainFlowSection.hpp"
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

void TerrainFlowSection::ClearStatus()
{
    ClearPreview();
    m_flowCarveStatus.clear();
    m_naturalMaterialStatus.clear();
}

void TerrainFlowSection::ClearPreviewIfStale(EditorContext& context)
{
    if (!m_flowExpected.empty() && context.undoStack && context.undoStack->GetRevision() != m_flowOverlayUndoRevision) {
        ClearPreview();
    }
}

void TerrainFlowSection::ClearPreview()
{
    m_flowPreviewReady = false;
    m_flowExpected.clear();
    for (auto& group : m_flowPreviewPoints) {
        group.clear();
    }
    m_flowPreviewWater.clear();
    m_flowPreviewWaterfalls.clear();
    m_flowPreviewWaterfallSections.clear();
}

void TerrainFlowSection::CapturePreview(const OpData& data)
{
    if (const auto* expected = data.Find("expected")) {
        m_flowExpected = expected->AsString();
    }
    constexpr const char* GROUPS[] = {"cut", "deposit", "protected"};
    for (std::size_t i = 0; i < m_flowPreviewPoints.size(); ++i) {
        if (const auto* points = data.Find(GROUPS[i]))
            for (const auto& point : points->AsArray()) {
                m_flowPreviewPoints[i].push_back(point.AsVec3());
            }
    }
    if (const auto* lines = data.Find("waterLines")) {
        for (const auto& line : lines->AsArray()) {
            auto& points = m_flowPreviewWater.emplace_back();
            for (const auto& point : line.AsArray()) {
                points.push_back(point.AsVec3());
            }
        }
    }
    if (const auto* lines = data.Find("waterfallLines")) {
        for (const auto& line : lines->AsArray()) {
            const auto& points = line.AsArray();
            if (points.size() == 2) {
                m_flowPreviewWaterfalls.push_back({points[0].AsVec3(), points[1].AsVec3()});
            }
        }
    }
    if (const auto* lines = data.Find("waterfallSections")) {
        for (const auto& line : lines->AsArray()) {
            const auto& points = line.AsArray();
            if (points.size() == 2) {
                m_flowPreviewWaterfallSections.push_back({points[0].AsVec3(), points[1].AsVec3()});
            }
        }
    }
}

void TerrainFlowSection::DrawPreview(const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size) const
{
    if (m_flowExpected.empty()) {
        return;
    }
    const auto matrix = camera.GetViewProjection();
    const auto project = [&](const math::Vector3& p, ImVec2& out) {
        const auto clip = matrix * math::Vector4{p, 1.0f};
        if (clip.w <= 0.0001f || clip.z < 0.0f || clip.z > clip.w) {
            return false;
        }
        out = TerrainToolProject(matrix, origin, size, p);
        return true;
    };
    auto* draw = ImGui::GetForegroundDrawList();
    draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
    constexpr ImU32 COLORS[] = {IM_COL32(255, 102, 84, 220), IM_COL32(99, 219, 117, 220), IM_COL32(255, 201, 74, 225)};
    for (std::size_t i = 0; i < m_flowPreviewPoints.size(); ++i) {
        for (const auto& point : m_flowPreviewPoints[i]) {
            ImVec2 screen;
            if (project(point, screen)) {
                draw->AddCircleFilled(screen, 2.5f, COLORS[i]);
            }
        }
    }
    for (const auto& line : m_flowPreviewWater) {
        for (std::size_t i = 1; i < line.size(); ++i) {
            ImVec2 a, b;
            if (project(line[i - 1], a) && project(line[i], b)) {
                draw->AddLine(a, b, IM_COL32(91, 191, 255, 235), 2.0f);
            }
        }
    }
    for (const auto& line : m_flowPreviewWaterfalls) {
        ImVec2 lip, foot;
        if (project(line[0], lip) && project(line[1], foot)) {
            draw->AddLine(lip, foot, IM_COL32(184, 120, 255, 255), 4.0f);
            draw->AddCircleFilled(foot, 4.0f, IM_COL32(184, 120, 255, 255));
        }
    }
    for (const auto& line : m_flowPreviewWaterfallSections) {
        ImVec2 left, right;
        if (project(line[0], left) && project(line[1], right)) {
            draw->AddLine(left, right, IM_COL32(218, 173, 255, 255), 3.0f);
        }
    }
    draw->PopClipRect();
}

bool TerrainFlowSection::Draw(EditorContext& context, scene::GameObject* target, const OpArgs& mapArgs)
{
    // マップのプレビューを作り直させる必要がある操作 (流路の適用) をしたとき true を返す。
    bool appliedChannelCuts = false;
    const auto* terrain = target ? target->GetComponent<scene::TerrainComponent>() : nullptr;
    if (ImGui::TreeNode(LOC("Flow Channels"))) {
        auto& bed = m_flowCarve.bed;
        widgets::TextWrapped("%s", LOCT("Set a detail region above to focus the analysis. Preview the cuts and water lines before applying."));
        bool changed = ImGui::Checkbox(LOC("Build water and shared banks"), &m_flowBuildWater);
        if (m_flowBuildWater) {
            ImGui::TextDisabled("%s", LOCT("Optional river material"));
            const std::string oldMaterial = m_flowWaterMaterial;
            TerrainToolPathField("##FlowWaterMaterial", m_flowWaterMaterial, sizeof(m_flowWaterMaterial));
            changed |= oldMaterial != m_flowWaterMaterial;
            changed |= ImGui::Checkbox(LOC("Build lake-fed waterfalls"), &m_flowBuildWaterfalls);
            if (m_flowBuildWaterfalls) {
                changed |= ImGui::DragFloat(LOC("Min waterfall drop [m]"), &m_flowWaterfallDrop, 0.1f, 0.5f, 1000.0f,
                    "%.1f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat(LOC("Min waterfall grade (drop/run)"), &m_flowWaterfallGrade, 0.01f, 0.25f, 10.0f,
                    "%.2f", ImGuiSliderFlags_AlwaysClamp);
            }
        }
        changed |= ImGui::DragFloat(LOC("Min catchment [m2]"), &m_flowCarve.minArea, 50.0f, 1.0f, 1.0e12f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Depth scale"), &m_flowCarve.depthScale, 0.01f, 0.01f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Bank width [m]"), &bed.bankWidth, 0.25f, 0.0f, 512.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Maximum cut [m]"), &bed.maxCut, 0.25f, 0.01f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Gentle grade (rise/run)"), &bed.gentleGrade, 0.005f, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(LOC("Gentle bank deposit [m]"), &bed.depositHeight, 0.05f, 0.0f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        const auto layer = [&](const char* label, int& index) {
            const int old = index;
            TerrainToolLayerCombo(label, terrain, index, true, "Disabled");
            changed |= index != old;
        };
        layer("Steep bank rock", bed.bankLayer);
        layer("Gentle bank gravel", bed.gentleBankLayer);
        layer("Protect layer", bed.protectedLayer);
        if (changed) {
            ClearPreview();
        }
        auto args = mapArgs;
        args.Set("minArea", m_flowCarve.minArea);
        args.Set("depthScale", m_flowCarve.depthScale);
        args.Set("bankWidth", bed.bankWidth);
        args.Set("maxCut", bed.maxCut);
        args.Set("gentleGrade", bed.gentleGrade);
        args.Set("depositHeight", bed.depositHeight);
        args.Set("rockLayer", bed.bankLayer);
        args.Set("gravelLayer", bed.gentleBankLayer);
        args.Set("protectedLayer", bed.protectedLayer);
        if (m_flowBuildWater) {
            args.Set("waterMaterial", std::string(m_flowWaterMaterial));
            args.Set("buildWaterfalls", m_flowBuildWaterfalls);
            args.Set("waterfallMinDrop", m_flowWaterfallDrop);
            args.Set("waterfallMinGrade", m_flowWaterfallGrade);
        }
        const char* previewOp = m_flowBuildWater ? "terrain.flow.network.preview" : "terrain.flow.carve.preview";
        const char* applyOp = m_flowBuildWater ? "terrain.flow.network.apply" : "terrain.flow.carve";
        ImGui::BeginDisabled(!terrain || !CanInvokeOperator(context, previewOp, args));
        if (ImGui::Button(LOC("Preview Channel Cuts"))) {
            const auto result = InvokeOperator(context, previewOp, args);
            m_flowCarveStatus = TerrainToolOpStatus(result);
            ClearPreview();
            if (result.ok) {
                const auto& data = result.data;
                const auto* withinLimit = data.Find("withinLimit");
                m_flowPreviewReady = withinLimit && withinLimit->AsBool();
                if (m_flowBuildWater) {
                    CapturePreview(data);
                    m_flowOverlayUndoRevision = context.undoStack ? context.undoStack->GetRevision() : 0;
                }
                char summary[180];
                std::snprintf(summary, sizeof(summary), "%d reaches, %d vertices, %d protected. Max cut %.2f m, deposit %.2f m. Grid %.2f m.",
                    data.Find(m_flowBuildWater ? "riverCount" : "reaches")->AsInt(), data.Find("changedVertices")->AsInt(), data.Find("protectedVertices")->AsInt(),
                    data.Find("deepestCut")->AsDouble(), data.Find("highestDeposit")->AsDouble(), data.Find("analysisSpacing")->AsDouble());
                m_flowCarveStatus = std::string(m_flowPreviewReady ? "OK: " : "Error: Cut limit exceeded. ") + summary;
                if (const auto* count = data.Find("waterfallCount"); m_flowBuildWaterfalls && count) {
                    m_flowCarveStatus += " Waterfalls: " + std::to_string(count->AsInt()) + ".";
                }
                if (const auto* outlets = data.Find("sourceOutletCount"); m_flowBuildWaterfalls && outlets) {
                    m_flowCarveStatus += " Lake outlets: " + std::to_string(outlets->AsInt()) + ".";
                }
                if (const auto* rejected = data.Find("rejectedWaterfallCount"); rejected && rejected->AsInt() > 0) {
                    m_flowCarveStatus += " Rejected cliff connections: " + std::to_string(rejected->AsInt()) + ".";
                }
            }
        }
        ImGui::EndDisabled();
        if (m_flowBuildWater) {
            args.Set("expected", m_flowExpected);
        }
        ImGui::BeginDisabled(!terrain || !m_flowPreviewReady || !CanInvokeOperator(context, applyOp, args));
        if (ImGui::Button(m_flowBuildWater ? LOC("Apply Flow Network") : LOC("Apply Channel Cuts"))) {
            m_flowCarveStatus = TerrainToolOpStatus(InvokeOperator(context, applyOp, args));
            ClearPreview();
            appliedChannelCuts = true;
        }
        ImGui::EndDisabled();
        if (m_flowBuildWater && !m_flowExpected.empty()) {
            ImGui::TextColored({1, 0.4f, 0.33f, 1}, "%s", LOCT("Cut"));
            ImGui::SameLine();
            ImGui::TextColored({0.39f, 0.86f, 0.46f, 1}, "%s", LOCT("Deposit"));
            ImGui::SameLine();
            ImGui::TextColored({1, 0.79f, 0.29f, 1}, "%s", LOCT("Protected"));
            ImGui::SameLine();
            ImGui::TextColored({0.36f, 0.75f, 1, 1}, "Water");
            if (m_flowBuildWaterfalls) {
                ImGui::SameLine();
                ImGui::TextColored({0.72f, 0.47f, 1, 1}, "%s", LOCT("Waterfall"));
            }
        }
        TerrainToolStatus(m_flowCarveStatus);
        ImGui::TreePop();
    }

    if (!ImGui::TreeNode(LOC("Material Rules"))) {
        return appliedChannelCuts;
    }
    widgets::TextWrapped("%s", LOCT("Blend ridge, slope, valley and bank materials in a single Undo step. Assign existing material layers."));
    OpData rules = OpData::MakeArray();
    for (std::size_t i = 0; i < m_naturalMaterials.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        auto& rule = m_naturalMaterials[i];
        const auto label = i < TERRAIN_MATERIAL_ROLES.size() ? std::string(TERRAIN_MATERIAL_ROLES[i]) : "Rule " + std::to_string(i + 1);
        TerrainToolLayerCombo(label.c_str(), terrain, rule.layer, true, "Disabled");
        if (rule.layer >= 0 && ImGui::TreeNode(LOC("Adjust weights"))) {
            ImGui::DragFloat(LOC("Strength"), &rule.weight, 0.05f, 0.0f, 16.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            for (std::size_t channel = 0; channel < rule.preferences.size(); ++channel) {
                ImGui::SliderFloat(TERRAIN_MAP_NAMES[channel], &rule.preferences[channel], -1.0f, 1.0f);
            }
            ImGui::TreePop();
        }
        if (terrain && rule.layer >= 0 && rule.layer < terrain->LayerCount()) {
            auto entry = OpData::MakeObject();
            entry.Set("layer", rule.layer);
            entry.Set("weight", rule.weight);
            auto preferences = OpData::MakeArray();
            for (const float value : rule.preferences) {
                preferences.Push(value);
            }
            entry.Set("preferences", std::move(preferences));
            rules.Push(std::move(entry));
        }
        ImGui::PopID();
    }
    if (m_naturalMaterials.size() < 8 && ImGui::SmallButton(LOC("Add Material Rule"))) {
        m_naturalMaterials.emplace_back();
    }
    auto protectedLayers = OpData::MakeArray();
    for (std::size_t i = 0; i < m_naturalProtectedLayers.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        TerrainToolLayerCombo("Protect existing layer", terrain, m_naturalProtectedLayers[i], true, "Disabled");
        ImGui::PopID();
        const int layer = m_naturalProtectedLayers[i];
        if (layer >= 0 && std::none_of(protectedLayers.AsArray().begin(), protectedLayers.AsArray().end(),
            [&](const auto& value) { return value.AsInt() == layer; })) {
            protectedLayers.Push(layer);
        }
    }
    if (m_naturalProtectedLayers.size() < 8 && ImGui::SmallButton(LOC("Add Protected Layer"))) {
        m_naturalProtectedLayers.push_back(-1);
    }
    if (!protectedLayers.AsArray().empty()) {
        ImGui::SliderFloat(LOC("Protection threshold"), &m_naturalProtectedThreshold, 0.001f, 1.0f);
    }
    ImGui::TextDisabled("%s", LOCT("Protection mask (white keeps paint)"));
    TerrainToolPathField("##NaturalProtectionMask", m_naturalProtectionMask, sizeof(m_naturalProtectionMask));
    ImGui::SliderFloat(LOC("Material blend"), &m_naturalStrength, 0.0f, 1.0f);
    const bool hasRules = !rules.AsArray().empty();
    auto args = mapArgs;
    args.Set("rules", std::move(rules));
    args.Set("protectedLayers", std::move(protectedLayers));
    args.Set("protectedThreshold", m_naturalProtectedThreshold);
    args.Set("protectionMask", std::string(m_naturalProtectionMask));
    args.Set("strength", m_naturalStrength);
    ImGui::BeginDisabled(!terrain || !hasRules || !CanInvokeOperator(context, "terrain.maps.bake_materials", args));
    if (ImGui::Button(LOC("Bake All Material Rules"))) {
        m_naturalMaterialStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.maps.bake_materials", args));
    }
    ImGui::EndDisabled();
    TerrainToolStatus(m_naturalMaterialStatus);
    ImGui::TreePop();
    return appliedChannelCuts;
}

} // namespace fbzz::editor
