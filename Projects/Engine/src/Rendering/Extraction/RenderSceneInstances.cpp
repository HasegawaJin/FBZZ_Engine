/// @file    RenderSceneInstances.cpp
/// @brief   配置セットと編集中のプレビューをインスタンス描画入力へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderExtractionPhases.hpp"
#include "RenderObjectBounds.hpp"
#include "RenderSceneMaterialBindings.hpp"
#include "RenderSceneMaterialResolver.hpp"
#include "../../Scene/Geometry/MeshReference.hpp"
#include "../Passes/Debug/SelectionPasses.hpp"
#include "../../Asset/Model/MeshFilePreload.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/AssetCacheStamp.hpp>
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
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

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

/// @brief 配置パーツ 1 つの参照を解決した結果。
struct InstancePartBinding {
    ResolvedMeshReference mesh; ///< 解決済みのメッシュ参照。組み込み形状と、まだ解決していない参照では無効。
    MaterialComponent* material = nullptr; ///< InstanceBindingCache::materials が持つ、このパーツの材質。まだ引いていなければ nullptr。
    bool preloaded = false; ///< メッシュの先読みを頼んだか。読めない参照を、毎フレーム頼み直さないための印。
};

/// @brief 配置定義 1 つの、パーツの解決結果。
struct InstanceSetBinding {
    uint64_t revision = 0; ///< parts を解決した定義の版 (InstanceSetData::revision)。0 は未解決。
    std::vector<InstancePartBinding> parts; ///< InstanceSetAsset::Parts と同じ並びの解決結果。
};

/// @brief 配置パーツの解決結果。長い参照文字列を、配置セットの数だけ毎フレーム引き直さないために持ち越す。
struct InstanceBindingCache {
    asset::AssetCacheStamp stamp; ///< 中身を作った時点の版。
    std::unordered_map<std::string, MaterialComponent> materials; ///< 参照文字列ごとの、配置パーツの材質。
    std::unordered_map<const asset::InstanceSetAsset*, InstanceSetBinding> sets; ///< 配置定義ごとの、パーツの解決結果。
};

/// @brief 描画資源・アセット・参照先の索引が有効な間だけ、配置パーツの解決結果を共有する。
InstanceBindingCache& CurrentInstanceBindings(const RenderViewInputs& context)
{
    static InstanceBindingCache cache;
    // Play 停止時には描画デバイスが残っていても、Play 中だけに読み込んだ材質が解放される。
    if (cache.stamp.Advance(asset::AssetCacheStamp::Current(context.resources))) {
        cache.sets.clear();
        cache.materials.clear();
    }
    return cache;
}

/// @brief 配置定義のパーツの解決結果を返す。定義の中身が変わっていたら、解決前の状態へ戻す。
std::vector<InstancePartBinding>& BindInstanceParts(InstanceBindingCache& cache, const asset::InstanceSetAsset& definition)
{
    auto& binding = cache.sets[&definition];
    // 版は定義の実体が替わっても重ならないので、解放された定義と同じ番地に別の定義が載っても見分けられる。
    const auto snapshot = definition.Snapshot();
    const uint64_t revision = snapshot ? snapshot->revision : 0;
    if (revision == 0 || binding.revision != revision) {
        binding.revision = revision;
        binding.parts.assign(definition.Parts().size(), InstancePartBinding{});
    }
    return binding.parts;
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
    input.lodBlend = component->m_lodBlend;
    input.shadowLod = static_cast<uint32_t>(std::max(0, component->m_shadowLod));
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
    InstanceBindingCache& bindings;            ///< 配置パーツの参照を解決した結果。
    InstancePhaseTimes& phases;                ///< 工程別の経過時間。
    const std::vector<InstanceSourceView>& sources; ///< この収集で組み立てる入力元のすべて。
    std::optional<asset::detail::MeshFilePreload>& preload; ///< 初めて使うメッシュが現れたときに始める先読み。
};

/// @brief 初めて使うメッシュを、これから組み立てる入力元の分までまとめて先読みに頼む。
/// @note シーンを開いた直後は、数十個の配置セットが同じフレームに現れる。1 つずつ解決すると、ファイルを開く待ちがその数だけ並ぶ。
void PreloadNewMeshes(const InstanceBuildContext& build)
{
    asset::detail::MeshPreloadRequest request;
    for (const auto& source : build.sources) {
        auto& bindings = BindInstanceParts(build.bindings, *source.definition);
        const auto parts = source.definition->Parts();
        for (size_t index = 0; index < bindings.size(); ++index) {
            if (!std::exchange(bindings[index].preloaded, true)) {
                request.meshes.push_back(parts[index].meshPath);
            }
        }
    }
    build.preload.emplace(request);
}

