/// @file    ViewBuildPlanning.cpp
/// @brief   ビューの組み立てのたびに戻す値と、パスを登録する前に決める計画値 (描画計画・水の媒質・SSR)。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include "ViewPipelineInternal.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <algorithm>
#include <cstdlib>

namespace fbzz::renderer::view_pipeline_detail {
namespace {

void ClearWaterMediumInputs(RenderViewInputs& context, RenderViewResources& view)
{
    // 水の媒質 (水中の光の通り方を表す資源) の使用予定と、媒質の表・水域の一覧を空に戻す。
    context.waterMediumPlanned = false;
    context.waterInterfacePlanned = false;
    view.waterMedium.ClearTable();
}

void ApplyWaterPassOverrides(RenderViewInputs& context, RenderViewResources& view)
{
    // 設定でパスが無効にされたときの水の扱いを反映する。水界面のパスが無効なら使わない予定にする。
    // 水の媒質アトラスのパスが無効なら、無効になった水域の持ち主の印を後続パスへ伝えたうえで、媒質の入力を空にする。
    const auto& settings = context.settings;
    if (!settings.IsPassEnabled("WaterInterface")) {
        context.waterInterfacePlanned = false;
    }
    if (settings.IsPassEnabled("WaterMediumAtlas")) {
        return;
    }

    // アトラスを止めたビューでも、無効になった水域を後続パスに伝える。
    if (context.renderInputs) {
        const auto& water = context.renderInputs->View().water;
        auto& disabledOwners = view.waterMedium.disabledOwnerKeys;
        for (const auto& body : view.waterMedium.bodies) {
            if (body.waterInputIndex >= water.size()) {
                continue;
            }
            const uint64_t owner = water[body.waterInputIndex].medium.stableOwnerKey;
            if (std::find(disabledOwners.begin(), disabledOwners.end(), owner) == disabledOwners.end()) {
                disabledOwners.push_back(owner);
            }
        }
    }
    ClearWaterMediumInputs(context, view);
}

/// @brief SSR の計算と合成を 1 つのキュー内の記録にまとめてよいかを判定する。判定の唯一の定義。
/// @param[in] ctx 当該ビューの入力 (デバイスの能力・外部反射の計画・設定のうち TAA とパスの上書きを読む)。
/// @return まとめてよいとき true。結果は RenderScreenSpaceState::ssrQueueComposite へ載せる。
/// @note ssrPassPlanned を決めるのと同じ時に 1 回だけ呼ぶ。SSR のパスは結果を状態から読む。
bool ResolveSsrQueueComposite(const RenderViewInputs& ctx)
{
    // SSR の計算と合成を、描画キューとは別の「キュー内の記録」にまとめて入れてよいかを判定する。
    // 条件が合わないとき (TAA 有効、外部反射の解決あり、パスの上書きありなど) は、通常どおりその場の順序で記録する。
    // 環境変数 FBZZ_RASTER_SSR_FORCE_SYNC=1 のとき、常に同期経路にする。同じバイナリで 2 つの経路を見比べるための切り替えで、起動後に最初の 1 回だけ読む。
    static const bool forceSynchronous = [] {
        const char* value = std::getenv("FBZZ_RASTER_SSR_FORCE_SYNC");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    // bindless (テクスチャを番号で自由に参照できる仕組み) が使え、ほかの反射処理と順序を合わせる必要が無いときだけ true。
    return !forceSynchronous && ctx.info.GetCapabilities().bindless && !ctx.externalReflectionResolvePlanned
        && !ctx.settings.taa.enabled && ctx.settings.graph.passOverrides.empty();
}

bool IsSsrPlanned(const RenderViewInputs& context, const RenderViewResources& view, const OpaqueRenderPlan& opaquePlan)
{
    // SSR (画面空間の反射) をこのビューで使うかを判定する。
    // 必要な資源と、書き手のパス (GBuffer や HDR を作るパス) と、反射を読むパスが全部有効な場合だけ true。永続する資源が残っていても、今フレームの書き手がいなければ使わない。
    const auto& settings = context.settings;
    if (!settings.ssr.enabled || !opaquePlan.HasScreenSpaceInputs() || !settings.IsPassEnabled("SSR")) {
        return false;
    }

    // 永続 GBuffer や HDR が生きていても、今フレームの書き手が無ければ SSR は使わない。
    const bool writesScreenSpaceInputs = opaquePlan.UsesDeferredLighting()
        ? settings.IsPassEnabled("DeferredGBuffer") && settings.IsPassEnabled("DeferredDepthCopy")
            && settings.IsPassEnabled("DeferredLighting")
        : settings.IsPassEnabled("DepthNormalPrepass") && settings.IsPassEnabled("ForwardOpaque");
    if (!writesScreenSpaceInputs) {
        return false;
    }

    // 反射を読むパス (外部反射なら照明の合成、そうでなければ SSR の解決) と、SSR のシェーダー・GBuffer があるか。
    auto& resources = context.resources;
    const auto ssrShader = OwnedHandle(resources, &PostProcessResources::ssrShader);
    const auto ssrResolveShader = OwnedHandle(resources, &PostProcessResources::ssrResolveShader);
    const bool readsReflection = context.externalReflectionResolvePlanned
        ? settings.IsPassEnabled("ReflectionSourceLighting")
        : settings.IsPassEnabled("SSRResolve") && resources.Get(ssrResolveShader)
            && resources.Get(ReadPart<CommonRenderResources>(context).causticsPSO);
    return readsReflection && resources.Get(ssrShader)
        && view.width != 0 && resources.Get(view.gbuffer);
}

} // namespace
    context.forwardOpaqueFirst = false;

void ResetPerBuildPassFlags(RenderViewInputs& context, const RenderExtensionList& renderExtensions)
{
    // ビューを組み立てるたびに初期化する印 (SSR や外部反射を使う予定か) をリセットし、各拡張の組み立て開始の処理を呼ぶ。
    context.ssrPassPlanned = false;
    context.ssrQueueComposite = false;
    context.externalReflectionResolvePlanned = false;
    for (const auto& extension : renderExtensions) {
        extension->BeginViewBuild(context);
    }
}

void ResetWaterAndTaaState(RenderViewInputs& context, RenderViewResources& view)
{
    // 水の状態を初期化する。TAA が無効なビューでは、TAA の履歴と深度の記録も捨てる (古い履歴を次回に使わないため)。
    ClearWaterMediumInputs(context, view);
    context.waterMediumQualityLimited = false;
    view.waterMedium.disabledOwnerKeys.clear();
    view.waterMedium.qualityLimitedOwnerKeys.clear();

    if (context.settings.IsTaaActive()) {
        return;
    }
    view.taa.Invalidate();
    view.taa.previousDepthInputs.clear();
    view.taa.currentDepthInputs.clear();
}

void PrepareViewPlan(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared,
    const RenderExtensionList& renderExtensions)
{
    // 拡張にビューの準備をさせ、通常の描画計画を解決し、その結果を拡張へ渡して、拡張固有の計画を決めさせる。
    const auto scope = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ViewExtensionPreparation", "Rendering"));
    // 拡張の状態は準備の前に 1 か所で登録する。準備・計画・パスの登録は登録済みの状態を読むだけ。
    for (const auto& extension : renderExtensions) {
        extension->RegisterStates(view, shared);
        extension->PrepareView(context, view, shared);
    }
    const auto& plan = PrepareViewRenderPlan(context.resources, context.info, context.settings, view, {shared},
        {context.experimentalFeaturesEnabled, renderExtensions});
    profiler::Profiler::EndScope(scope);
    for (const auto& extension : renderExtensions) {
        extension->PlanView(context, view, plan);
    }
}

void PlanWaterAndScreenSpace(RenderViewInputs& context, RenderViewResources& view, const OpaqueRenderPlan& opaquePlan)
{
    // Forward の不透明物を照明より先に描くか。反射の解決より先に SSR を走らせる構成は、パスの並びが違うので対象外。
    context.forwardOpaqueFirst = opaquePlan.UsesDeferredLighting() && !context.IsScreenFirstReflectionPlanned()
        && context.settings.IsPassEnabled(passname::DEFERRED_OPAQUE_DEPTH);
    // 水の媒質の資源を準備し、設定でパスが無効にされていれば使わない予定に倒す。
    PrepareWaterMediumResources(ViewCore{context}, context, context, view);
    ApplyWaterPassOverrides(context, view);
    // SSR を使う予定かと、計算と合成をまとめて記録してよいかを、ここで 1 回だけ決める。SSR のパスはこの値を読むだけ。
    context.ssrPassPlanned = IsSsrPlanned(context, view, opaquePlan);
    context.ssrQueueComposite = ResolveSsrQueueComposite(context);
}

void ResolveScreenSpaceTextures(RenderViewInputs& context)
{
    // 計画のあと、AO と接触影の資源を実体のハンドルへ引き当てる。前方描画がこれをマテリアルへ束縛する。
    // 実体はグラフの一時資源で、計画が変わるまで同じ。計画のあとでなければ決まらないので、ここで引く。
    if (context.screenAoResource) {
        context.screenAoTexture = context.resourceRegistry.Texture(*context.screenAoResource);
    }
    if (context.screenContactShadowResource) {
        context.screenContactShadowTexture = context.resourceRegistry.Texture(*context.screenContactShadowResource);
    }
}

} // namespace fbzz::renderer::view_pipeline_detail
