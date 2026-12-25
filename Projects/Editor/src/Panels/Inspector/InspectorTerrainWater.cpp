/// @file    InspectorTerrainWater.cpp
/// @brief   Terrain / Water 系 Component の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include "InspectorCommon.hpp"
#include "InspectorTerrainWaterState.hpp"
#include "InspectorUI.hpp"
#include "../../Material/MaterialAuthoringEditing.hpp"
#include <Tools/TerrainAuthoring.hpp>
#include <Tools/WorldAuthoring.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

enum class NatureInspection { RELIEF, RIVER, SEAM };

void DrawNatureRules(scene::GameObject& owner, EditorContext& context, TerrainWaterInspectorState& inspectorState, NatureInspection kind)
{
    const bool river = kind == NatureInspection::RIVER;
    const bool seam = kind == NatureInspection::SEAM;
    const char* opId = "terrain.relief.validate";
    const char* title = "Terrain Relief Rules";
    const char* validateLabel = "Validate Terrain";
    if (seam) {
        opId = "terrain.seam.validate";
        title = "Terrain Seam Rules";
        validateLabel = "Validate Seam";
    } else if (river) {
        opId = "terrain.river.validate";
        title = "River Nature Rules";
        validateLabel = "Validate River";
    }
    const auto* op = context.operators ? context.operators->Find(opId) : nullptr;
    if (!op || !context.activeScene || !ImGui::TreeNode(LOC(title))) {
        return;
    }

    auto& state = seam ? inspectorState.seam : river ? inspectorState.river : inspectorState.relief;
    const auto generation = context.activeScene->GetRenderSceneGeneration();
    if (state.sceneGeneration != generation || state.node != owner.instanceId) {
        state = {};
        state.sceneGeneration = generation;
        state.node = owner.instanceId;
        state.args.Set("node", state.node);
    }

    for (const auto& param : op->params) {
        const auto* initial = std::get_if<float>(&param.defaultValue);
        if (!initial) {
            continue;
        }
        float value = state.args.GetFloat(param.name, *initial);
        if (ImGui::DragFloat(param.desc.c_str(), &value, 0.05f, param.minValue, param.maxValue,
                "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
            state.args.Set(param.name, value);
            state.inspected = false;
        }
    }

    const auto* target = state.target.empty() ? nullptr : context.activeScene->FindByGuid(state.target);
    if (river || seam) {
        const char* defaultLabel = seam ? LOCT("Select adjacent terrain") : LOCT("Open end");
        const char* label = target ? target->name.c_str() : state.target.empty() ? defaultLabel : "Missing target";
        if (ImGui::BeginCombo(seam ? LOC("Neighbor") : LOC("Outlet"), label)) {
            const auto select = [&](std::string id) {
                state.target = std::move(id);
                state.args.Set(seam ? "neighbor" : "outlet", state.target);
                state.inspected = false;
            };
            const auto choice = [&](const scene::GameObject& node) {
                ImGui::PushID(node.instanceId.c_str());
                if (ImGui::Selectable(node.name.c_str(), state.target == node.instanceId)) {
                    select(node.instanceId);
                }
                ImGui::PopID();
            };
            if (ImGui::Selectable(defaultLabel, state.target.empty())) {
                select({});
            }
            if (seam) {
                for (auto id : context.activeScene->GetEntities<scene::TerrainComponent>()) {
                    const auto* node = context.activeScene->GetGameObject(id);
                    const auto* terrain = context.activeScene->GetComponent<scene::TerrainComponent>(id);
                    if (node && node != &owner && node->activeInHierarchy() && terrain && terrain->enabled) {
                        choice(*node);
                    }
                }
            } else {
                for (auto id : context.activeScene->GetEntities<scene::WaterComponent>()) {
                    const auto* node = context.activeScene->GetGameObject(id);
                    const auto* water = context.activeScene->GetComponent<scene::WaterComponent>(id);
                    if (node && node->activeInHierarchy() && water && water->enabled
                        && !IsRiverSurface(water->surfaceShape)) {
                        choice(*node);
                    }
                }
            }
            ImGui::EndCombo();
        }
    }

    ImGui::BeginDisabled(seam && !target);
    if (ImGui::Button(LOC(validateLabel))) {
        state.lastResult = InvokeOperator(context, op->id, state.args);
        state.inspected = true;
    }
    if (seam) {
        ImGui::SameLine();
        if (ImGui::Button(LOC("Blend Selected Terrain"))) {
            OpArgs blend;
            blend.Set("node", state.node);
            blend.Set("neighbor", state.target);
            auto result = InvokeOperator(context, "terrain.seam.blend", blend);
            state.lastResult = result.ok ? InvokeOperator(context, op->id, state.args) : std::move(result);
            state.inspected = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Blend the selected side by up to 8 m over 6 rows. One Undo."));
        }
    }
    ImGui::EndDisabled();
    if (state.inspected) {
        const auto& result = state.lastResult;
        if (!result.ok) {
            widgets::TextWrapped("%s", OperatorFailureReason(result).c_str());
        } else {
            const int count = result.data.Find("issueCount")->AsInt();
            ImGui::Text(LOCT("Last check: %d issue(s), %d sample(s)"), count, result.data.Find("sampleCount")->AsInt());
            if (const auto* maximum = result.data.Find("maxDifferenceMeters")) {
                ImGui::Text(LOCT("Max height step: %.3f m"), maximum->AsDouble());
            }
            if (const auto* maximum = result.data.Find("maxCrossSlopeDifferenceDegrees")) {
                ImGui::Text(LOCT("Max slope break: %.2f deg (%d samples)"), maximum->AsDouble(), result.data.Find("slopeSampleCount")->AsInt());
            }
            const auto& issues = result.data.Find("issues")->AsArray();
            for (const auto& issue : issues) {
                const auto position = issue.Find("position")->AsVec3();
                const auto* difference = issue.Find("differenceMeters");
                ImGui::Text("%s (%.2f, %.2f, %.2f)", issue.Find("code")->AsString().c_str(), position.x, position.y, position.z);
                if (const auto* rate = issue.Find("rate")) {
                    ImGui::SameLine();
                    ImGui::Text("%.2f m/m", rate->AsDouble());
                } else if (const auto* slope = issue.Find("slopeDegrees")) {
                    ImGui::SameLine();
                    ImGui::Text(LOCT("%.1f deg"), slope->AsDouble());
                } else if (difference) {
                    ImGui::SameLine();
                    ImGui::Text("%.2f m", difference->AsDouble());
                }
            }
            if (result.data.Find("truncated")->AsBool()) {
                ImGui::TextDisabled(LOCT("Showing the first %zu issues."), issues.size());
            }
        }
    }
    ImGui::TreePop();
}

bool TerrainInspectorValuesEqual(const scene::TerrainComponent& first, const scene::TerrainComponent& second)
{
    return first.farLodDistance == second.farLodDistance && TerrainAuthoringValuesEqual(first, second);
}

std::unique_ptr<ICommand> MakeTerrainInspectorCommand(scene::GameObject& owner, EditorContext& context,
    scene::TerrainComponent before, const scene::TerrainComponent& after)
{
    const auto snapshots = std::make_shared<std::pair<scene::TerrainComponent, scene::TerrainComponent>>(
        std::move(before), after);
    auto* scene = context.activeScene;
    const auto generation = scene->GetRenderSceneGeneration();
    const auto lifetime = scene->GetComponentLifetime<scene::TerrainComponent>(owner.GetID());
    const bool editedAssetPath = snapshots->first.terrainAssetPath != snapshots->second.terrainAssetPath;
    const auto apply = [&context, scene, generation, lifetime, guid = owner.instanceId, editedAssetPath](
        const scene::TerrainComponent& values, const scene::TerrainComponent& expected, std::string& reason) {
        if (context.activeScene != scene || scene->GetRenderSceneGeneration() != generation) {
            reason = "The terrain edit scene changed.";
            return false;
        }
        auto* target = scene->FindByGuid(guid);
        auto* terrain = target ? target->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!terrain || scene->GetComponentLifetime<scene::TerrainComponent>(target->GetID()) != lifetime
            || !TerrainInspectorValuesEqual(*terrain, expected)
            || (editedAssetPath && terrain->terrainAssetPath != expected.terrainAssetPath)) {
            reason = "The terrain inspector edit target changed.";
            return false;
        }
        ApplyTerrainAuthoringSnapshot(*terrain, values, true);
        if (editedAssetPath) {
            terrain->terrainAssetPath = values.terrainAssetPath;
        }
        terrain->materialParamDirty = true;
        if (context.markSceneDirty) {
            context.markSceneDirty();
        }
        reason.clear();
        return true;
    };
    return std::make_unique<CheckedLambdaCommand>("Change Terrain", [apply, snapshots](std::string& reason) { return apply(snapshots->second, snapshots->first, reason); }, [apply, snapshots](std::string& reason) { return apply(snapshots->first, snapshots->second, reason); });
}