/// @brief パーツの材質を解決して part.mesh.material へ写す。
void ResolveInstancePartMaterial(const InstanceBuildContext& build, MaterialComponent& partMaterialComponent,
    renderer::RenderMaterial& material)
{
    const auto& context = build.context;
    auto& materialResolver = build.materialResolver;
    materialResolver.ApplySlotState(partMaterialComponent, material);
    // 同じ材質のパーツが先に解決した結果か、前のフレームから変わっていない自分の結果があれば、それを使う。
    if (materialResolver.CopySynchronized(partMaterialComponent, context.resources, false, 0, material, TexturedDefaultSharing::Allow)
        || materialResolver.CopyUnchanged(partMaterialComponent, 0, context.resources, false, 0, material)) {
        return;
    }

    const auto* preparedParams = materialResolver.Prepare(partMaterialComponent, 0, context.resources, false);
    const auto* synchronizedMaterial = SyncMaterialSlotPrepared(partMaterialComponent, 0, context.resources, false, 0, preparedParams);
    CopyResolvedMaterial(material, synchronizedMaterial, context.resources, partMaterialComponent, materialResolver);
    RememberSlotMaterial(partMaterialComponent, 0, context.resources, synchronizedMaterial, material);
    materialResolver.RememberSynchronized(partMaterialComponent, context.resources, false, 0, material, TexturedDefaultSharing::Allow);
}

/// @brief パーツ 1 つのメッシュ・材質を解決して input へ加え、境界へ合成する。
/// @return 不透明でない・解決できない・スキン付きなら false (その入力は描かない)。
bool AppendInstancePart(const InstanceBuildContext& build, const InstanceSourceView& sourceView,
    const asset::InstanceMeshPart& sourcePart, InstancePartBinding& binding, renderer::RenderInstanceInput& input,
    InstanceBounds& bounds)
{
    auto& phases = build.phases;
    detail::RenderPhaseTimer<> meshTimer(phases.meshAndBoundsNs, phases.collect);
    auto* mesh = FindResolvedMesh(binding.mesh);
    if (!mesh) {
        if (!binding.preloaded) {
            PreloadNewMeshes(build);
        }
        mesh = ResolveMeshPath(sourcePart.meshPath, build.context.resources);
        binding.mesh = FindMeshReference(sourcePart.meshPath);
    }
    if (!mesh || mesh->isSkinned || mesh->indexCount == 0) {
        return false;
    }
    renderer::RenderInstancePart part;
    part.mesh = sourceView.owner ? ExtractMesh(*sourceView.owner, *mesh)
        : ExtractMesh(input.world, ComputeWorldBoundsScale(input.world), *mesh);
    part.lod=sourcePart.lod;
    part.tint=sourcePart.tint;
    meshTimer.Finish();
    detail::RenderPhaseTimer<> materialTimer(phases.materialNs, phases.collect);
    // 配置データには元の参照を残し、索引が変わるまで同じ GUID の解決とパスヒントの検査は一度に留める。
    if (!binding.material) {
        auto [entry, inserted] = build.bindings.materials.try_emplace(sourcePart.materialPath);
        if (inserted) {
            entry->second.SetMaterialPath(asset::DecodeGuidRef(sourcePart.materialPath));
        }
        binding.material = &entry->second;
    }
    auto& partMaterialComponent = *binding.material;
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
    const auto sourceParts = definition.Parts();
    auto& partBindings = BindInstanceParts(build.bindings, definition);
    input.parts.reserve(sourceParts.size());
    for (size_t index = 0; index < sourceParts.size(); ++index) {
        if (!AppendInstancePart(build, sourceView, sourceParts[index], partBindings[index], input, bounds)) {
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
    InstanceBindingCache& bindings = CurrentInstanceBindings(context);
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
    std::optional<asset::detail::MeshFilePreload> preload;
    const InstanceBuildContext build{ context, materialResolver, bindings, phases, sources, preload };
    for (auto& sourceView : sources) {
        renderer::RenderInstanceInput input;
        if (BuildInstanceInput(build, sourceView, input)) {
            snapshot.instances.push_back(std::move(input));
        }
    }
    PublishInstancePhases(phases);
}

}
