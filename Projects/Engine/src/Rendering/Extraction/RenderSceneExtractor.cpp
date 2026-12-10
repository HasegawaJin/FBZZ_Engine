/// @file    RenderSceneExtractor.cpp
/// @brief   機能ごとの抽出を順に実行し、ビューの描画スナップショットを公開する。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#include "RenderSceneExtraction.hpp"
#include "RenderSceneMaterialDemand.hpp"
#include "RenderSceneMaterialResolver.hpp"
#include "Lighting/RenderDirectLightmaps.hpp"
#include "../Passes/Debug/SelectionPasses.hpp"
#include "../Passes/Geometry/SceneGeometryPasses.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Water/WaterfallComponent.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderCustomPostExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderDecalExtractor.hpp>
#include <Engine/Rendering/Extraction/Environment/RenderEnvironmentExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderFiberExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderMeshTrailExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderParticleExtractor.hpp>
#include <Engine/Rendering/Extraction/Terrain/RenderTerrainExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderTrailExtractor.hpp>
#include <Engine/Rendering/Extraction/Water/RenderWaterExtractor.hpp>
#include <Graphics/RHI/Materials/MaterialTransferScope.hpp>
#include <algorithm>
#include <utility>

namespace fbzz::scene {

namespace {

struct MaskObjectLookup {
    static constexpr uint32_t NO_OBJECT = UINT32_MAX; ///< 対応する描画オブジェクトがない場合の添字。
    std::vector<uint32_t> m_firstByEntity; ///< Entity のスロットから最初の描画オブジェクトへの索引。
    std::vector<uint32_t> m_nextWithSameEntity; ///< 同じ Entity の次の描画オブジェクトへの索引。
};

MaskObjectLookup BuildMaskObjectLookup(std::span<const renderer::RenderObject> objects, size_t entitySlotCount)
{
    MaskObjectLookup lookup;
    lookup.m_firstByEntity.assign(entitySlotCount, MaskObjectLookup::NO_OBJECT);
    lookup.m_nextWithSameEntity.assign(objects.size(), MaskObjectLookup::NO_OBJECT);

    // 後ろからリンクを作り、同じ Entity の静的・スキンド描画候補を元の順序で読み出せるようにする。
    for (size_t remainingObjects = objects.size(); remainingObjects > 0; --remainingObjects) {
        const uint32_t objectIndex = static_cast<uint32_t>(remainingObjects - 1);
        const auto entityIndex = objects[objectIndex].sourceIndex;
        if (entityIndex >= lookup.m_firstByEntity.size()) {
            continue;
        }
        lookup.m_nextWithSameEntity[objectIndex] = lookup.m_firstByEntity[entityIndex];
        lookup.m_firstByEntity[entityIndex] = objectIndex;
    }
    return lookup;
}

void AppendMaskedMeshObjects(GameObject& owner, fbzz::LayerMask cullingMask, bool includeChildren,
    std::span<const renderer::RenderObject> objects, const MaskObjectLookup& lookup,
    std::vector<uint32_t>& objectIndices)
{
    if (!ShouldRenderGameObject(owner, cullingMask)) {
        return;
    }
    const EntityID entity = owner.GetID();
    if (entity.index >= lookup.m_firstByEntity.size()) {
        return;
    }

    // 生成と削除で番号が再利用されても、同じ世代から抽出したメッシュだけを採用する。
    for (uint32_t objectIndex = lookup.m_firstByEntity[entity.index]; objectIndex != MaskObjectLookup::NO_OBJECT;
        objectIndex = lookup.m_nextWithSameEntity[objectIndex]) {
        if (objects[objectIndex].sourceGeneration == entity.generation) {
            objectIndices.push_back(objectIndex);
        }
    }

    if (!includeChildren) {
        return;
    }
    for (int childIndex = 0; childIndex < owner.GetChildCount(); ++childIndex) {
        if (auto* child = owner.GetChild(childIndex)) {
            AppendMaskedMeshObjects(*child, cullingMask, includeChildren, objects, lookup, objectIndices);
        }
    }
}

void CollectViewObjectMasks(const RenderViewInputs& context, const renderer::MeshRenderInputs& meshes,
    renderer::MeshViewInputs& meshInputs, uint64_t frameStamp)
{
    constexpr float MINIMUM_MASK_VALUE = 0.02f;
    const profiler::ProfileScope objectMasksProfile(
        profiler::ProfilerMarker("RenderSceneExtractor::ObjectMasks", "Rendering"));

    const auto& requests = context.settings.selection.objectMaskRequests;
    const auto isLive = [frameStamp](const auto& request) {
        return renderer::IsObjectMaskRequestLive(request, frameStamp);
    };
    if (std::none_of(requests.begin(), requests.end(), isLive)) {
        return;
    }

    const auto objects = meshes.Objects();
    const auto lookup = BuildMaskObjectLookup(objects, context.scene.EntitySlotCount());
    for (const auto& request : requests) {
        if (!isLive(request)) {
            continue;
        }
        ++meshInputs.liveMaskRequests;
        auto* root = context.scene.GetGameObject({request.id.index, request.id.generation});
        if (!root) {
            continue;
        }

        renderer::RenderMaskGroup group;
        group.payload = {request.color[0], request.color[1], request.color[2],
            std::clamp(request.value, MINIMUM_MASK_VALUE, 1.0f)};
        group.visibleOnly = request.visibleOnly;
        AppendMaskedMeshObjects(*root, context.cullingMask, request.includeChildren, objects, lookup, group.objectIndices);
        meshInputs.maskGroups.push_back(std::move(group));
    }
}

void CollectViewEffectInputs(const RenderViewInputs& context, renderer::RenderPassOutputs& out, renderer::EffectRenderInputs& effects)
{
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::CustomPost");
        CollectCustomPostInputs(context, effects);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Trails");
        CollectTrailInputs(context, effects);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Decals");
        CollectDecalInputs(context, effects);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Terrains");
        CollectTerrainInputs(context, effects);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Water");
        CollectWaterInputs(context, effects);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Fibers");
        CollectFiberInputs(context, effects);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Particles");
        CollectParticleInputs(context, out, effects);
    }
    {
        // 繊維・粒子を抽出した後に、拡張 (レイトレーシングなど) が自分のエフェクト入力を抽出する。
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::EffectExtensions");
        const ExtractionExtensionContext extension{context.scene, &context.resources, &context.settings,
            context.experimentalFeaturesEnabled, context.frameCount};
        RenderExtensionRegistry::Instance().ExtractEffects(extension, effects, effects.extensionPayloads);
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::MeshTrails");
        CollectMeshTrailInputs(context, effects);
    }
}

void CollectViewLightingInputs(RenderViewInputs& context, renderer::LightingRenderInputs& lightingInputs)
{
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Environment");
    lightingInputs.environment = ExtractRenderEnvironment(context);
    lightingInputs.lighting = context.lighting;
}

}

