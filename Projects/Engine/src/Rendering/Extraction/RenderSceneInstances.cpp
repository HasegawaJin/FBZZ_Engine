/// @file    RenderSceneInstances.cpp
/// @brief   配置セットと編集中のプレビューをインスタンス描画入力へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderExtractionPhases.hpp"
#include "RenderSceneMaterialBindings.hpp"
#include "RenderSceneMaterialResolver.hpp"
#include "../Passes/Debug/SelectionPasses.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace fbzz::scene::render_extraction_detail {

namespace {

/// @brief インスタンス収集の工程別の経過時間 [ns]。診断フィルターが明示されたときだけ積算する。
struct InstancePhaseTimes {
    bool collect = false;         ///< 工程の時刻を取得するか。
    int64_t setSnapshotNs = 0;    ///< 入力元ごとの組み立て全体。
    int64_t meshAndBoundsNs = 0;  ///< メッシュの解決と境界の合成。
    int64_t materialNs = 0;       ///< パーツ材質の解決。
    int64_t definitionNs = 0;     ///< 配置セット定義の解決。
    int64_t snapshotNs = 0;       ///< コンポーネントのスナップショット取得。
    int64_t ownerNs = 0;          ///< 所有者の状態の読み取り。
};

/// @brief 診断フィルターが CollectViewInstanceInputs を指しているときだけ、工程の計測を有効にする。
InstancePhaseTimes BeginInstancePhases()
{
    InstancePhaseTimes phases;
    if (profiler::Profiler::IsEnabled()) {
        const auto requestedFilter = profiler::Profiler::GetRequestedCaptureFilter();
        // 明示的な診断フィルターのときだけ工程の時刻を取得し、サンプルは現フレームの適用済みフィルターで選別する。
        phases.collect = requestedFilter.scope == "RenderSceneExtractor::Instances"
            && (requestedFilter.category.empty() || requestedFilter.category == "General");
    }
    return phases;
}

/// @brief 積算した工程の時間をプロファイラーへ送る。
void PublishInstancePhases(const InstancePhaseTimes& phases)
{
    if (!phases.collect) {
        return;
    }
    // Definition・Snapshot・Owner は SetSnapshot の内訳で重複し、上位スコープの自己時間は求められない。
    profiler::Profiler::PushSample({"RenderSceneExtractor::Instances::SetSnapshot", "General"}, static_cast<double>(phases.setSnapshotNs) / 1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Instances::MeshAndBounds", "General"}, static_cast<double>(phases.meshAndBoundsNs) / 1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Instances::Material", "General"}, static_cast<double>(phases.materialNs) / 1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Instances::Definition", "General"}, static_cast<double>(phases.definitionNs) / 1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Instances::Snapshot", "General"}, static_cast<double>(phases.snapshotNs) / 1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Instances::Owner", "General"}, static_cast<double>(phases.ownerNs) / 1000000.0);
}

using InstanceMaterialMap = std::unordered_map<std::string, MaterialComponent>;

/// @brief 描画資源・アセット・参照先の索引が有効な間だけ、配置パーツの材質を共有する。
InstanceMaterialMap& InstanceMaterialCache(const RenderViewInputs& context)
{
    static renderer::ResourceEpoch instanceResourceEpoch;
    static int assetGeneration = -1;
    static uint64_t databaseRevision = UINT64_MAX;
    static InstanceMaterialMap instanceMaterials;

    // Play 停止時には描画デバイスが残っていても、Play 中だけに読み込んだ材質が解放される。
    const auto currentGeneration = asset::AssetManager::GetAssetGeneration();
    const auto currentRevision = asset::AssetDatabase::Revision();
    if (!instanceResourceEpoch.IsCurrent(context.resources)
        || assetGeneration != currentGeneration || databaseRevision != currentRevision) {
        instanceMaterials.clear();
        instanceResourceEpoch = context.resources.Lifetime().CurrentEpoch();
        assetGeneration = currentGeneration;
        databaseRevision = currentRevision;
    }
    return instanceMaterials;
}

struct InstanceSourceView {
    const asset::InstanceSetAsset* definition;
    renderer::RenderInstanceInput input;
    GameObject* owner = nullptr;
};