/// @note Terrain の配列は最初の変更直前だけ保存し、ドラッグ終了まで同じ Undo 操作にまとめる。
class TerrainInspectorEdit {
public:
    TerrainInspectorEdit(scene::GameObject& object, EditorContext& context, scene::TerrainComponent& terrain,
                         TerrainInspectorEditState& state)
        : m_object(object), m_context(context), m_terrain(terrain), m_state(state)
    {
        const uint64_t generation = context.activeScene ? context.activeScene->GetRenderSceneGeneration() : 0;
        const auto lifetime = context.activeScene
            ? context.activeScene->GetComponentLifetime<scene::TerrainComponent>(object.GetID()) : 0;
        if (!CanRecordEditorUndo(context) || state.scene != context.activeScene
            || state.sceneGeneration != generation || state.id != object.GetID()
            || state.lifetime != lifetime || state.undo != context.undoStack) {
            state.before.reset();
        }
        state.scene = context.activeScene;
        state.sceneGeneration = generation;
        state.id = object.GetID();
        state.lifetime = lifetime;
        state.undo = context.undoStack;
    }
    ~TerrainInspectorEdit()
    {
        auto& state = m_state;
        if (state.before && (state.activeId == 0 || state.activeId != ImGui::GetActiveID())) {
            Commit();
        }
    }
    template<typename ChangeFn>
    void Change(ChangeFn change)
    {
        auto& state = m_state;
        const ImGuiID activeId = ImGui::GetActiveID();
        if (state.before && state.activeId != activeId) {
            Commit();
        }
        if (!state.before && CanRecordEditorUndo(m_context)) {
            state.before = std::make_unique<scene::TerrainComponent>(m_terrain);
            state.activeId = activeId;
        }
        change();
    }
private:
    void Commit()
    {
        auto& state = m_state;
        auto before = std::move(state.before);
        if (!before || !m_context.activeScene) {
            return;
        }
        if (TerrainInspectorValuesEqual(*before, m_terrain) && before->terrainAssetPath == m_terrain.terrainAssetPath) {
            return;
        }
        std::vector<scene::WorldCellBounds> pcgBounds;
        CollectTerrainPcgBounds(m_object, *before, m_terrain, pcgBounds);
        auto command = MakeTerrainInspectorCommand(m_object, m_context, std::move(*before), m_terrain);
        OpContext opContext{m_context, *m_context.undoStack};
        m_context.undoStack->Push(RefreshTerrainPcg(opContext, pcgBounds, std::move(command)));
        if (m_context.markSceneDirty) {
            m_context.markSceneDirty();
        }
    }
    scene::GameObject& m_object;
    EditorContext& m_context;
    scene::TerrainComponent& m_terrain;
    TerrainInspectorEditState& m_state;
};

} // namespace