using namespace render_extraction_detail;

void PrepareViewRenderInputs(RenderViewInputs& context, renderer::RenderPassOutputs& out, RenderFrameGeometryCache* frameGeometry)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ExtractRenderScene");
    material_demand_detail::ExtractionDepthScope extractionDepth;
    renderer::material_transfer_detail::MaterialTransferPayloadScope materialTransferPayloads(context.resources);
    // 抽出開始時の資源フレームとリセット版を基準に、材質 callback 後の資源状態を照合する。
    const uint64_t resourceFrame = context.resources.Lifetime().FrameStamp();
    context.frameStamp = resourceFrame;
    MaterialDemandTraceScope materialDemandTrace(context);
    const RenderSelectionLookup selection(context.settings.selection.selectedObjects);

    const renderer::ResourceEpoch resourceEpoch = context.resources.Lifetime().CurrentEpoch();
    const bool rayTracingInputs = CurrentRayMaterialInputs(context);
    PrepareSurfaceCaptureMaterials(context);
    // 同一フレームの姿勢はビュー間で共有できる。ビュー固有の材質・選択・変形入力は別に持つ。
    auto [snapshot, skinnedObjects] =
        GetOrBuildViewMeshInputs(context, frameGeometry, rayTracingInputs, resourceEpoch);

    // 各ビューの可視性とストリーミング要求を評価しつつ、同じ材質入力の解決を再利用する。
    if (frameGeometry && !frameGeometry->materialResolver) {
        frameGeometry->materialResolver = std::make_shared<RenderMaterialResolver>(&context.resources);
    }
    std::shared_ptr<RenderMaterialResolver> frameMaterialResolver;
    if (frameGeometry && frameGeometry->materialResolver.use_count() == 1) {
        frameMaterialResolver = frameGeometry->materialResolver;
    }
    RenderMaterialResolver localResolver(&context.resources);
    auto& materialResolver = frameMaterialResolver ? *frameMaterialResolver : localResolver;
    // このビューの変形結果を先に解決し、材質の需要判定が実際に描く形状を参照できるようにする。
    auto preparedItemIndices = ResolveViewSkinningAndRayInputs(context, *snapshot, rayTracingInputs, skinnedObjects);
    auto [omittedItemIndices, selectedOrdinals] = PrepareViewMaterialBindings(context, *snapshot, selection, rayTracingInputs,
        materialDemandTrace, materialResolver);
    auto& view = snapshot->EditView();
    CollectViewObjectMasks(context, *snapshot, view, snapshot->frameStamp);
    CollectViewEffectInputs(context, out, view);
    CollectViewLightingInputs(context, view);
    // 材質・環境の callback 後に、資源の状態が変わって省略した材質が必要になっていないか再確認する。
    RepairViewMaterialBindings(context, *snapshot, omittedItemIndices,
        resourceFrame, resourceEpoch, materialDemandTrace);
    ApplyRecordedSkinningWrites(*snapshot, preparedItemIndices);
    CollectDirectLightmapInputs(context, *snapshot, view);

    if (!context.scene.GetEntities<WaterfallPart>().empty()) {
        const auto objects = snapshot->Objects();
        // 遠景用の下位メッシュを持つ滝だけを、後段の描画切り替えへ渡す。
        for (std::uint32_t objectIndex = 0; objectIndex < objects.size(); ++objectIndex) {
            if (objects[objectIndex].waterfallFarIndexStart == 0) {
                continue;
            }
            view.waterfallObjects.push_back(objectIndex);
        }
    }

    const bool hasPendingViewGeometry = !omittedItemIndices.empty() || !preparedItemIndices.empty();
    if (hasPendingViewGeometry) {
        ShareMeshGeometryForViewCompletion(*snapshot);
    }
    RecordPreparedSnapshotItems(snapshot, std::move(preparedItemIndices));
    view.selection.Publish(std::move(selectedOrdinals));
    // 公開先は const の共有参照。以降の描画パスは同じ抽出結果を読む。
    context.renderInputs = std::move(snapshot);
    material_demand_detail::RetainPendingBindings(context, context.renderInputs, std::move(omittedItemIndices));
    materialDemandTrace.Complete(context);
}

}
