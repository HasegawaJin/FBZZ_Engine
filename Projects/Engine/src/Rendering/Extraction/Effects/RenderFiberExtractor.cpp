/// @file    RenderFiberExtractor.cpp
/// @brief   繊維を生やす面・材質・環境から描画入力を発行する。
/// @author  Hasegawa Jin
/// @date    2026-09-17

#include "RenderFiberExtraction.hpp"
#include <Engine/Rendering/Extraction/Effects/RenderFiberExtractor.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Fluid/Rendering/VelocityFieldAtlas.hpp>
#include <Engine/Rendering/Extraction/Terrain/RenderTerrainExtractor.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include "../../Passes/Debug/SelectionPasses.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace fbzz::scene {

namespace {

using namespace fiber_extraction_detail;

renderer::FiberFrameCB BuildFiberFrame(const AmbientWind& wind, float time)
{
    // 風・時刻はパス内で共通。物体・面ごとに検証し直さない。
    renderer::FiberFrameCB frameBase;
    frameBase.m_time = std::isfinite(time) ? time : 0.0f;
    if (wind.active && std::isfinite(wind.direction.x) && std::isfinite(wind.direction.y)
        && std::isfinite(wind.direction.z) && std::isfinite(wind.speed)) {
        frameBase.m_wind = wind.direction * wind.speed;
        if (!std::isfinite(frameBase.m_wind.x) || !std::isfinite(frameBase.m_wind.y) || !std::isfinite(frameBase.m_wind.z)) {
            frameBase.m_wind = {};
        }
        frameBase.m_turbulence = std::isfinite(wind.turbulence) ? wind.turbulence : 0.0f;
        frameBase.m_pulseFrequency = std::isfinite(wind.pulseFrequency) ? wind.pulseFrequency : 0.0f;
    }

    return frameBase;
}

/// @brief 1 回の CollectFiberInputs の間、物体をまたいで共有する状態。
struct FiberCollectState {
    const RenderViewInputs* context = nullptr;      ///< 抽出の入力
    renderer::EffectRenderInputs* output = nullptr; ///< 繊維の描画入力の追加先
    FiberResources* cache = nullptr;                ///< 繊維の資源キャッシュ
    FiberContactCache* contacts = nullptr;          ///< 接触の履歴
    const FiberFlowCache* flows = nullptr;          ///< 今フレームの流れの一覧
    renderer::FiberFrameCB frameBase;               ///< 風・時刻などフレーム共通の定数
    math::Vector4 terrainWaterClip{};               ///< 地形の草の水際クリップ
};

/// @brief 繊維を持つ 1 つの物体の、解決済みの材質と設定。
struct FiberOwnerState {
    GameObject* owner = nullptr;                          ///< 繊維を持つ物体
    FiberComponent* fiber = nullptr;                      ///< 物体の繊維コンポーネント
    const FiberMaterialEntry* materialEntry = nullptr;    ///< 解決済みの材質
    asset::FiberMaterialSettings settings;                ///< 個体の上書きを適用した材質設定
    float fiberPadding = 0.0f;                            ///< 毛丈と曲げを含めたカリング球の余白
    bool selected = false;                                ///< 選択中か
};

void AppendFiberPlacementPages(FiberCollectState& state, const FiberOwnerState& ownerState, const renderer::Mesh& mesh,
    const renderer::RenderFiberInput& input)
{
    const auto& context = *state.context;
    auto& owner = *ownerState.owner;
    const auto& fiber = *ownerState.fiber;
    auto& resources = context.resources;
    auto& placementResources = state.cache->m_placements[{context.scene.GetRenderSceneGeneration(),owner.instanceId}];
    UpdateFiberPlacementResources(placementResources,mesh,*ownerState.fiber,input.object.world,resources,context.frameCount);
    if (placementResources.valid) {
        const float maxScale = std::max({std::abs(owner.transform.worldScale.x),std::abs(owner.transform.worldScale.y),std::abs(owner.transform.worldScale.z)});
        for (const auto& [pageKey,placementPage] : placementResources.pages) {
            auto chunkInput = input;
            chunkInput.identity = placementPage.identity;
            chunkInput.blades.m_blades = placementPage.buffer;
            chunkInput.blades.m_bladeCount = placementPage.count;
            const auto center = input.object.world*math::Vector4{placementPage.center.x,placementPage.center.y,placementPage.center.z,1};
            chunkInput.hasBounds = true;
            chunkInput.boundsCenter = {center.x,center.y,center.z};
            chunkInput.lodCenter = chunkInput.boundsCenter;
            chunkInput.boundsRadius = placementPage.radius*maxScale+ownerState.fiberPadding+fiber.m_bladeWidth;
            chunkInput.frame.m_flowCount = CountFiberFlows(state.flows->m_current,chunkInput.frame.m_flowChannels,chunkInput.boundsCenter,chunkInput.boundsRadius);
            chunkInput.frame.m_flowPreviousCount = CountFiberFlows(state.flows->m_previous,chunkInput.frame.m_flowChannels,chunkInput.boundsCenter,chunkInput.boundsRadius);
            chunkInput.contacts = SelectFiberContacts(*state.contacts, chunkInput, context.frameCount);
            state.output->fibers.push_back(std::move(chunkInput));
        }
    }
}

/// @brief 面の変換・境界球・LOD の中心・スキニングの状態を、描画入力へ詰める。
/// @note 境界球はカリングと LOD の距離計算に使う。
void FillFiberSurfaceTransform(const FiberOwnerState& ownerState, const FiberSurface& surface, renderer::RenderFiberInput& input)
{
    const auto& owner = *ownerState.owner;
    const auto& fiber = *ownerState.fiber;
    const auto* mesh = surface.mesh;
    input.identity = fiber.m_renderIdentity;
    input.layer = static_cast<uint32_t>(owner.layer);
    input.selected = ownerState.selected;
    input.skinned = mesh->isSkinned;
    input.preparedSkinning = surface.preparedSkinning;
    input.preparedSkinningWrite = surface.preparedSkinningWrite;
    input.cast = fiber.m_castShadows && surface.cast;
    input.validPreviousSkin = surface.validPreviousSkin;
    input.object.world = owner.transform.GetWorldMatrix();
    input.object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(input.object.world);
    input.object.objectParams.x = surface.dither;
    input.hasBounds = input.skinned ? surface.hasSkinBounds : mesh->boundsRadius > 0;
    const auto bounds = input.skinned ? surface.skinBounds : ComputeWorldBounds(owner.transform, *mesh, ownerState.fiberPadding);
    input.boundsCenter = input.hasBounds ? bounds.center : owner.transform.worldPosition;
    input.boundsRadius = input.hasBounds ? bounds.radius : -1;
    const auto center = input.object.world * math::Vector4{mesh->boundsCenter.x, mesh->boundsCenter.y, mesh->boundsCenter.z, 1};
    input.lodCenter = input.skinned && surface.hasSkinBounds ? bounds.center : math::Vector3{center.x,center.y,center.z};
}

/// @brief コンポーネントの形状・LOD 設定を描画入力へ詰め、使うブレード密度を返す。
/// @note 地形上のブレードは、遠距離で疎なブレード密度へ切り替える。
float FillFiberSettings(const FiberOwnerState& ownerState, const FiberSurface& surface, const math::Vector3& cameraPosition,
    renderer::RenderFiberInput& input)
{
    const auto& fiber = *ownerState.fiber;
    input.settings.m_mode = fiber.m_mode;
    input.settings.m_shellCount = fiber.m_shellCount;
    input.settings.m_minShellCount = fiber.m_minShellCount;
    input.settings.m_shadowShellCount = fiber.m_shadowShellCount;
    input.settings.m_bladeSegments = fiber.m_bladeSegments;
    input.settings.m_shadowBladeSegments = fiber.m_shadowBladeSegments;
    input.settings.m_distanceLod = fiber.m_distanceLod;
    input.settings.m_lodNear = fiber.m_lodNear;
    input.settings.m_lodFar = fiber.m_lodFar;
    const float sparseStart = fiber.m_terrainSparseLodStart;
    float bladeDensity = fiber.m_bladeDensity;
    if (surface.terrain && fiber.m_mode == FiberRenderMode::BLADE && fiber.m_distanceLod
        && sparseStart > std::max(fiber.m_lodNear, 0.0f) && sparseStart < fiber.m_lodFar) {
        input.settings.m_terrainSparseLodStart = sparseStart;
        if ((input.lodCenter - cameraPosition).Length() >= sparseStart) {
            bladeDensity *= renderer::TERRAIN_SPARSE_BLADE_DENSITY_SCALE;
        }
    }
    return bladeDensity;
}

/// @brief 材質・フレーム定数・流れ・頂点バッファ・スキンを描画入力へ詰める。
void FillFiberResourcesInput(const FiberCollectState& state, const FiberOwnerState& ownerState, const FiberSurface& surface,
    renderer::RenderFiberInput& input)
{
    const auto* mesh = surface.mesh;
    const auto& fiber = *ownerState.fiber;
    const auto& flows = *state.flows;
    input.material = ownerState.settings;
    input.appearance = FiberAppearanceFor(ownerState.materialEntry->m_appearance, fiber.m_mode);
    input.frame = state.frameBase;
    if (surface.terrain) {
        input.frame.m_terrainWaterClip = state.terrainWaterClip;
    }
    input.frame.m_flowChannels = static_cast<uint32_t>(fiber.m_flowChannels);
    input.frame.m_flowCount = CountFiberFlows(flows.m_current, input.frame.m_flowChannels, input.boundsCenter, input.boundsRadius);
    input.frame.m_flowPreviousFirst = static_cast<uint32_t>(flows.m_currentPacked.size());
    input.frame.m_flowPreviousCount = CountFiberFlows(flows.m_previous, input.frame.m_flowChannels, input.boundsCenter, input.boundsRadius);
    input.vertices = surface.vertices;
    input.indices = mesh->indexBuffer;
    input.indexCount = mesh->indexCount;
    input.skinnedVertices = surface.skinnedVertices;
    input.skin = surface.skin;
    input.previousSkin = surface.previousSkin;
    input.flows = flows.m_buffer;
    input.velocityField = asset::VelocityFieldAtlas::Texture(state.context->resources);
}

/// @brief フィンまたはブレードの頂点・インデックス・根元を解決する。
renderer::FiberResolvedGeometry ResolveFiberShape(FiberCollectState& state, const FiberOwnerState& ownerState,
    const FiberSurface& surface, float bladeDensity, bool blades)
{
    const auto& buffers = GetFiberFinBuffers(*state.cache, state.context->resources, *surface.mesh, *ownerState.fiber,
        {bladeDensity, blades, surface.densityFromAlpha, surface.terrain});
    return renderer::FiberResolvedGeometry{buffers.m_vertices, buffers.m_indices, buffers.m_indexCount, buffers.m_blades, buffers.m_bladeCount};
}

/// @brief 面 1 つの描画入力を組み立てて出力へ追加する。
/// @note FIN / HYBRID はフィン、BLADE はブレードの形状を解決する。チャンク配置のブレードはページ単位に分けて追加する。
void EmitFiberSurface(FiberCollectState& state, const FiberOwnerState& ownerState, const FiberSurface& surface)
{
    const auto& context = *state.context;
    const auto& fiber = *ownerState.fiber;
    const auto* mesh = surface.mesh;
    if (!surface.vertices.IsValid() || !mesh->indexBuffer.IsValid()) {
        return;
    }
    renderer::RenderFiberInput input;
    FillFiberSurfaceTransform(ownerState, surface, input);
    const float bladeDensity = FillFiberSettings(ownerState, surface, context.camera.m_position, input);
    FillFiberResourcesInput(state, ownerState, surface, input);
    // モード別の形状: FIN / HYBRID はフィン、BLADE はブレードの頂点・インデックスを解決する。
    // チャンク配置のブレードはページ単位に分けて追加し、この面の処理を終える。
    if (fiber.m_mode == FiberRenderMode::FIN || fiber.m_mode == FiberRenderMode::HYBRID) {
        input.fins = ResolveFiberShape(state, ownerState, surface, bladeDensity, false);
    }
    if (fiber.m_mode == FiberRenderMode::BLADE && !input.skinned && fiber.m_chunkedPlacement
        && ownerState.owner->GetComponent<MeshRenderer>()) {
        AppendFiberPlacementPages(state, ownerState, *mesh, input);
        return;
    }
    if (fiber.m_mode == FiberRenderMode::BLADE && !input.skinned) {
        input.blades = ResolveFiberShape(state, ownerState, surface, bladeDensity, true);
    }
    input.contacts = SelectFiberContacts(*state.contacts, input, context.frameCount);
    state.output->fibers.push_back(std::move(input));
}

/// @brief 物体の材質を解決する。材質が無効、または長さか密度が 0 以下の物体は描かないので false を返す。
bool ResolveFiberOwner(FiberCollectState& state, GameObject& owner, const RenderSelectionLookup& selection, FiberOwnerState& ownerState)
{
    const auto& context = *state.context;
    if (!HasFiberSurface(owner, ~0u)) {
        return false;
    }
    auto& fiber = *owner.GetComponent<FiberComponent>();
    const auto& materialEntry = GetFiberMaterial(*state.cache, context.resources, fiber.m_materialPath, context.frameCount);
    if (!materialEntry.m_valid) {
        return false;
    }
    ownerState.settings = ApplyFiberOverrides(materialEntry.m_settings, fiber, *state.cache, context.resources);
    if (ownerState.settings.m_length <= 0.0f || ownerState.settings.m_density <= 0.0f) {
        return false;
    }
    ownerState.owner = &owner;
    ownerState.fiber = &fiber;
    ownerState.materialEntry = &materialEntry;
    // 毛丈と曲げを含めたカリング球の余白。静的メッシュとスキンで同じ値を使う。
    ownerState.fiberPadding = context.cullingBoundsPadding + ownerState.settings.m_length * 3.0f + ownerState.settings.m_maxBend;
    ownerState.selected = selection.Contains(owner.GetID());
    return true;
}

/// @brief 面の一覧。呼び出しをまたいで容量を保持する。
std::vector<FiberSurface>& FiberSurfaceScratch()
{
    static std::vector<FiberSurface> surfaces;
    return surfaces;
}

/// @brief 繊維を持つ物体 1 つの毛の生える面を集め、面ごとの描画入力を出力へ追加する。
void CollectOwnerFiberInputs(FiberCollectState& state, GameObject& owner, const RenderSelectionLookup& selection)
{
    static uint64_t nextIdentity = 0;
    FiberOwnerState ownerState;
    if (!ResolveFiberOwner(state, owner, selection, ownerState)) {
        return;
    }
    auto& surfaces = FiberSurfaceScratch();
    CollectFiberSurfaces(owner, *ownerState.fiber, ownerState.fiberPadding, *state.cache, *state.context, surfaces);
    if (!ownerState.fiber->m_renderIdentity) {
        ownerState.fiber->m_renderIdentity = ++nextIdentity;
    }
    // 面ごとの描画入力: 変換・境界球・LOD・設定・フレーム定数・流れ・頂点バッファを RenderFiberInput へ詰める。
    for (const auto& surface : surfaces) {
        EmitFiberSurface(state, ownerState, surface);
    }
}

} // namespace

void CollectFiberInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output)
{
    if (context.scene.GetEntities<FiberComponent>().empty()) {
        return;
    }
    const RenderSelectionLookup selection(context.settings.selection.selectedObjects);
    auto& resources = context.resources;
    // フレーム共通の準備: 資源キャッシュ・接触・流れ・風・地形の水際クリップを 1 度だけ更新する。
    // 以降の面ごとの処理はこの結果を読むだけにする。
    FiberCollectState state;
    state.context = &context;
    state.output = &output;
    state.cache = &GetFiberResources(resources, context.frameCount);
    const auto wind = context.scene.FlowFrame().ambient;
    state.contacts = &state.cache->m_contactStates[context.scene.GetRenderSceneGeneration()];
    UpdateFiberContacts(*state.contacts,context.scene,context.frameCount,context.time);

    state.flows = &UpdateFiberFlows(*state.cache, context.scene, resources, context.frameCount);
    state.terrainWaterClip = GetTerrainGrassWaterClip(context.scene);
    state.frameBase = BuildFiberFrame(wind, context.time);

    // 繊維を持つ物体ごとの処理: 材質を解決し、毛の生える面を集める。
    // 材質が無効、または長さか密度が 0 以下の物体は描かない。
    for (auto& owner : context.scene.GameObjects()) {
        CollectOwnerFiberInputs(state, owner, selection);
    }
    FiberSurfaceScratch().clear();
}

} // namespace fbzz::scene
