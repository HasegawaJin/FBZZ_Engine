/// @file    TerrainRecipeSection.cpp
/// @brief   地形レシピの保存・読込と設定の収集・復元の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainRecipeSection.hpp"
#include "TerrainFlowSection.hpp"
#include "TerrainMapsSection.hpp"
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

OpData TerrainRecipeSection::Capture(const scene::TerrainComponent* terrain, const TerrainMapsSection& mapSection, const TerrainFlowSection& flowSection)
{
    auto recipe = OpData::MakeObject();
    auto common = OpData::MakeObject();
    common.Set("includeNeighbors", mapSection.m_mapIncludeNeighbors);
    common.Set("flowSize", mapSection.m_mapSettings.flowRegion.size);
    auto flow = common;
    const auto& bed = flowSection.m_flowCarve.bed;
    flow.Set("minArea", flowSection.m_flowCarve.minArea);
    flow.Set("depthScale", flowSection.m_flowCarve.depthScale);
    flow.Set("bankWidth", bed.bankWidth);
    flow.Set("maxCut", bed.maxCut);
    flow.Set("gentleGrade", bed.gentleGrade);
    flow.Set("depositHeight", bed.depositHeight);
    flow.Set("rockLayer", bed.bankLayer);
    flow.Set("gravelLayer", bed.gentleBankLayer);
    flow.Set("protectedLayer", bed.protectedLayer);
    flow.Set("waterMaterial", flowSection.m_flowWaterMaterial);
    flow.Set("buildWaterfalls", flowSection.m_flowBuildWaterfalls);
    flow.Set("waterfallMinDrop", flowSection.m_flowWaterfallDrop);
    flow.Set("waterfallMinGrade", flowSection.m_flowWaterfallGrade);
    recipe.Set("flow", std::move(flow));

    common.Set("resolution", mapSection.m_mapSettings.resolution);
    common.Set("radius", mapSection.m_mapSettings.radius);
    common.Set("flowFullArea", mapSection.m_mapSettings.flowFullArea);
    auto materials = common;
    materials.Set("strength", flowSection.m_naturalStrength);
    materials.Set("protectedThreshold", flowSection.m_naturalProtectedThreshold);
    materials.Set("protectionMask", flowSection.m_naturalProtectionMask);
    auto layers = OpData::MakeArray();
    for (const int layer : flowSection.m_naturalProtectedLayers)
        if (layer >= 0 && std::none_of(layers.AsArray().begin(), layers.AsArray().end(),
            [&](const auto& value) { return value.AsInt() == layer; })) {
            layers.Push(layer);
        }
    materials.Set("protectedLayers", std::move(layers));
    auto rules = OpData::MakeArray();
    for (const auto& rule : flowSection.m_naturalMaterials) {
        if (rule.layer < 0 || (terrain && rule.layer >= terrain->LayerCount())) {
            continue;
        }
        auto entry = OpData::MakeObject(), preferences = OpData::MakeArray();
        for (float preference : rule.preferences) {
            preferences.Push(preference);
        }
        entry.Set("layer", rule.layer);
        entry.Set("weight", rule.weight);
        entry.Set("preferences", std::move(preferences));
        rules.Push(std::move(entry));
    }
    materials.Set("rules", std::move(rules));
    recipe.Set("materials", std::move(materials));

    auto habitat = common;
    habitat.Set("channel", "Density");
    habitat.Set("density", mapSection.m_mapSettings.density);
    for (std::size_t i = 0; i < mapSection.m_mapSettings.preferences.size(); ++i) {
        habitat.Set(TERRAIN_MAP_NAMES[i], mapSection.m_mapSettings.preferences[i]);
    }
    habitat.Set("patchScale", mapSection.m_habitat.patchScale);
    habitat.Set("patchMin", mapSection.m_habitat.patchMin);
    habitat.Set("patchMax", mapSection.m_habitat.patchMax);
    habitat.Set("patchSeed", mapSection.m_habitat.seed);
    habitat.Set("avoidWater", mapSection.m_habitat.avoidWater);
    habitat.Set("waterMin", mapSection.m_habitat.water.minimum);
    habitat.Set("waterMax", mapSection.m_habitat.water.maximum);
    habitat.Set("waterFade", mapSection.m_habitat.water.fade);
    habitat.Set("pathLayer", mapSection.m_habitat.pathLayer);
    habitat.Set("pathMin", mapSection.m_habitat.path.minimum);
    habitat.Set("pathMax", mapSection.m_habitat.path.maximum);
    habitat.Set("pathFade", mapSection.m_habitat.path.fade);
    recipe.Set("habitat", std::move(habitat));
    return recipe;
}