void DrawTerrainWaterInspectors(scene::GameObject* go, EditorContext& ctx, TerrainWaterInspectorState& inspectorState, std::any& m_componentClipboard, const std::type_info*& m_componentClipboardType)
{
    DrawComponentSection<scene::TerrainComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Terrain",
        [go, &inspectorState](scene::TerrainComponent& tc, EditorContext& ctx) {
            TerrainInspectorEdit edit(*go, ctx, tc, inspectorState.terrainEdit);
            ImGui::SeparatorText(LOC("Asset"));
            {
                std::string assetPath = tc.terrainAssetPath;
                if (property::AssetPathField("Asset Path", assetPath, ".terrain", ctx.projectRoot)) {
                    edit.Change([&] { tc.terrainAssetPath = std::move(assetPath); });
                }

                // ファイルの読み書きと Undo は Operator が行う。ここはボタンから呼ぶだけ。
                OpArgs assetArgs;
                assetArgs.Set("node", go->instanceId);
                if (tc.terrainAssetPath.empty()) {
                    if (ImGui::Button(LOC("Create Terrain Asset"))) {
                        RunOperator(ctx, "terrain.asset.create", assetArgs);
                    }
                } else {
                    if (ImGui::Button(LOC("Save Asset"))) {
                        RunOperator(ctx, "terrain.asset.save", assetArgs);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(LOC("Load Asset"))) {
                        RunOperator(ctx, "terrain.asset.load", assetArgs);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(LOC("Unlink"))) {
                        edit.Change([&] { tc.terrainAssetPath.clear(); });
                    }
                }
            }

            ImGui::SeparatorText(LOC("Grid"));
            // ドラッグ終了時だけ Resize() し、毎フレームのチャンク再構築と heightData のサイズ不整合を防ぐ。
            {
                int cols = (inspectorState.terrainPendingCols >= 2) ? inspectorState.terrainPendingCols : tc.columns;
                property::DragInt("Columns", &cols, 1.0f, 2, 4097);
                if (ImGui::IsItemActive()) {
                    inspectorState.terrainPendingCols = cols;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    if (inspectorState.terrainPendingCols >= 2 && inspectorState.terrainPendingCols != tc.columns) {
                        edit.Change([&] { tc.Resize(inspectorState.terrainPendingCols, tc.rows); });
                    }
                    tc.heightDirty = tc.splatDirty = tc.colliderDirty = true;
                    inspectorState.terrainPendingCols = -1;
                }
            }
            {
                int rows = (inspectorState.terrainPendingRows >= 2) ? inspectorState.terrainPendingRows : tc.rows;
                property::DragInt("Rows", &rows, 1.0f, 2, 4097);
                if (ImGui::IsItemActive()) {
                    inspectorState.terrainPendingRows = rows;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    if (inspectorState.terrainPendingRows >= 2 && inspectorState.terrainPendingRows != tc.rows) {
                        edit.Change([&] { tc.Resize(tc.columns, inspectorState.terrainPendingRows); });
                    }
                    tc.heightDirty = tc.splatDirty = tc.colliderDirty = true;
                    inspectorState.terrainPendingRows = -1;
                }
            }
            // CellSize / MaxHeight はサイズ変化なし。ドラッグ終了時のみ再構築して FPS スパイクを防ぐ。
            float cellSize = tc.cellSize;
            if (property::DragFloat("Cell Size", &cellSize, 0.01f, 0.01f, 100.0f)) {
                edit.Change([&] { tc.cellSize = cellSize; });
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                tc.heightDirty = true;
            }
            float maxHeight = tc.maxHeight;
            if (property::DragFloat("Max Height", &maxHeight, 0.5f, 0.5f, 1000.0f)) {
                edit.Change([&] { tc.maxHeight = maxHeight; });
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                tc.heightDirty = true;
            }
            int chunkSize = tc.chunkSize;
            if (property::DragInt("Chunk Size", &chunkSize, 1.0f, 8, 256)) {
                edit.Change([&] { tc.chunkSize = chunkSize; });
            }
            float farLodDistance = tc.farLodDistance;
            if (property::InputFloat("Far LOD Distance (m)", &farLodDistance, 100.0f, 500.0f, "%.1f")) {
                edit.Change([&] { tc.farLodDistance = std::isfinite(farLodDistance) ? std::max(0.0f, farLodDistance) : 0.0f; });
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", LOCT("0 disables the additional far LOD. This affects rendering only."));
            }

            // スプラットの番号付け替えと dirty 要求は TerrainComponent、Undo は前後スナップショットが持つ。
            /// @see Docs/design/terrain-layers.md
            ImGui::SeparatorText(LOC("Layer Materials"));
            float heightBlendDepth = tc.heightBlendDepth;
            if (property::SliderFloat("Height Blend Depth", &heightBlendDepth, 0.01f, 1.0f, "%.2f")) {
                edit.Change([&] { tc.heightBlendDepth = heightBlendDepth; tc.RequestMaterialRebuild(); });
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Width by which higher layers push out the boundary in height blending.\n"
                                       "Has no effect when the Height Blend of each layer's .mat is 0."));
            int pendingMoveFrom = -1;
            int pendingMoveTo   = -1;
            int pendingRemove   = -1;
            const int layerCount = tc.LayerCount();
            for (int li = 0; li < layerCount; ++li) {
                ImGui::PushID(li);
                const std::string layerLabel = "Layer " + std::to_string(li);
                std::string materialPath = tc.layerMaterials[li];
                if (property::AssetPathField(layerLabel.c_str(), materialPath, ".mat", ctx.projectRoot)) {
                    edit.Change([&] { tc.layerMaterials[li] = std::move(materialPath); tc.RequestSplatRebuild(); });
                }

                ImGui::BeginDisabled(li == 0);
                if (ImGui::SmallButton(LOC("Up"))) {
                    pendingMoveFrom = li;
                    pendingMoveTo = li - 1;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(li + 1 >= layerCount);
                if (ImGui::SmallButton(LOC("Down"))) {
                    pendingMoveFrom = li;
                    pendingMoveTo = li + 1;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(layerCount <= 1);
                if (ImGui::SmallButton(LOC("Remove"))) {
                    pendingRemove = li;
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip(LOCT("Deletes the layer. This layer's paint is redistributed among the remaining layers."));
                }

                if (!tc.layerMaterials[li].empty()) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton(LOC("Clear"))) {
                        edit.Change([&] { tc.layerMaterials[li].clear(); tc.splatDirty = true; });
                    }
                    const std::string capturedMaterialPath = tc.layerMaterials[li];
                    scene::Scene* capturedScene = ctx.activeScene;
                    const uint64_t capturedGeneration = capturedScene ? capturedScene->GetRenderSceneGeneration() : 0;
                    const std::string capturedOwner = go->instanceId;
                    const auto resolveTerrain = [&]() -> scene::TerrainComponent* {
                        if (!capturedScene || ctx.activeScene != capturedScene
                            || capturedScene->GetRenderSceneGeneration() != capturedGeneration) {
                            return nullptr;
                        }
                        auto* owner = capturedScene->FindByGuid(capturedOwner);
                        return owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
                    };
                    const auto matHandle = asset::AssetManager::Load<asset::MaterialAsset>(capturedMaterialPath);
                    if (auto materialEdit = material_edit_detail::BeginAssetEdit(matHandle)) {
                        const auto beforeTextures = materialEdit->Draft().textures;
                        const auto flags = DrawTerrainLayerMaterialInspector(materialEdit->Draft());
                        const bool textureChanged = beforeTextures != materialEdit->Draft().textures;
                        const auto result = material_edit_detail::FinishAssetEdit(matHandle, *materialEdit);
                        if (result == material_edit_detail::CommitResult::COMMITTED) {
                            if (auto* liveTerrain = resolveTerrain()) {
                                if (flags.textureDirty || textureChanged) {
                                    liveTerrain->splatDirty = true;
                                }
                                liveTerrain->materialParamDirty = true;
                            }
                            if (ctx.markSceneDirty) {
                                ctx.markSceneDirty();
                            }
                        }
                        ImGui::BeginDisabled(result == material_edit_detail::CommitResult::CONFLICT);
                        if (ImGui::Button(LOC("Save .mat"))) {
                            // 保存はファイルを書く Operator に任せる。Inspector は書き込まない。
                            OpArgs saveArgs;
                            saveArgs.Set("path", capturedMaterialPath);
                            RunOperator(ctx, "material.asset.save", saveArgs);
                        }
                        ImGui::EndDisabled();
                    } else {
                        ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f),
                                           LOCT("Missing: %s"), capturedMaterialPath.c_str());
                    }
                } else if (const char* defaultPath = DefaultTerrainLayerMaterialPath(li); defaultPath[0] != '\0') {
                    if (ImGui::Button(LOC("Use Default"))) {
                        edit.Change([&] { tc.SetLayerMaterial(li, defaultPath); });
                    }
                }
                ImGui::PopID();
                ImGui::Spacing();
            }
            // ループ中に並びを変えると添字と PushID がずれるので、押された操作は描画後に 1 つだけ当てる。
            if (pendingRemove >= 0) {
                edit.Change([&] { tc.RemoveLayer(pendingRemove); });
            } else if (pendingMoveFrom >= 0) {
                edit.Change([&] { tc.MoveLayer(pendingMoveFrom, pendingMoveTo); });
            }

            ImGui::BeginDisabled(tc.LayerCount() >= scene::TERRAIN_MAX_LAYERS);
            if (ImGui::Button(LOC("Add Layer"))) {
                edit.Change([&] { tc.AddLayer(DefaultTerrainLayerMaterialPath(tc.LayerCount())); });
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled(LOCT("%d layers"), tc.LayerCount());

            ImGui::SeparatorText(LOC("Holes"));
            const size_t holeCount = tc.CountHoles();
            ImGui::Text(LOCT("Hole Cells: %zu"), holeCount);
            ImGui::SameLine();
            ImGui::BeginDisabled(holeCount == 0);
            if (ImGui::Button(LOC("Clear Holes"))) {
                edit.Change([&] { tc.holeData.clear(); tc.RequestHoleRebuild(); });
            }
            ImGui::EndDisabled();

            ImGui::SeparatorText(LOC("Heightmap"));
            if (tc.heightData.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.1f, 1.0f), "%s", LOCT("Not initialized"));
                ImGui::SameLine();
            }
            if (ImGui::Button(LOC("Initialize Flat"))) {
                edit.Change([&] {
                    tc.InitFlat(0.0f);
                    tc.heightDirty = tc.splatDirty = tc.colliderDirty = true;
                });
            }

            ImGui::SeparatorText(LOC("Collider"));
            if (ImGui::Button(LOC("Rebuild Collider Now"))) {
                tc.colliderDirty = true;
            }

            ImGui::SeparatorText(LOC("Info"));
            ImGui::Text(LOCT("Vertices : %d"), tc.columns * tc.rows);
            ImGui::Text(LOCT("Triangles: %d"), (tc.columns - 1) * (tc.rows - 1) * 2);
            ImGui::TextColored(tc.heightDirty   ? ImVec4{1,0.5f,0.2f,1} : ImVec4{0.5f,1,0.5f,1},
                               LOCT("Height Dirty : %s"), tc.heightDirty   ? LOCT("Yes") : LOCT("No"));
            ImGui::TextColored(tc.colliderDirty ? ImVec4{1,0.5f,0.2f,1} : ImVec4{0.5f,1,0.5f,1},
                               LOCT("Collider Dirty: %s"), tc.colliderDirty ? LOCT("Yes") : LOCT("No"));
            DrawNatureRules(*go, ctx, inspectorState, NatureInspection::RELIEF);
            DrawNatureRules(*go, ctx, inspectorState, NatureInspection::SEAM);
        });

    DrawComponentSection<scene::WaterComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Water",
        [go, &inspectorState](scene::WaterComponent& water, EditorContext& ctx) {
            if (water.zoneOwner.IsValid()) {
                const auto* owner = go && go->GetScene() ? go->GetScene()->GetGameObject(water.zoneOwner) : nullptr;
                ImGui::TextDisabled(LOCT("Water Zone: %s"), owner ? owner->name.c_str() : LOCT("(missing)"));
                widgets::TextWrapped(LOCT("The connected waves, material, and buoyancy coefficient are used from the Zone's parent. This Water's settings return when the Zone is detached."));
            } else if (water.zoneSnapshot) {
                ImGui::TextDisabled("%s", LOCT("Connected water surface"));
                if (scene::WaterSurfaceGeometry(water)->meshQualityLimited) {
                    widgets::NoteText(LOCT("The shared water surface detail has reached its upper limit."));
                }
            }
            // 色・波・環境風への反応・水流の正本は .mat にあり、その Inspector で編集する。
            ImGui::SeparatorText(LOC("Water Type (.mat)"));
            {
                const std::string current = NormalizeAssetPath(water.materialPath);
                const auto presets = WaterMaterialPresets();
                const float spacing = ImGui::GetStyle().ItemSpacing.x;
                const float count = static_cast<float>(presets.size());
                const float buttonW = (ImGui::GetContentRegionAvail().x - spacing * (count - 1.0f)) / count;
                for (size_t i = 0; i < presets.size(); ++i) {
                    const WaterMaterialPreset& preset = presets[i];
                    if (i > 0) {
                        ImGui::SameLine();
                    }
                    const bool active = current == preset.path;
                    if (active) {
                        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(ThemeColor::Secondary));
                    }
                    if (ImGui::Button(LOC(preset.label), { buttonW, 0.0f }) && !active) {
                        water.materialPath = preset.path;
                        water.texDirty = true;
                        water.foamDirty = true;
                    }
                    if (active) {
                        ImGui::PopStyleColor();
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        ImGui::SetTooltip("%s\n%s", LOCT(preset.tooltip), preset.path);
                    }
                }
            }
            // 変更時はテクスチャ・フォームキャッシュを無効化してレンダーパスに再ロードさせる。
            if (property::AssetPathField("Material (.mat)", water.materialPath, ".mat", ctx.projectRoot)) {
                water.texDirty = true;
                water.foamDirty = true;
            }
            if (water.materialPath.empty()) {
                widgets::NoteText(LOCT("(no material — built-in ocean waves, default look)"));
            }

            ImGui::Spacing();
            ImGui::SeparatorText(LOC("Surface Shape"));
            int surfaceShape = static_cast<int>(water.surfaceShape);
            const auto initializeSpline = [&water]() {
                water.splinePoints.clear();
                if (IsLakeSurface(water.surfaceShape)) {
                    water.splinePoints = {
                        {1, {-10.0f, 0.0f, -10.0f}, 6.0f, 2.0f, 0.0f},
                        {2, { 10.0f, 0.0f, -10.0f}, 6.0f, 2.0f, 0.0f},
                        {3, { 10.0f, 0.0f,  10.0f}, 6.0f, 2.0f, 0.0f},
                        {4, {-10.0f, 0.0f,  10.0f}, 6.0f, 2.0f, 0.0f}};
                } else if (IsRiverSurface(water.surfaceShape)) {
                    water.splinePoints = {
                        {1, {-10.0f,  0.0f, 0.0f}, 6.0f, 2.0f, 1.0f},
                        {2, {  0.0f, -0.5f, 2.0f}, 6.0f, 2.0f, 1.0f},
                        {3, { 10.0f, -1.0f, 0.0f}, 6.0f, 2.0f, 1.0f}};
                }
                water.meshDirty = water.foamDirty = true;
            };
            if (property::Combo("Shape", &surfaceShape, scene::WATER_SURFACE_SHAPE_NAMES.names, 3)) {
                water.surfaceShape = static_cast<scene::WaterSurfaceShape>(surfaceShape);
                if (scene::ControlPointTraitsOf(water).inlineNumeric && water.splinePoints.empty()) {
                    initializeSpline();
                }
                water.meshDirty = water.foamDirty = true;
            }
            const bool splineShape = IsSplineSurface(water.surfaceShape);
            if (splineShape) {
                int samples = static_cast<int>(water.splineSamplesPerSegment);
                if (property::SliderInt("Curve Detail", &samples, 1, 64)) {
                    water.splineSamplesPerSegment = static_cast<uint32_t>(samples);
                    water.meshDirty = water.foamDirty = true;
                }
                if (property::DragFloat("Surface Detail Size", &water.splineMeshCellSize, 0.05f, 0.05f, 100.0f, "%.2f m")) {
                    water.meshDirty = true;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip(LOCT("Vertex spacing inside the water surface. Smaller values draw finer waves.\n"
                                           "The wave height evaluated by physics does not change."));
                }
                if (scene::ControlPointTraitsOf(water).inlineNumeric) {
                if (ImGui::Button(LOC("Reset Shape"))) {
                    initializeSpline();
                }
                if (IsLakeSurface(water.surfaceShape) && !water.splinePoints.empty()) {
                    float lakeHeight = water.splinePoints.front().localPosition.y;
                    if (property::DragFloat("Surface Height", &lakeHeight, 0.1f)) {
                        for (auto& point : water.splinePoints) {
                            point.localPosition.y = lakeHeight;
                        }
                        water.meshDirty = water.foamDirty = true;
                    }
                }
                int removePoint = -1;
                for (size_t i = 0; i < water.splinePoints.size(); ++i) {
                    auto& point = water.splinePoints[i];
                    ImGui::PushID(static_cast<int>(i));
                    const auto label = "Point " + std::to_string(i + 1);
                    if (ImGui::TreeNode(label.c_str())) {
                        bool changed = false;
                        if (IsLakeSurface(water.surfaceShape)) {
                            float position[2] = {point.localPosition.x, point.localPosition.z};
                            if (property::DragFloat2("Position XZ", position, 0.1f)) {
                                point.localPosition.x = position[0];
                                point.localPosition.z = position[1];
                                changed = true;
                            }
                        } else {
                            changed |= property::DragFloat3("Position", &point.localPosition.x, 0.1f);
                            changed |= property::DragFloat("Width", &point.width, 0.1f, 0.01f, 10000.0f, "%.2f m");
                        }
                        changed |= property::DragFloat("Depth", &point.depth, 0.1f, 0.0f, 10000.0f, "%.2f m");
                        changed |= property::DragFloat("Flow Speed", &point.flowSpeed, 0.05f, -1000.0f, 1000.0f, "%.2f m/s");
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                            ImGui::SetTooltip(LOCT("Positive values flow along the point order, negative values flow the other way."));
                        }
                        if (ImGui::SmallButton(LOC("Remove Point"))) {
                            removePoint = static_cast<int>(i);
                        }
                        if (changed) {
                            water.meshDirty = water.foamDirty = true;
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (removePoint >= 0) {
                    water.splinePoints.erase(water.splinePoints.begin() + removePoint);
                    water.meshDirty = water.foamDirty = true;
                }
                ImGui::BeginDisabled(water.splinePoints.size() >= 256);
                if (ImGui::Button(LOC("Add Point"))) {
                    scene::WaterSplinePoint point;
                    if (!water.splinePoints.empty()) {
                        point = water.splinePoints.back();
                    }
                    point.id = 1;
                    while (std::any_of(water.splinePoints.begin(), water.splinePoints.end(),
                        [&point](const scene::WaterSplinePoint& other) { return other.id == point.id; })) {
                        ++point.id;
                    }
                    point.localPosition.x += 5.0f;
                    if (water.splinePoints.empty()) {
                        point.width = 6.0f;
                        point.depth = 2.0f;
                    }
                    water.splinePoints.push_back(point);
                    water.meshDirty = water.foamDirty = true;
                }
                ImGui::EndDisabled();
                }
                if (!water.splineSnapshot) {
                    widgets::NoteText(LOCT("Check the shape. The water surface cannot be built with too few points or self-intersections."), {1.0f, 0.65f, 0.25f, 1.0f});
                } else if (water.splineSnapshot->meshQualityLimited) {
                    widgets::NoteText(LOCT("The water surface detail has reached its upper limit."));
                }
            }
            if (IsRiverSurface(water.surfaceShape)) {
                ImGui::SeparatorText(LOC("Horizontal Sea Connection"));
                ComponentImGuiReflector connection;
                BindWaterObjectReferenceFields(connection, ctx.activeScene);
                connection.m_refTypeValidator = [world = ctx.activeScene, go](scene::EntityID id, const char*) {
                    const auto* receiver = world ? world->GetGameObject(id) : nullptr;
                    const auto* target = receiver && receiver != go ? world->GetComponent<scene::WaterComponent>(id) : nullptr;
                    return target && scene::WaterSurfaceUsesHorizon(*target, scene::WaterSurfaceReadView::LIVE_QUERY);
                };
                connection.RefField("Receiving Water", water.horizonMaterialReceiver, "WaterComponent");
                property::Checkbox("Connect at Start", &water.horizonMaterialAtStart);
                property::DragFloat("Material Transition", &water.horizonMaterialBlendLength,
                    0.5f, 0.1f, 10000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("%s", LOCT("Distance along the river centerline from the connected endpoint."));
                if (water.horizonMaterialReceiver.IsAssigned())
                    ImGui::TextDisabled("%s", water.horizonWaveSeams.front().w > 0.0f
                        ? LOCT("Connected") : LOCT("Place the endpoint within 1 m of an active Horizontal Sea."));
                DrawNatureRules(*go, ctx, inspectorState, NatureInspection::RIVER);
            }
            ImGui::SeparatorText(LOC("Geometry"));
            const bool splineGeometry = scene::UsesWaterSurfaceGeometry(water) || water.zoneOwner.IsValid();
            if (splineGeometry) {
                property::Checkbox("Spline Surface LOD", &water.adaptivePatchLod);
                ImGui::BeginDisabled(!water.adaptivePatchLod);
                property::DragFloat("Max Screen Error", &water.lodTargetPixels, 0.1f, 1.0f, 8.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
                ImGui::EndDisabled();
            }
            ImGui::BeginDisabled(splineGeometry);
            if (property::Checkbox("Adaptive Mesh", &water.adaptivePatchLod)) {
                water.meshDirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Changes the water surface detail according to the camera and on-screen size.\n"
                                       "Wave and buoyancy settings are not affected by rendering detail."));
            if (water.adaptivePatchLod || water.farOceanEnabled) {
                struct SurfaceDetailPreset {
                    const char* name;
                    uint32_t resolution;
                    uint32_t levels;
                    uint32_t budget;
                };
                // プリセット名は保存せず、既存の作者値をそのまま使う。
                /// @see Docs/design/water-surface-quality.md
                static constexpr std::array<SurfaceDetailPreset, 3> PRESETS = {{
                    {"Low", 8, 8, 512},
                    {"Balanced", 16, 9, 1024},
                    {"High", 32, 10, 1024},
                }};
                const auto current = std::find_if(PRESETS.begin(), PRESETS.end(), [&water](const auto& preset) {
                    return water.lodPatchResolution == preset.resolution && water.lodMaxDepth == preset.levels
                        && water.lodMaxPatches == preset.budget;
                });
                const auto* selectedPreset = current == PRESETS.end() ? nullptr : &*current;
                const char* detailName = selectedPreset ? selectedPreset->name : "Custom";
                if (property::BeginCombo("Surface Detail", detailName)) {
                    for (const auto& preset : PRESETS) {
                        const bool selected = selectedPreset == &preset;
                        if (ImGui::Selectable(LOC(preset.name), selected) && !selected) {
                            water.meshDirty |= water.lodPatchResolution != preset.resolution;
                            water.lodPatchResolution = preset.resolution;
                            water.lodMaxDepth = preset.levels;
                            water.lodMaxPatches = preset.budget;
                        }
                        if (selected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip(LOCT("Sets grid density, subdivision levels, and patch limit together.\n"
                                           "Does not affect wave height or buoyancy. Tune individually in Advanced LOD."));
                if (ImGui::TreeNode(LOC("Advanced LOD"))) {
                    int patchResolution = static_cast<int>(water.lodPatchResolution);
                    int maxDepth = static_cast<int>(water.lodMaxDepth);
                    int maxPatches = static_cast<int>(water.lodMaxPatches);
                    if (property::SliderInt("Patch Resolution", &patchResolution, 2, 64)) {
                        water.lodPatchResolution = 2;
                        while (water.lodPatchResolution < static_cast<uint32_t>(patchResolution)) {
                            water.lodPatchResolution *= 2;
                        }
                        water.meshDirty = true;
                    }
                    ImGui::SetItemTooltip(LOCT("Cells per axis of one patch. Larger values add more vertices within the same patch."));
                    if (property::SliderInt("Detail Levels", &maxDepth, 0, 10)) {
                        water.lodMaxDepth = static_cast<uint32_t>(maxDepth);
                    }
                    ImGui::SetItemTooltip(LOCT("Specifies how many levels the water surface can be subdivided into finer patches."));
                    if (property::SliderInt("Patch Budget", &maxPatches, 1, 4096)) {
                        water.lodMaxPatches = static_cast<uint32_t>(maxPatches);
                    }
                    ImGui::SetItemTooltip(LOCT("Upper limit of patches per view. Subdivision is suppressed when the limit is reached."));
                    property::DragFloat("Screen Cell Width", &water.lodTargetPixels, 0.25f, 1.0f, 64.0f, "%.1f px");
                    property::DragFloat("Near Detail Range", &water.lodNearDistance, 1.0f, 0.0f, 10000.0f, "%.1f m");
                    property::DragFloat("Near Detail Size", &water.lodNearCellSize, 0.05f, 0.25f, 100.0f, "%.2f m");
                    property::Checkbox("Smooth LOD", &water.lodMorphEnabled);
                    ImGui::SetItemTooltip(LOCT("Smooths grid switching and reduces wave shape changes while the camera moves."));
                    ImGui::BeginDisabled(!water.lodMorphEnabled);
                    property::DragFloat("LOD Transition Width", &water.lodMorphTransitionWidth, 0.01f, 0.05f, 1.0f, "%.2f");
                    ImGui::EndDisabled();
                    ImGui::TreePop();
                }
            }
            ImGui::BeginDisabled(water.adaptivePatchLod || water.farOceanEnabled);
            property::Checkbox("Camera Focused Grid", &water.cameraFocusedGrid);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Keeps the water surface extent and vertex count, concentrating vertices near the camera.\n"
                                       "Draws near-field swells finely and the distance with a coarse grid."));
            ImGui::BeginDisabled(!water.cameraFocusedGrid);
            if (property::DragFloat("Near Cell Size", &water.nearCellSize, 0.05f, 0.25f, 10.0f, "%.2f m")) {
                water.nearCellSize = std::clamp(water.nearCellSize, 0.25f, 10.0f);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(LOCT("Vertex spacing near the camera [m]. Smaller values draw near-field swells finer.\n"
                                       "Outside the fine range, the spacing widens smoothly toward the edge of the water surface."));
            ImGui::EndDisabled();
            int resX = static_cast<int>(water.resolutionX);
            int resZ = static_cast<int>(water.resolutionZ);
            if (property::DragInt("Resolution X", &resX, 1.0f, 1, 512)) {
                resX = std::clamp(resX, 1, 512);
                water.resolutionX = static_cast<uint32_t>(resX);
                water.meshDirty = true;
                water.foamDirty = true;
            }
            if (property::DragInt("Resolution Z", &resZ, 1.0f, 1, 512)) {
                resZ = std::clamp(resZ, 1, 512);
                water.resolutionZ = static_cast<uint32_t>(resZ);
                water.meshDirty = true;
                water.foamDirty = true;
            }
            ImGui::EndDisabled();
            if (property::DragFloat("Extent X", &water.extentX, 0.5f, 0.1f, 10000.0f)) {
                water.extentX = std::clamp(water.extentX, 0.1f, 10000.0f);
                water.meshDirty = true;
                water.foamDirty = true;
            }
            if (property::DragFloat("Extent Z", &water.extentZ, 0.5f, 0.1f, 10000.0f)) {
                water.extentZ = std::clamp(water.extentZ, 0.1f, 10000.0f);
                water.meshDirty = true;
                water.foamDirty = true;
            }
            ImGui::BeginDisabled(water.adaptivePatchLod || water.farOceanEnabled);
            {
                int chunks = static_cast<int>(water.chunkCount);
                if (property::DragInt("Chunk Count", &chunks, 1.0f, 1, 64)) {
                    chunks = std::clamp(chunks, 1, 64);
                    water.chunkCount = static_cast<uint32_t>(chunks);
                    water.meshDirty = true;
                }
                ImGui::TextDisabled(LOCT("(%d x %d chunks = %d draw calls)"), chunks, chunks, chunks * chunks);
            }
            ImGui::EndDisabled();
            ImGui::SeparatorText(LOC("Far Ocean"));
            if (property::Checkbox("Extend Ocean To Horizon", &water.farOceanEnabled)) {
                water.meshDirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Extends the ocean surface and underwater region far from the camera.\n"
                                       "Buoyancy and underwater detection also extend horizontally. Water depth and exclusion regions are kept.\n"
                                       "Enable it only when needed for lakes and rivers. Near-field detail is also adjusted automatically."));
            ImGui::BeginDisabled(!water.farOceanEnabled);
            property::DragFloat("Far Coverage Margin", &water.farOceanCoverageScale, 0.01f, 1.0f, 2.0f, "x%.2f");
            property::DragFloat("Outer Ripple Fade", &water.farOceanRippleFadeDistance, 0.1f, 0.1f, 1000.0f, "%.1f m");
            ImGui::EndDisabled();

            ImGui::EndDisabled();
            ImGui::SeparatorText(LOC("Waves"));
            auto& waveAuthoring = water.waveAuthoring;
            static constexpr const char* SEA_STATES[] = {"Wave Asset", "Calm", "Gentle", "Offshore", "Storm"};
            const int seaState = (std::clamp)(static_cast<int>(waveAuthoring.preset), 0, IM_ARRAYSIZE(SEA_STATES) - 1);
            const bool hasWaveAsset = !water.wavesAssetRef.path.empty();
            const char* preview = seaState == 0 && !hasWaveAsset ? LOCT("Choose a sea state") : LOCT(SEA_STATES[seaState]);
            if (property::BeginCombo("Sea State", preview)) {
                for (int i = hasWaveAsset ? 0 : 1; i < IM_ARRAYSIZE(SEA_STATES); ++i) {
                    if (ImGui::Selectable(LOC(SEA_STATES[i]), seaState == i)) {
                        waveAuthoring.preset = static_cast<scene::WaterSeaPreset>(i);
                    }
                    if (seaState == i) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::TreeNode(LOC("Shared Wave Asset"))) {
                ComponentImGuiReflector waveRefUi;
                waveRefUi.m_projectRoot = ctx.projectRoot;
                waveRefUi.Field("Wave Asset", water.wavesAssetRef);
                if (waveRefUi.m_changed) {
                    waveAuthoring.preset = water.wavesAssetRef.path.empty()
                        ? scene::WaterSeaPreset::GENTLE : scene::WaterSeaPreset::AUTHORED;
                    if (ctx.markSceneDirty) {
                        ctx.markSceneDirty();
                    }
                }
                ImGui::SetItemTooltip(LOCT("Assigning a WaterWavesAsset switches the source that generates this water surface's waves."));
                ImGui::TreePop();
            }
            property::Checkbox("Enable Waves", &water.enableGerstnerWaves);
            ImGui::BeginDisabled(!water.enableGerstnerWaves);
            property::SliderFloat("Wave Speed", &waveAuthoring.speedMultiplier, 0.0f, 2.0f, "x%.2f",
                               ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip(LOCT("Multiplier for swell travel speed. 0 stops it, 1 is standard."));
            if (waveAuthoring.speedMultiplier != 1.0f) {
                ImGui::SameLine();
                if (ImGui::SmallButton(LOC("Reset##wave_speed"))) {
                    waveAuthoring.speedMultiplier = 1.0f;
                }
            }
            if (waveAuthoring.preset != scene::WaterSeaPreset::AUTHORED || !water.wavesAssetRef.path.empty()) {
                float heading = waveAuthoring.overrideHeading ? waveAuthoring.headingDegrees : water.waveDirectionDisplay.x;
                if (property::DragFloat("Main Heading", &heading, 0.5f, 0.0f, 0.0f, "%.1f deg")) {
                    waveAuthoring.headingDegrees = std::remainder(heading, 360.0f);
                    waveAuthoring.overrideHeading = true;
                }
                ImGui::SetItemTooltip(LOCT("Direction the waves travel. 0° is +X, 90° is +Z. Can also be adjusted from the arrow in the Scene View."));
                if (waveAuthoring.overrideHeading) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton(LOC("Reset##swell_heading"))) {
                        waveAuthoring.overrideHeading = false;
                    }
                }
                float width = waveAuthoring.spreadDegrees >= 0.0f ? waveAuthoring.spreadDegrees : water.waveDirectionDisplay.y;
                if (property::DragFloat("Angular Spread", &width, 0.5f, 0.0f, 360.0f, "%.1f deg",
                        ImGuiSliderFlags_AlwaysClamp)) {
                    waveAuthoring.spreadDegrees = width;
                }
                ImGui::SetItemTooltip(LOCT("Angle of the whole fan. At 0° the waves align to the main direction."));
                if (waveAuthoring.spreadDegrees >= 0.0f) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton(LOC("Reset##swell_spread"))) {
                        waveAuthoring.spreadDegrees = -1.0f;
                    }
                }
                property::SliderFloat("Cross Swell Strength", &waveAuthoring.secondaryStrength, 0.0f, 1.0f, "%.2f");
                ImGui::SetItemTooltip(LOCT("0 disables it. Sets the secondary swell amplitude as a ratio of the main swell amplitude range."));
                if (waveAuthoring.secondaryStrength > 0.0f
                    && property::DragFloat("Cross Swell Heading", &waveAuthoring.secondaryHeadingDegrees, 0.5f,
                        0.0f, 0.0f, "%.1f deg")) {
                    waveAuthoring.secondaryHeadingDegrees = std::remainder(waveAuthoring.secondaryHeadingDegrees, 360.0f);
                }
            }
            if (property::DragFloat("Amplitude Scale", &water.waveAmplitudeScale, 0.01f, 0.0f, 10.0f, "x%.2f")) {
                water.waveAmplitudeScale = (std::max)(water.waveAmplitudeScale, 0.0f);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Multiplier applied to the wave height of the wave Asset or material.\n"
                                       "Use it to use the same Ocean.mat for a \"calm cove\" and the \"open ocean\"."));
            ImGui::EndDisabled();
            static constexpr const char* RIPPLE_MODES[] = {"Material / Flow", "Manual"};
            int rippleMode = waveAuthoring.rippleMode == scene::WaterRippleDirectionMode::MANUAL ? 1 : 0;
            if (property::Combo("Ripple Direction", &rippleMode, RIPPLE_MODES, IM_ARRAYSIZE(RIPPLE_MODES)))
                waveAuthoring.rippleMode = rippleMode == 1
                    ? scene::WaterRippleDirectionMode::MANUAL : scene::WaterRippleDirectionMode::MATERIAL;
            ImGui::SetItemTooltip(LOCT("Applies only to the fine ripples on the surface. Currents, splash ripples, and swells are independent."));
            if (waveAuthoring.rippleMode == scene::WaterRippleDirectionMode::MANUAL
                && property::DragFloat("Ripple Heading", &waveAuthoring.rippleHeadingDegrees, 0.5f, 0.0f, 0.0f, "%.1f deg")) {
                waveAuthoring.rippleHeadingDegrees = std::remainder(waveAuthoring.rippleHeadingDegrees, 360.0f);
            }
            property::DragFloat("Shallow Wave Depth", &water.waveAttenuationDepth, 0.05f, 0.0f, 10000.0f, "%.2f m");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(LOCT("Weakens waves in places shallower than this depth.\n"
                                       "0 disables it. The same attenuation is used for rendering and buoyancy."));
            }
            if (const float currentSpeed = water.current.Length(); currentSpeed > 1.0e-3f) {
                ImGui::TextDisabled(LOCT("Current  %.2f m/s"), currentSpeed);
            }

            ImGui::SeparatorText(LOC("Physics"));
            property::Checkbox("Buoyancy", &water.buoyancyEnabled);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Floats RigidBodies that enter the water surface range.\n"
                                       "No separate trigger collider or Volume is needed."));
            ImGui::BeginDisabled(!water.buoyancyEnabled);
            property::DragFloat("Lift", &water.buoyancy, 0.1f, 0.0f, 200.0f, "%.1f m/s^2");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(LOCT("Upward acceleration when fully submerged. Above gravity (9.8) it floats."));
            }
            property::DragFloat("Drag", &water.waterDrag, 0.01f, 0.0f, 50.0f, "%.2f /s");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(LOCT("Velocity damping underwater.\n"
                                       "In rivers it applies to the velocity difference from the current, carrying objects with the flow."));
            }
            ImGui::EndDisabled();
            if (property::DragFloat("Water Depth", &water.buoyancyDepth, 0.1f, 0.1f, 1000.0f, "%.1f m")) {
                water.buoyancyDepth = (std::max)(water.buoyancyDepth, 0.1f);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Treats everything from the water surface down to this depth as underwater.\n"
                                       "When buoyancy is enabled, it is also used as its range of action."));
            property::Checkbox("Splash & Ripples", &water.splashEnabled);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Emits ripples and splashes when a RigidBody passes through the water surface,\n"
                                       "and draws a wake for objects moving across the surface."));

            ImGui::SeparatorText(LOC("Water Interaction"));
            auto& interaction = water.interactionSettings;
            property::Checkbox("Enable Interaction Effects", &interaction.enabled);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("Emits bubbles from swimming rigid bodies and sand turbidity from floor contact.\n"
                                       "Does not occur inside Water Exclusion. For a Zone, set it on the source Water."));
            ImGui::BeginDisabled(!interaction.enabled);
            property::Checkbox("Surface Foam", &interaction.foamEnabled);
            property::Checkbox("Swimming Bubbles", &interaction.bubblesEnabled);
            property::Checkbox("Contact Sediment", &interaction.sedimentEnabled);
            if (ImGui::TreeNode(LOC("Motion Effects"))) {
                property::DragFloat("Minimum Swimming Speed", &interaction.minimumMotionSpeed,
                    0.05f, 0.01f, 100.0f, "%.2f m/s");
                property::DragFloat("Motion Spawn Interval", &interaction.motionInterval,
                    0.01f, 0.01f, 10.0f, "%.2f s");
                property::DragFloat("Surface Foam Band", &interaction.surfaceBand,
                    0.01f, 0.01f, 10.0f, "%.2f m");
                property::DragFloat("Bubble Lifetime", &interaction.bubbleLifetime,
                    0.05f, 0.01f, 60.0f, "%.2f s");
                property::AssetPathField("Bubble Material", interaction.bubbleMaterialPath, ".mat", ctx.projectRoot);
                ImGui::TreePop();
            }
            if (ImGui::TreeNode(LOC("Sediment Effects"))) {
                property::DragFloat("Minimum Contact Speed", &interaction.sedimentMinimumSpeed,
                    0.05f, 0.01f, 100.0f, "%.2f m/s");
                property::DragFloat("Sediment Spawn Interval", &interaction.sedimentInterval,
                    0.01f, 0.01f, 10.0f, "%.2f s");
                property::DragFloat("Sediment Lifetime", &interaction.sedimentLifetime,
                    0.05f, 0.01f, 60.0f, "%.2f s");
                property::DragFloat3("Sediment Scattering", &interaction.sedimentScattering.x,
                    0.001f, 0.0f, 1000.0f, "%.3f /m");
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip(LOCT("RGB light scattering amount from turbidity. Larger values thicken the sand cloud."));
                }
                property::AssetPathField("Sediment Material", interaction.sedimentMaterialPath, ".mat", ctx.projectRoot);
                ImGui::TreePop();
            }
            ImGui::EndDisabled();
        });

    DrawComponentSection<scene::TerrainGridComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Terrain Grid",
        [&inspectorState](scene::TerrainGridComponent& tgc, EditorContext& ctx) {
            ImGui::SeparatorText(LOC("Grid"));
            ImGui::Text(LOCT("Grid Size: %d cols x %d rows  (%d cells total)"),
                tgc.cellCountX, tgc.cellCountZ, tgc.cellCountX * tgc.cellCountZ);
            widgets::NoteText(LOCT("Edit grid dimensions in the Map Editor panel."));

            // 新規セル追加と一括適用は同じ既定値を参照し、グリッド全体の地形サイズを揃える。
            ImGui::SeparatorText(LOC("Default Cell Settings"));
            widgets::NoteText(LOCT("Applied when adding new cells and for batch operations."));

            // ドラッグ終了時のみ更新し、一括適用に意図しない中間値が残るのを防ぐ。
            {
                int cols = (inspectorState.gridPendingCols >= 2) ? inspectorState.gridPendingCols : tgc.defaultColumns;
                property::DragInt("Default Columns", &cols, 1.0f, 2, 4097);
                if (ImGui::IsItemActive()) {
                    inspectorState.gridPendingCols = cols;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    tgc.defaultColumns = std::max(2, inspectorState.gridPendingCols);
                    inspectorState.gridPendingCols = -1;
                }
            }
            {
                int rows = (inspectorState.gridPendingRows >= 2) ? inspectorState.gridPendingRows : tgc.defaultRows;
                property::DragInt("Default Rows",    &rows, 1.0f, 2, 4097);
                if (ImGui::IsItemActive()) {
                    inspectorState.gridPendingRows = rows;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    tgc.defaultRows = std::max(2, inspectorState.gridPendingRows);
                    inspectorState.gridPendingRows = -1;
                }
            }
            property::DragFloat("Default Cell Size",  &tgc.defaultCellSize,  0.01f, 0.01f, 100.0f);
            ImGui::DragInt  (LOC("Default Chunk Size"), &tgc.defaultChunkSize, 1.0f,  8,     256);
            ImGui::TextDisabled(LOCT("World size per cell: %.1f m"),
                static_cast<float>(tgc.defaultColumns - 1) * tgc.defaultCellSize);

            ImGui::Spacing();
            ImGui::SeparatorText(LOC("Batch Operations"));
            if (ImGui::Button(LOC("Apply Defaults to All Cells"))) {
                if (ctx.activeScene) {
                    for (const scene::EntityID id : tgc.cells) {
                        if (!ctx.activeScene->IsValid(id)) {
                            continue;
                        }
                        auto* tc = ctx.activeScene->GetComponent<scene::TerrainComponent>(id);
                        if (!tc) {
                            continue;
                        }
                        if (tc->columns != tgc.defaultColumns || tc->rows != tgc.defaultRows) {
                            tc->Resize(tgc.defaultColumns, tgc.defaultRows);
                        }
                        tc->cellSize   = tgc.defaultCellSize;
                        tc->chunkSize  = tgc.defaultChunkSize;
                        tc->heightDirty   = true;
                        tc->colliderDirty = true;
                    }
                    ctx.markSceneDirty();
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(
                    LOCT("Resize all existing cells to %d x %d\n"
                    "CellSize = %.2f, ChunkSize = %d\n"
                    "WARNING: height data on resized cells will be discarded."),
                    tgc.defaultColumns, tgc.defaultRows,
                    tgc.defaultCellSize, tgc.defaultChunkSize);
        });

}

} // namespace fbzz::editor
