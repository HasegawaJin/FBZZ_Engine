/// @file    RenderSceneMaterials.cpp
/// @brief   ビューの需要に応じて物体の材質を同期し、省略したバインディングを復元する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderExtractionPhases.hpp"
#include "RenderSceneMaterialBindings.hpp"
#include "RenderSceneMaterialDemand.hpp"
#include "RenderSceneMaterialResolver.hpp"
#include "../Passes/Debug/SelectionPasses.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Engine/Rendering/Passes/GeometryRoute.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <cmath>

namespace fbzz::scene {

namespace render_extraction_detail {

namespace {

struct MaterialPhaseTimes {
    int64_t stateSlotsNs = 0;
    int64_t projectionReuseNs = 0;
    int64_t parameterPreparationNs = 0;
    int64_t syncCopyTexturesNs = 0;
    int64_t rayInputsNs = 0;
};

MaterialSlot& LoadMaterialSlot(MaterialComponent& component, renderer::RenderMeshItem& item,
    RenderMaterialResolver& resolver)
{
    // 材質資産の同期は抽出の前に SyncRenderSceneState が済ませている。ここは同期済みのスロットを読むだけ。
    auto& slot = component.SlotAt(item.Geometry().materialSlot);
    item.slotVisible = slot.visible;
    item.visible = component.enabled && slot.visible;
    resolver.ApplySlotState(slot, item.material, item.visible);
    return slot;
}

/// @brief テクスチャ要求に使う投影サイズを、次の 2 の冪へ切り上げる。
/// @note ストリーミングの品質段は floor(log2(テクスチャの長辺 / 画素数)) で決まる。長辺が 2 の冪なら、
/// @note 画素数を同じ 2 の冪の区間で切り上げても選ばれる段は変わらず、2 の冪でない長辺でも高品質側へ最大 1 段寄るだけで、粗くはならない。
/// @note 切り上げると、同じ区間に入る物体 (同じ材質の 22 台の車の部品など) が 1 回の同期結果を共有できる。
/// @see StreamedTextureResolver::QualityForScreenSize
float QuantizeTextureRequestPixels(float pixels)
{
    if (!(pixels > 0.0f) || !std::isfinite(pixels)) {
        return pixels;
    }
    return std::exp2(std::ceil(std::log2(pixels)));
}

/// @brief 項目の材質を同期するときの、ビュー共通の環境。
struct MaterialSyncEnv {
    const RenderViewInputs& context;           ///< 描画ビューの文脈。
    RenderMaterialResolver& materialResolver;  ///< 材質の解決器。
    bool rayTracingInputs;                     ///< レイトレーシング用の入力を作るか。
    MaterialPhaseTimes& phases;                ///< 工程別の経過時間。
    MaterialDemandTraceScope* trace;           ///< 需要の追跡 (無効なら nullptr)。
};

/// @brief 材質を同期する項目 1 つ分の対象。
struct ItemMaterialTarget {
    const renderer::RenderObject& object;      ///< 項目を持つ物体。
    renderer::RenderMeshItem& item;            ///< 同期する描画項目。
    MaterialComponent& component;              ///< 材質コンポーネント。
    const MaterialSlot& slot;                  ///< 項目が使う材質スロット。
};

/// @brief 投影サイズの要求と、画面上の画素数が正の要求を数える。
void CountProjectedTextureRequest(MaterialDemandTraceScope& trace, bool projectedTextureRequest, float screenPixels)
{
    if (projectedTextureRequest) {
        ++trace.Counters().projectedTextureRequestItems;
    }
    if (screenPixels > 0.0f) {
        ++trace.Counters().positiveScreenPixelRequests;
    }
}

/// @brief 正規化した材質パラメーターのコピー量を数える (有効な材質だけ)。
void CountCopiedParameterBytes(MaterialDemandTraceScope& trace, const renderer::RenderMaterial& material)
{
    if (material.valid) {
        trace.Counters().canonicalCopiedLogicalBytes += material.gbufferParams.size();
    }
}

/// @brief 同期の結果 (非 null・返したパラメーターのバイト数・エラー代替) を数える。
void CountSyncResult(MaterialDemandTraceScope& trace, const renderer::Material* synchronizedMaterial)
{
    if (!synchronizedMaterial) {
        return;
    }
    auto& counters = trace.Counters();
    ++counters.syncNonNullItems;
    counters.syncReturnedParameterBytes += synchronizedMaterial->paramData.size();
    if (renderer::IsErrorShader(synchronizedMaterial->shaderPath)) {
        ++counters.errorFallbackItems;
    }
}

template<bool DIAGNOSTICS_ENABLED, bool DEMAND_TRACE_ENABLED, bool RESTORING_BINDINGS = false>
void SynchronizeItemMaterial(const MaterialSyncEnv& env, const ItemMaterialTarget& target)
{
    const auto& context = env.context;
    const auto& object = target.object;
    auto& item = target.item;
    auto& component = target.component;
    auto& materialResolver = env.materialResolver;
    auto& phases = env.phases;
    auto* trace = env.trace;
    const bool rayTracingInputs = env.rayTracingInputs;
    auto& material = item.material;
    detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> projectionReuseTimer(phases.projectionReuseNs);
    // レイは画面外にも到達するため、カメラへの投影サイズを要求しない。
    const bool projectedTextureRequest = !rayTracingInputs
        && renderer::ResolveGeometryRoute(material.capabilities, true) == renderer::GeometryRoute::GBuffer;
    // スキンドメッシュはアニメーション姿勢を含む物体全体の境界を使う。
    // 要求は 2 の冪の区間へ切り上げる。同じ区間の項目は同じ要求になり、テクスチャ付きの既定値も同期結果を共有できる。
    const float screenPixels = projectedTextureRequest
        ? QuantizeTextureRequestPixels(EstimateRenderTexturePixels(object, item, context.camera.m_position,
              context.cullProjScaleY, context.height, context.cullOrthographic))
        : 0.0f;
    if constexpr (DEMAND_TRACE_ENABLED) {
        CountProjectedTextureRequest(*trace, projectedTextureRequest, screenPixels);
    }
    // レイ用の表面は物体ごとの変形とテクスチャ世代を使うため、スロットごとに同期する。
    // テクスチャ付きの既定値も共有してよい: 鍵は区間へ切り上げた要求そのもので、同じ鍵の項目はストリーミングへ同じ要求を出す
    // (共有で同期を省いても、テクスチャごとの最大要求は変わらない)。返すテクスチャのハンドルは要求の大きさに依らない。
    if (!rayTracingInputs && materialResolver.CopySynchronized(target.slot, context.resources, object.skinned, screenPixels, material,
            TexturedDefaultSharing::Allow)) {
        if constexpr (DEMAND_TRACE_ENABLED) {
            ++trace->Counters().synchronizedReuseItems;
            CountCopiedParameterBytes(*trace, material);
        }
        return;
    }
    projectionReuseTimer.Finish();
    detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> preparationTimer(phases.parameterPreparationNs);
    const auto* preparedParams = materialResolver.Prepare(component, item.Geometry().materialSlot, context.resources, object.skinned);
    preparationTimer.Finish();
    detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> syncCopyTimer(phases.syncCopyTexturesNs);
    if constexpr (DEMAND_TRACE_ENABLED && !RESTORING_BINDINGS) {
        ++trace->Counters().syncAttempts;
    }
    const auto* synchronizedMaterial = SyncMaterialSlotPrepared(component, item.Geometry().materialSlot, context.resources,
        object.skinned, screenPixels, preparedParams);
    if constexpr (DEMAND_TRACE_ENABLED) {
        if constexpr (RESTORING_BINDINGS) {
            ++trace->Counters().syncAttempts;
        }
        CountSyncResult(*trace, synchronizedMaterial);
    }
    // 同期中にコールバックが走るため、以後はスロットの参照を取り直す。
    CopyResolvedMaterial(material, synchronizedMaterial, context.resources, component.SlotAt(item.Geometry().materialSlot), materialResolver);
    if constexpr (DIAGNOSTICS_ENABLED) {
        if (rayTracingInputs) {
            syncCopyTimer.Finish();
        }
    }
    detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> rayInputsTimer(phases.rayInputsNs, rayTracingInputs);
    if (rayTracingInputs) {
        // 拡張 (レイトレーシングなど) が、変形の検証と自分の材質入力のペイロードへの搭載を行う。
        RenderExtensionRegistry::Instance().ExtractMaterial(
            {synchronizedMaterial, component.SlotAt(item.Geometry().materialSlot), context.resources, item,
             object.skinned, RESTORING_BINDINGS}, material);
    } else {
        materialResolver.RememberSynchronized(component.SlotAt(item.Geometry().materialSlot), context.resources, object.skinned, screenPixels, material,
            TexturedDefaultSharing::Allow);
    }
    if constexpr (DEMAND_TRACE_ENABLED) {
        CountCopiedParameterBytes(*trace, material);
    }
}

/// @brief ビューの材質バインディングを準備する間、工程をまたいで共有する入力と結果。
struct ViewMaterialPass {
    const RenderViewInputs& context;                            ///< 描画ビューの文脈。
    renderer::RenderInputs& snapshot;                           ///< 材質を同期する描画入力。
    const RenderSelectionLookup& selection;                     ///< 選択状態の照会。
    bool rayTracingInputs;                                      ///< レイトレーシング用の入力を作るか。
    MaterialDemandTraceScope& trace;                            ///< 需要の追跡。
    RenderMaterialResolver& materialResolver;                   ///< 材質の解決器。
    MaterialPhaseTimes& phases;                                 ///< 工程別の経過時間。
    const material_demand_detail::View& demandView;             ///< 抽出開始時の需要ビュー。
    const material_demand_detail::PreparedView& preparedView;   ///< 需要判定の準備済みビュー。
    ViewMaterialResult& result;                                 ///< 省略した項目と選択物体の記録先。
};

/// @brief 物体の項目ごとに、スロットの材質を読み、色パスで見えない項目を除き、需要判定で不要と証明できた項目は同期を省く。
/// @note 残りは材質をその場で同期する。
template<bool DIAGNOSTICS_ENABLED, bool DEMAND_TRACE_ENABLED>
void ProcessObjectItems(ViewMaterialPass& pass, const renderer::RenderObject& object,
    material_demand_detail::ObjectEvaluator& demandEvaluator, MaterialComponent& materialComponent)
{
    auto& snapshot = pass.snapshot;
    auto& materialDemandTrace = pass.trace;
    const MaterialSyncEnv env{ pass.context, pass.materialResolver, pass.rayTracingInputs, pass.phases, &pass.trace };
    for (uint32_t itemIndex = object.firstItem; itemIndex < object.firstItem + object.itemCount; ++itemIndex) {
        detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> slotStateTimer(pass.phases.stateSlotsNs);
        auto& item = snapshot.items[itemIndex];
        const auto& slot = LoadMaterialSlot(materialComponent, item, pass.materialResolver);
        slotStateTimer.Finish();
        if constexpr (DEMAND_TRACE_ENABLED) {
            ++materialDemandTrace.Counters().consideredItems;
        }
        if (!object.colorEligible || !item.visible) {
            continue;
        }
        const auto demand = demandEvaluator.Evaluate(item);
        if constexpr (DEMAND_TRACE_ENABLED) {
            auto& counters = materialDemandTrace.Counters();
            ++counters.syncEligibleItems;
            counters.eligibleDeclaredVertices += item.Geometry().vertexCount;
            counters.eligibleDeclaredIndices += item.Geometry().indexCount;
            materialDemandTrace.CountPotential(pass.demandView, item, demand);
        }
        // 形状と設定を保持し、カリング判定を通していない未解決の形状では従来どおり材質を同期する。
        if (demand.reasons == 0 && (demand.cameraEvaluated || !demand.matchesView)) {
            pass.result.omittedItemIndices.push_back(itemIndex);
            if constexpr (DEMAND_TRACE_ENABLED) {
                ++materialDemandTrace.Counters().omittedBindingItems;
            }
            continue;
        }
        SynchronizeItemMaterial<DIAGNOSTICS_ENABLED, DEMAND_TRACE_ENABLED>(env, { object, item, materialComponent, slot });
    }
}

/// @brief ビューの全物体について、選択状態を求め、項目の材質を同期または省略する。
template<bool DIAGNOSTICS_ENABLED, bool DEMAND_TRACE_ENABLED>
void ProcessViewMaterials(ViewMaterialPass& pass)
{
    auto& phases = pass.phases;
    const auto& context = pass.context;
    detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> setupTimer(phases.stateSlotsNs);
    // オブジェクトごとの準備: 選択状態を求め、材質 Component が無い場合も未割当として扱う。
    const bool hasSelection = !context.settings.selection.selectedObjects.empty();
    const auto objects = pass.snapshot.Objects();
    auto& flags = pass.snapshot.EditView().selection.EditFlags();
    if (hasSelection) {
        flags.reserve(objects.size());
    }
    setupTimer.Finish();
    for (uint32_t ordinal = 0; ordinal < objects.size(); ++ordinal) {
        const auto& object = objects[ordinal];
        material_demand_detail::ObjectEvaluator demandEvaluator(pass.preparedView, object);
        detail::RenderPhaseTimer<DIAGNOSTICS_ENABLED> objectStateTimer(phases.stateSlotsNs);
        auto* owner = context.scene.GetGameObject({ object.sourceIndex, object.sourceGeneration });
        const bool selected = hasSelection ? owner && pass.selection.Contains(owner->GetID()) : object.selected;
        if (hasSelection) {
            flags.push_back(selected);
        }
        if (selected) {
            pass.result.selectedOrdinals.push_back(ordinal);
        }
        auto* materialComponent = owner ? owner->GetComponent<MaterialComponent>() : nullptr;
        // Component 自体が無い場合も未割当として可視化し、シーンへ自動追加しない。
        std::optional<MaterialComponent> unassigned;
        if (!materialComponent) {
            materialComponent = &unassigned.emplace();
        }
        // Material の解決失敗はスロット単位で代替し、他の submesh を巻き添えにしない。
        objectStateTimer.Finish();
        ProcessObjectItems<DIAGNOSTICS_ENABLED, DEMAND_TRACE_ENABLED>(pass, object, demandEvaluator, *materialComponent);
    }
}

/// @brief 計測の有無と需要の追跡の有無の組み合わせごとに処理を分け、計測しないときの余計な処理を避ける。
template<bool DIAGNOSTICS_ENABLED>
void RunViewMaterials(ViewMaterialPass& pass)
{
    if (pass.trace.Active()) {
        ProcessViewMaterials<DIAGNOSTICS_ENABLED, true>(pass);
    }
    else {
        ProcessViewMaterials<DIAGNOSTICS_ENABLED, false>(pass);
    }
}

/// @brief 診断フィルターが Materials を指しているときだけ、工程の計測を有効にする。
bool ShouldCollectMaterialPhases()
{
    if (!profiler::Profiler::IsEnabled()) {
        return false;
    }
    const auto requestedFilter = profiler::Profiler::GetRequestedCaptureFilter();
    // 要求スコープが完全一致したときだけ計測し、外部サンプルは適用済みのフレームフィルターに従う。
    return requestedFilter.scope == "RenderSceneExtractor::Materials"
        && (requestedFilter.category.empty() || requestedFilter.category == "Rendering");
}

/// @brief 5 工程の計測値をプロファイラーへ送る。
void PublishMaterialPhases(const MaterialPhaseTimes& phases)
{
    // 5 工程の計測値は計時・集計コストを含み、Materials とその上位の自己時間は求められない。
    profiler::Profiler::PushSample({"RenderSceneExtractor::Materials::StateSlots","Rendering"},static_cast<double>(phases.stateSlotsNs)/1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Materials::ProjectionReuse","Rendering"},static_cast<double>(phases.projectionReuseNs)/1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Materials::ParameterPreparation","Rendering"},static_cast<double>(phases.parameterPreparationNs)/1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Materials::SyncCopyTextures","Rendering"},static_cast<double>(phases.syncCopyTexturesNs)/1000000.0);
    profiler::Profiler::PushSample({"RenderSceneExtractor::Materials::RayInputs","Rendering"},static_cast<double>(phases.rayInputsNs)/1000000.0);
}

}

void ReadMeshMaterialFlags(Scene& scene, renderer::MeshRenderInputs& snapshot, bool extractItemMaterialState)
{
    std::optional<RenderMaterialResolver> materialResolver;
    if (extractItemMaterialState) {
        materialResolver.emplace();
    }
    for (auto& object : snapshot.geometry.EditObjects()) {
        auto* owner = scene.GetGameObject({ object.sourceIndex, object.sourceGeneration });
        const auto* materialComponent = owner ? owner->GetComponent<MaterialComponent>() : nullptr;
        if (!materialComponent) {
            object.colorEligible = true;
            continue;
        }
        object.colorEligible = materialComponent->enabled;
        // 全抽出では SyncRenderSceneState が同期した値を使うため、ここでスロットを読むのは形状単独抽出に限る。
        if (!materialResolver) {
            continue;
        }
        for (uint32_t itemIndex = object.firstItem; itemIndex < object.firstItem + object.itemCount; ++itemIndex) {
            auto& item = snapshot.items[itemIndex];
            const auto& slot = materialComponent->SlotAt(item.Geometry().materialSlot);
            item.slotVisible = slot.visible;
            item.visible = materialComponent->enabled && slot.visible;
            item.material.capabilities = materialResolver->ReadSlotCapabilities(slot);
        }
    }
}

ViewMaterialResult PrepareViewMaterialBindings(const RenderViewInputs& context, renderer::RenderInputs& snapshot,
    const RenderSelectionLookup& selection, bool rayTracingInputs, MaterialDemandTraceScope& materialDemandTrace,
    RenderMaterialResolver& materialResolver)
{
    const auto materialsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSceneExtractor::Materials", "Rendering"));
    const bool collectMaterialPhases = ShouldCollectMaterialPhases();
    MaterialPhaseTimes phases;
    if (materialDemandTrace.Active()) {
        auto& counters = materialDemandTrace.Counters();
        counters.snapshotSerial = snapshot.snapshotSerial;
        counters.renderObjects = snapshot.Objects().size();
        counters.renderItems = snapshot.items.size();
    }
    auto initialDemandView = CurrentMaterialDemandView(context, rayTracingInputs);
    std::optional<math::Frustum> initialDemandFrustum;
    if (initialDemandView.culling.frustum) {
        initialDemandFrustum = *initialDemandView.culling.frustum;
        initialDemandView.culling.frustum = &*initialDemandFrustum;
    }
    // 抽出開始時のビューだけを共有し、終了時と消費直前の修復判定ではそれぞれ最新ビューを評価する。
    const material_demand_detail::PreparedView preparedDemandView(initialDemandView);
    ViewMaterialResult result;
    ViewMaterialPass pass{ context, snapshot, selection, rayTracingInputs, materialDemandTrace, materialResolver,
        phases, initialDemandView, preparedDemandView, result };
    if (collectMaterialPhases) {
        RunViewMaterials<true>(pass);
        PublishMaterialPhases(phases);
    } else {
        RunViewMaterials<false>(pass);
    }
    profiler::Profiler::EndScope(materialsProfile);

    CollectViewInstanceInputs(context, snapshot.EditView(), selection, materialResolver);
    return result;
}

/// @note 省略した項目を需要判定なしで一度ずつ復元し、同期中のコールバックで再試行しない。
void RestoreMaterialBindings(const RenderViewInputs& context, renderer::RenderInputs& snapshot, std::span<const uint32_t> omittedItemIndices,
                             MaterialDemandTraceScope* trace)
{
    RenderMaterialResolver materialResolver(&context.resources);
    const bool rayInputs = CurrentRayMaterialInputs(context);
    if (trace) {
        auto& counters = trace->Counters();
        ++counters.bindingFallbacks;
        counters.restoredBindingItems += omittedItemIndices.size();
        counters.omittedBindingItems -= omittedItemIndices.size();
        counters.provenNoDemandItems -= omittedItemIndices.size();
        counters.conservativeUnionItems += omittedItemIndices.size();
        counters.unknownConsumerItems += omittedItemIndices.size();
        counters.consumerScopeCertified = 0;
    }
    MaterialPhaseTimes phases;
    const auto restoreBindings = [&]<bool DEMAND_TRACE_ENABLED>() {
        for (uint32_t itemIndex : omittedItemIndices) {
            if (itemIndex >= snapshot.items.size()) {
                continue;
            }
            auto& item = snapshot.items[itemIndex];
            if (item.Geometry().objectIndex >= snapshot.Objects().size()) {
                continue;
            }
            const auto& object = snapshot.Objects()[item.Geometry().objectIndex];
            auto* owner = context.scene.GetGameObject({object.sourceIndex, object.sourceGeneration});
            auto* materialComponent = owner ? owner->GetComponent<MaterialComponent>() : nullptr;
            std::optional<MaterialComponent> unassigned;
            if (!materialComponent) {
                materialComponent = &unassigned.emplace();
            }
            const auto& slot = LoadMaterialSlot(*materialComponent, item, materialResolver);
            if (!object.colorEligible || !item.visible) {
                continue;
            }
            const MaterialSyncEnv env{ context, materialResolver, rayInputs, phases, trace };
            SynchronizeItemMaterial<false, DEMAND_TRACE_ENABLED, true>(env, { object, item, *materialComponent, slot });
        }
    };
    if (trace) {
        restoreBindings.template operator()<true>();
    }
    else {
        restoreBindings.template operator()<false>();
    }
}

}

float EstimateRenderTexturePixels(const renderer::RenderObject& object,
    const renderer::RenderMeshItem& item, const math::Vector3& cameraPosition,
    float projectionScaleY, uint32_t height, bool orthographic)
{
    const auto boundsCenter = object.skinned ? object.boundsCenter : item.Geometry().boundsCenter;
    const float boundsRadius = object.skinned ? object.boundsRadius : item.Geometry().boundsRadius;
    if (!(projectionScaleY > 0.0f) || !(boundsRadius > 0.0f) || height == 0) {
        return 0.0f;
    }
    const float cameraDistance = (boundsCenter - cameraPosition).Length();
    if (!orthographic && cameraDistance <= boundsRadius) {
        return static_cast<float>(height);
    }
    return boundsRadius * projectionScaleY * static_cast<float>(height) / (orthographic ? 1.0f : cameraDistance);
}

}