void TerrainRecipeSection::Restore(const OpData& recipe, TerrainMapsSection& mapSection, TerrainFlowSection& flowSection)
{
    const auto number = [](const OpData& data) { return data.IsInt() ? static_cast<float>(data.AsInt64()) : data.AsFloat(); };
    const auto read = [&](const OpData& section, const char* key, auto& output) {
        if (const auto* value = section.Find(key)) {
            using Value = std::remove_reference_t<decltype(output)>;
            if constexpr (std::is_same_v<Value, bool>) {
                output = value->AsBool(output);
            } else if constexpr (std::is_same_v<Value, int>) {
                output = value->AsInt(output);
            } else if constexpr (std::is_same_v<Value, float>) {
                output = number(*value);
            }
        }
    };
    for (const auto* group : {"flow", "materials", "habitat"}) {
        if (const auto* settings = recipe.Find(group)) {
            read(*settings, "includeNeighbors", mapSection.m_mapIncludeNeighbors);
            read(*settings, "flowSize", mapSection.m_mapSettings.flowRegion.size);
            read(*settings, "resolution", mapSection.m_mapSettings.resolution);
            read(*settings, "radius", mapSection.m_mapSettings.radius);
            read(*settings, "flowFullArea", mapSection.m_mapSettings.flowFullArea);
        }
    }
    mapSection.m_flowCustomCenter = false;
    if (const auto* flow = recipe.Find("flow")) {
        auto& bed = flowSection.m_flowCarve.bed;
        read(*flow, "minArea", flowSection.m_flowCarve.minArea);
        read(*flow, "depthScale", flowSection.m_flowCarve.depthScale);
        read(*flow, "bankWidth", bed.bankWidth);
        read(*flow, "maxCut", bed.maxCut);
        read(*flow, "gentleGrade", bed.gentleGrade);
        read(*flow, "depositHeight", bed.depositHeight);
        read(*flow, "rockLayer", bed.bankLayer);
        read(*flow, "gravelLayer", bed.gentleBankLayer);
        read(*flow, "protectedLayer", bed.protectedLayer);
        if (const auto* value = flow->Find("waterMaterial")) {
            strncpy_s(flowSection.m_flowWaterMaterial, value->AsString().c_str(), _TRUNCATE);
        }
        flowSection.m_flowBuildWaterfalls = false;
        flowSection.m_flowWaterfallDrop = DEFAULT_WATERFALL_DROP;
        flowSection.m_flowWaterfallGrade = DEFAULT_WATERFALL_GRADE;
        read(*flow, "buildWaterfalls", flowSection.m_flowBuildWaterfalls);
        read(*flow, "waterfallMinDrop", flowSection.m_flowWaterfallDrop);
        read(*flow, "waterfallMinGrade", flowSection.m_flowWaterfallGrade);
        flowSection.m_flowBuildWater = true;
    }
    if (const auto* materials = recipe.Find("materials")) {
        read(*materials, "strength", flowSection.m_naturalStrength);
        read(*materials, "protectedThreshold", flowSection.m_naturalProtectedThreshold);
        if (const auto* value = materials->Find("protectionMask")) {
            strncpy_s(flowSection.m_naturalProtectionMask, value->AsString().c_str(), _TRUNCATE);
        }
        if (const auto* layers = materials->Find("protectedLayers")) {
            flowSection.m_naturalProtectedLayers.clear();
            for (const auto& layer : layers->AsArray()) {
                flowSection.m_naturalProtectedLayers.push_back(layer.AsInt());
            }
            if (flowSection.m_naturalProtectedLayers.empty()) {
                flowSection.m_naturalProtectedLayers.push_back(-1);
            }
        }
        if (const auto* rules = materials->Find("rules")) {
            flowSection.m_naturalMaterials.clear();
            for (const auto& entry : rules->AsArray()) {
                auto& rule = flowSection.m_naturalMaterials.emplace_back();
                read(entry, "layer", rule.layer);
                read(entry, "weight", rule.weight);
                if (const auto* preferences = entry.Find("preferences"))
                    for (std::size_t i = 0; i < rule.preferences.size() && i < preferences->AsArray().size(); ++i) {
                        rule.preferences[i] = number(preferences->AsArray()[i]);
                    }
            }
        }
    }
    if (const auto* habitat = recipe.Find("habitat")) {
        read(*habitat, "density", mapSection.m_mapSettings.density);
        for (std::size_t i = 0; i < mapSection.m_mapSettings.preferences.size(); ++i) {
            read(*habitat, TERRAIN_MAP_NAMES[i], mapSection.m_mapSettings.preferences[i]);
        }
        read(*habitat, "patchScale", mapSection.m_habitat.patchScale);
        read(*habitat, "patchMin", mapSection.m_habitat.patchMin);
        read(*habitat, "patchMax", mapSection.m_habitat.patchMax);
        read(*habitat, "patchSeed", mapSection.m_habitat.seed);
        read(*habitat, "avoidWater", mapSection.m_habitat.avoidWater);
        read(*habitat, "waterMin", mapSection.m_habitat.water.minimum);
        read(*habitat, "waterMax", mapSection.m_habitat.water.maximum);
        read(*habitat, "waterFade", mapSection.m_habitat.water.fade);
        read(*habitat, "pathLayer", mapSection.m_habitat.pathLayer);
        read(*habitat, "pathMin", mapSection.m_habitat.path.minimum);
        read(*habitat, "pathMax", mapSection.m_habitat.path.maximum);
        read(*habitat, "pathFade", mapSection.m_habitat.path.fade);
    }
    flowSection.ClearPreview();
    mapSection.ClearPreview();
}