/// @brief 有効な InstancedMeshComponent 1 つから、定義・スナップショット・変換・レイヤー・植生の予算を読む。
/// @return 入力元にできなければ false。
bool ReadSceneInstanceSource(const RenderViewInputs& context, const RenderSelectionLookup& selection,
    EntityID entity, InstancePhaseTimes& phases, InstanceSourceView& out)
{
    detail::RenderPhaseTimer<> setSnapshotTimer(phases.setSnapshotNs, phases.collect);
    detail::RenderPhaseTimer<> ownerTimer(phases.ownerNs, phases.collect);
    auto* owner = context.scene.GetGameObject(entity);
    const auto* component = context.scene.GetComponent<InstancedMeshComponent>(entity);
    if (!owner || !owner->activeInHierarchy() || !component || !component->m_enabled) {
        return false;
    }
    ownerTimer.Finish();
    detail::RenderPhaseTimer<> definitionTimer(phases.definitionNs, phases.collect);
    const auto* definition = asset::ResolveMeshInstanceDefinition(component->m_instanceSetRef.path);
    definitionTimer.Finish();
    if (!definition) {
        return false;
    }
    renderer::RenderInstanceInput input;
    detail::RenderPhaseTimer<> snapshotTimer(phases.snapshotNs, phases.collect);
    input.data = component->Snapshot(*definition);
    snapshotTimer.Finish();
    detail::RenderPhaseTimer<> ownerStateTimer(phases.ownerNs, phases.collect);
    input.identity = {context.scene.GetRenderSceneGeneration(), (static_cast<uint64_t>(entity.generation) << 32) | entity.index};
    input.world = owner->transform.GetWorldMatrix();
    input.layer = static_cast<uint32_t>(owner->layer);
    input.selected = selection.Contains(owner->GetID());
    input.castShadows = component->m_castShadows;
    input.maxDistance = component->m_maxDistance;
    const auto& budget = component->m_vegetationBudget;
    input.vegetationBudget = {budget.enabled,
        static_cast<uint32_t>(std::max(0, budget.drawDetailPerCell)),
        static_cast<uint32_t>(std::max(0, budget.nearDetailPerCell)),
        static_cast<uint32_t>(std::max(0, budget.shadowDetailPerCell))};
    out = {definition, std::move(input), owner};
    return true;
}

/// @brief 編集プレビュー (配置数 384 以下) を、Scene と別の識別子で入力元へ加える。
void AppendPreviewInstanceSources(const RenderViewInputs& context, std::vector<InstanceSourceView>& sources)
{
    if (!context.uiOptions) {
        return;
    }
    for (const auto& preview : context.uiOptions->instancePreviews) {
        const auto* definition = asset::ResolveMeshInstanceDefinition(preview.definition);
        if (!definition || !preview.data || preview.data->placements.size() > 384) {
            continue;
        }
        renderer::RenderInstanceInput input;
        input.data = preview.data;
        input.world = preview.world;
        input.identity = {context.scene.GetRenderSceneGeneration() ^ (1ull << 63), preview.identity};
        input.selected = preview.erase || preview.highlight;
        input.selectionOnly = preview.erase;
        input.castShadows = false;
        sources.push_back({definition, std::move(input)});
    }
}

/// @brief パーツの包囲球を合成した、インスタンス全体の境界。
struct InstanceBounds {
    math::Vector3 center{};   ///< 合成した包囲球の中心。
    float radius = -1;        ///< 合成した包囲球の半径。-1 は未設定。
    float windBounds = 0;     ///< 風による境界の余白。

    /// @brief パーツの包囲球を合成する。箱へ変換せずに合成し、過大な境界で LOD の簡略化が遅れるのを防ぐ。
    void Merge(const math::Vector3& partCenter, float partRadius)
    {
        const auto centerOffset = partCenter - center;
        const float centerDistance = centerOffset.Length();
        if (radius < 0 || partRadius >= centerDistance + radius) {
            center = partCenter;
            radius = partRadius;
        } else if (centerDistance + partRadius > radius) {
            const float mergedRadius=(radius+centerDistance+partRadius)*0.5f;
            if (centerDistance>0.00001f) {
                center+=centerOffset*((mergedRadius-radius)/centerDistance);
            }
            radius=mergedRadius;
        }
    }
};

/// @brief インスタンスのパーツを組み立てる間、共通で使う参照。
struct InstanceBuildContext {
    const RenderViewInputs& context;           ///< 描画ビューの文脈。
    RenderMaterialResolver& materialResolver;  ///< 材質の解決器。
    InstanceMaterialMap& materials;            ///< パス別の私的な材質キャッシュ。
    InstancePhaseTimes& phases;                ///< 工程別の経過時間。
};

/// @brief パーツの材質を解決して part.mesh.material へ写す。
void ResolveInstancePartMaterial(const InstanceBuildContext& build, MaterialComponent& partMaterialComponent,
    renderer::RenderMaterial& material)
{
    const auto& context = build.context;
    auto& materialResolver = build.materialResolver;
    materialResolver.ApplySlotState(partMaterialComponent, material);
    if (!materialResolver.CopySynchronized(partMaterialComponent,context.resources,false,0,material,TexturedDefaultSharing::Allow)) {
        const auto* preparedParams=materialResolver.Prepare(partMaterialComponent,0,context.resources,false);
        const auto* synchronizedMaterial=SyncMaterialSlotPrepared(partMaterialComponent,0,context.resources,false,0,preparedParams);
        CopyResolvedMaterial(material,synchronizedMaterial,context.resources,partMaterialComponent,materialResolver);
        materialResolver.RememberSynchronized(partMaterialComponent,context.resources,false,0,material,TexturedDefaultSharing::Allow);
    }
}

/// @brief パーツ 1 つのメッシュ・材質を解決して input へ加え、境界へ合成する。
/// @return 不透明でない・解決できない・スキン付きなら false (その入力は描かない)。
bool AppendInstancePart(const InstanceBuildContext& build, const InstanceSourceView& sourceView,
    const asset::InstanceMeshPart& sourcePart, renderer::RenderInstanceInput& input, InstanceBounds& bounds)
{
    auto& phases = build.phases;
    detail::RenderPhaseTimer<> meshTimer(phases.meshAndBoundsNs, phases.collect);
    auto* mesh=ResolveMeshPath(sourcePart.meshPath,build.context.resources);
    if (!mesh || mesh->isSkinned || mesh->indexCount == 0) {
        return false;
    }
    renderer::RenderInstancePart part;
    part.mesh = sourceView.owner ? ExtractMesh(*sourceView.owner, *mesh)
        : ExtractMesh(input.world, ComputeWorldBoundsScale(input.world), *mesh);
    part.lod=sourcePart.lod;
    meshTimer.Finish();
    detail::RenderPhaseTimer<> materialTimer(phases.materialNs, phases.collect);
    // 配置データには元の参照を残し、索引が変わるまで同じ GUID の解決とパスヒントの検査は一度に留める。
    auto [entry, inserted] = build.materials.try_emplace(sourcePart.materialPath);
    auto& partMaterialComponent = entry->second;
    if (inserted) {
        partMaterialComponent.SetMaterialPath(asset::DecodeGuidRef(sourcePart.materialPath));
    }
    // Scene の同期対象外なので、まだ読み込めていない材質はここで再試行する。
    partMaterialComponent.SyncMaterialAsset();
    auto& material=part.mesh.material;
    ResolveInstancePartMaterial(build, partMaterialComponent, material);
    float windStrength = 0;
    std::memcpy(&windStrength, material.gbufferParams.data() + 68, sizeof(windStrength));
    bounds.windBounds = std::max(bounds.windBounds, std::abs(windStrength) * 2.0f);
    materialTimer.Finish();
    if (!material.valid || !IsOpaqueBlend(material.capabilities.blend)) {
        return false;
    }
    detail::RenderPhaseTimer<> boundsTimer(phases.meshAndBoundsNs, phases.collect);
    // パーツの境界: 包囲球を合成して、インスタンス全体の境界を求める。
    bounds.Merge(mesh->boundsCenter, mesh->boundsRadius);
    input.parts.push_back(std::move(part));
    return true;
}

/// @brief 入力元 1 つから、LOD の高さを写してパーツを解決し、描画入力を作る。
/// @return パーツが 1 つも残らなければ false。
bool BuildInstanceInput(const InstanceBuildContext& build, InstanceSourceView& sourceView,
    renderer::RenderInstanceInput& result)
{
    detail::RenderPhaseTimer<> setSnapshotTimer(build.phases.setSnapshotNs, build.phases.collect);
    const auto& definition = *sourceView.definition;
    auto input = std::move(sourceView.input);
    if (!input.data || input.data->placements.empty()) {
        return false;
    }
    input.lodCount = static_cast<uint32_t>(definition.LodHeights().size());
    std::copy(definition.LodHeights().begin(), definition.LodHeights().end(), input.lodHeights.begin());
    InstanceBounds bounds;
    setSnapshotTimer.Finish();
    for (const auto& sourcePart : definition.Parts()) {
        if (!AppendInstancePart(build, sourceView, sourcePart, input, bounds)) {
            input.parts.clear();
            break;
        }
    }
    if (input.parts.empty()) {
        return false;
    }
    if (sourceView.owner) {
        input.world = sourceView.owner->transform.GetWorldMatrix();
    }
    input.localBoundsCenter = bounds.center;
    input.localBoundsRadius = bounds.radius + bounds.windBounds;
    result = std::move(input);
    return true;
}

}

void CollectViewInstanceInputs(const RenderViewInputs& context, renderer::MeshViewInputs& snapshot,
    const RenderSelectionLookup& selection, RenderMaterialResolver& materialResolver)
{
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Instances");
    InstancePhaseTimes phases = BeginInstancePhases();
    InstanceMaterialMap& instanceMaterials = InstanceMaterialCache(context);
    // 入力元の収集 (1/3): 有効な InstancedMeshComponent から、定義・スナップショット・変換・レイヤー・植生の予算を集める。
    std::vector<InstanceSourceView> sources;
    for (EntityID entity : context.scene.GetEntities<InstancedMeshComponent>()) {
        InstanceSourceView source;
        if (ReadSceneInstanceSource(context, selection, entity, phases, source)) {
            sources.push_back(std::move(source));
        }
    }
    // 入力元の収集 (2/3): 編集プレビューを、Scene と別の識別子で加える。
    AppendPreviewInstanceSources(context, sources);
    // 入力元ごとの組み立て (3/3): LOD の高さを写し、パーツのメッシュ・材質を解決する。
    // 不透明でない・解決できない・スキン付きのパーツがあれば、その入力は描かない。
    const InstanceBuildContext build{ context, materialResolver, instanceMaterials, phases };
    for (auto& sourceView : sources) {
        renderer::RenderInstanceInput input;
        if (BuildInstanceInput(build, sourceView, input)) {
            snapshot.instances.push_back(std::move(input));
        }
    }
    PublishInstancePhases(phases);
}

}