void TerrainRecipeSection::Draw(EditorContext& context, scene::GameObject* target, TerrainMapsSection& maps, TerrainFlowSection& flow)
{
    if (!ImGui::TreeNode(LOC("Terrain Recipe"))) {
        return;
    }
    TerrainToolPathField("##TerrainRecipePath", m_terrainRecipePath, sizeof(m_terrainRecipePath));
    OpArgs args;
    args.Set("path", std::string(m_terrainRecipePath));
    if (target) {
        args.Set("node", target->instanceId);
    }
    ImGui::BeginDisabled(m_terrainRecipePath[0] == '\0');
    if (ImGui::Button(LOC("Save Recipe"))) {
        args.Set("recipe", Capture(target ? target->GetComponent<scene::TerrainComponent>() : nullptr, maps, flow));
        m_terrainRecipeStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.recipe.save", args));
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Load Recipe"))) {
        const auto result = InvokeOperator(context, "terrain.recipe.load", args);
        m_terrainRecipeStatus = TerrainToolOpStatus(result);
        if (result.ok)
            if (const auto* recipe = result.data.Find("recipe")) {
                Restore(*recipe, maps, flow);
            }
    }
    ImGui::EndDisabled();
    TerrainToolStatus(m_terrainRecipeStatus);
    ImGui::TreePop();
}

} // namespace fbzz::editor
