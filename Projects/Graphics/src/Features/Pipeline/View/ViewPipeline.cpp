/// @file    ViewPipeline.cpp
/// @brief   ビューの資源宣言と、描画パス全体 (シーン・水・透明・提示) の構成。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include "ViewPipelineInternal.hpp"
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderPassInjectionPoint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Logger/Logger.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"
#include "../../../RHI/Resources/Buffers/BufferStateReadScope.hpp"
#include "TaaDepthWitness.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string_view>
#include <utility>
namespace fbzz::renderer {
namespace {

using view_pipeline_detail::AddCustomHdrPasses;
using view_pipeline_detail::AddPostProcessPasses;
using view_pipeline_detail::CUSTOM_POST_TARGETS;
using view_pipeline_detail::PostProcessChainTarget;

bool HasDisabledPassOverride(const RenderSettings& settings, std::string_view name)
{
    // 設定で、その名前のパスが無効にされているかを調べる。
    return std::any_of(settings.graph.passOverrides.begin(), settings.graph.passOverrides.end(),
        [&](const RenderPassOverride& entry) { return entry.name == name && !entry.enabled; });
}

void DeclareViewTarget(RenderPipeline& pipeline, ResourceManager& resources, std::string_view name,
    ResourceHandle<RenderTargetTag> handle, RenderGraphResourceDesc desc = {})
{
    // ビューが持つ描画先を、名前をつけてレンダーグラフ (パスの依存から実行順を決める仕組み) へ申告する。
    // 幅・高さ・色の枚数・深度の有無は、実際の資源から読み取る。資源がまだ無ければ、他の資源と領域を共有しない設定にする。
    // 実体を読み、解像度や MRT の面数を登録側で再計算しない。
    desc.kind = RenderGraphResourceKind::RenderTarget;
    if (const auto* target = resources.Get(handle)) {
        desc.width = target->GetWidth();
        desc.height = target->GetHeight();
        desc.colorCount = target->GetColorCount();
        desc.withDepth = resources.RenderTargets().GetDepthTexture(handle).IsValid();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTarget(name, handle, desc);
}

void DeclareViewComputeTexture(RenderPipeline& pipeline, ResourceManager& resources, std::string_view name,
    ResourceHandle<TextureTag> handle)
{
    // Compute 用のテクスチャ (UAV で書けるテクスチャ) を、名前をつけてレンダーグラフへ申告する。形式は RGBA16F。まだ作られていなくても、名前は先に登録する。
    // CreateComputeTexture で生成する 2D UAV は RGBA16F。未確保でも論理名は残す。
    RenderGraphResourceDesc desc{.kind = RenderGraphResourceKind::Texture, .format = Format::RGBA16F};
    if (const auto* texture = resources.Get(handle)) {
        desc.width = texture->GetWidth();
        desc.height = texture->GetHeight();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTexture(name, handle, desc);
}

void DeclareGpuOcclusionResources(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view)
{
    // GPU オクルージョンカリング (隠れて見えない物を GPU で除く処理) に必要な資源を申告する。
    // 遮蔽用の深度、Hi-Z (階層的な深度) のバッファ、間接描画の引数のバッファの 3 つ。パスが無効、または対応していないビューでは、申告しない。
    const auto& settings = context.settings;
    const bool occlusionPassesEnabled = !HasDisabledPassOverride(settings, DEPTH_PREPASS)
        && !HasDisabledPassOverride(settings, BUILD_OCCLUSION_HIZ)
        && !HasDisabledPassOverride(settings, CULL_OCCLUDED_MESHES);
    if (!occlusionPassesEnabled || !SupportsViewGpuOcclusion(context)) {
        return;
    }
    auto& resources = context.resources;
    view.occluderDepth.Ensure(resources, view.width, view.height, CameraDepthTargetDesc(0));
    if (!view.occluderDepth.IsValid()) {
        return;
    }

    DeclareViewTarget(pipeline, resources, OCCLUDER_DEPTH, view.occluderDepth.Handle());
    RenderGraphResourceDesc buffer{.stride = sizeof(float), .allowAliasing = false};
    pipeline.DeclareStructuredBuffer(OCCLUSION_HIZ, {}, buffer);
    buffer.stride = OCCLUSION_DRAW_ARGUMENT_STRIDE;
    pipeline.DeclareStructuredBuffer(OCCLUSION_DRAW_ARGUMENTS, {}, buffer);
}

bool DeclareTaaPhaseHistory(RenderPipeline& pipeline, const RenderViewInputs& context)
{
    // TAA の位相履歴 (数フレームぶんの履歴テクスチャ) を、外部の資源として申告する。履歴は前フレームから引き継ぐので、グラフが一時的に確保する資源とは共有しない。
    // 位相履歴が使えない (TAA が無効、または資源が足りない) ときは false を返す。
    auto& resources = context.resources;
    const auto& taa = ReadPart<RenderViewResources>(context).taa;
    if (!context.settings.IsTaaActive() || !resources.Get(taa.CycleCB())) {
        return false;
    }
    for (uint32_t phase = 0; phase < TaaCycleCB::PHASE_COUNT; ++phase) {
        if (resources.Get(taa.PhaseHistory(phase)) == nullptr) {
            return false;
        }
    }

    // 履歴は前フレームから供給され、グラフの一時資源と共有しない。
    for (uint32_t phase = 0; phase < TaaCycleCB::PHASE_COUNT; ++phase) {
        DeclareViewTarget(pipeline, resources, TaaRawHistoryName(phase), taa.PhaseHistory(phase),
            {.external = true, .transient = false});
    }
    return true;
}

bool DeclareRasterViewResources(RenderPipeline& pipeline, const RenderViewInputs& context,
    RenderViewResources& view, bool screenSpaceReady, bool upscaleActive)
{
    // Raster (通常のラスタライズ描画) のビューで使う資源を、すべてレンダーグラフへ申告する。出力先・影・HDR・LDR・マスク・速度・ブルーム・SSR・体積光・水・GBuffer・AO など。
    // 申告された資源の読み書きの関係から、グラフがパスの実行順を決める。
    // 戻り値は、TAA の位相履歴を申告したかどうか。
    auto& resources = context.resources;
    // 影の描画先は ShadowResources が持つ。持ち主がまだ無ければ空のハンドルとして申告する。
    // 影の描画先は ShadowResources が持つ。持ち主がまだ無ければ、空のハンドルで申告する。
    const auto* shadowResources = resources.Lifetime().TryGetOwnedSystem<ShadowResources>();
    const auto shadowTarget = [&](SizedRenderTarget ShadowResources::* member) {
        return shadowResources ? (shadowResources->*member).Handle() : ResourceHandle<RenderTargetTag>{};
    };
    // バックバッファを描画先にする場合はハンドルが無いので、出力ビューの寸法で申告する。
    // 最終出力、影 (シャドウマップ・静的な影・点光源・ライトクッキー) の描画先を申告する。
    DeclareViewTarget(pipeline, resources, resname::OUTPUT, context.outputRT,
        {.width = context.outputWidth, .height = context.outputHeight, .withDepth = true, .external = true, .transient = false});
    DeclareViewTarget(pipeline, resources, resname::SHADOW_MAP, shadowTarget(&ShadowResources::shadowMapRT), {.transient = false});
    if (context.staticShadowCache.atlas.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::STATIC_SHADOW_MAP, context.staticShadowCache.atlas, {.transient = false});
    }
    DeclareViewTarget(pipeline, resources, resname::PUNCTUAL_SHADOW_MAP, shadowTarget(&ShadowResources::punctualShadowRT), {.transient = false});
    if (context.staticPunctualShadowCache.atlas.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::STATIC_PUNCTUAL_SHADOW_MAP, context.staticPunctualShadowCache.atlas, {.transient = false});
    }
    DeclareViewTarget(pipeline, resources, resname::LIGHT_COOKIE_ATLAS, shadowTarget(&ShadowResources::lightCookieRT), {.transient = false});

    // ビュー固有の描画先 (HDR・遮蔽深度・LDR・選択マスク・輪郭・物体マスク・速度・カスタム効果の中間) を申告する。
    DeclareViewTarget(pipeline, resources, resname::HDR, view.hdr);
    DeclareGpuOcclusionResources(pipeline, context, view);
    DeclareViewTarget(pipeline, resources, resname::LDR, view.ldr);
    DeclareViewTarget(pipeline, resources, resname::SELECTION_MASK, view.selectionMask);
    DeclareViewTarget(pipeline, resources, resname::OUTLINE, view.outline);
    DeclareViewTarget(pipeline, resources, resname::OBJECT_MASK, view.objectMask);
    DeclareViewTarget(pipeline, resources, resname::VELOCITY, view.velocity);
    for (size_t slot = 0; slot < CUSTOM_POST_TARGETS.size(); ++slot) {
        DeclareViewTarget(pipeline, resources, CUSTOM_POST_TARGETS[slot], view.customPostProcess[slot]);
    }
    const bool phaseHistoryRegistered = DeclareTaaPhaseHistory(pipeline, context);
    if (upscaleActive) {
        DeclareViewTarget(pipeline, resources, resname::UPSCALE_SRC, view.upscaleSrc);
    }

    // Compute 用のテクスチャ (ブルーム・SSR・モーションブラー・体積光) を申告する。
    DeclareViewComputeTexture(pipeline, resources, resname::BLOOM, view.bloomFull);
    DeclareViewComputeTexture(pipeline, resources, resname::SSR_RESULT, view.ssrResult);
    DeclareViewComputeTexture(pipeline, resources, resname::MOTION_BLUR_RESULT, view.motionBlurResult);
    DeclareViewComputeTexture(pipeline, resources, resname::VOLUMETRIC_RESULT, view.volumetricResult);
    DeclareViewComputeTexture(pipeline, resources, resname::VOLUMETRIC_RAW, view.volumetricRaw);

    // 水の媒質と界面の資源は、使う予定のときだけ申告する。
    if (context.waterMediumPlanned && view.waterMediumAtlasRT.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::WATER_MEDIUM_ATLAS, view.waterMediumAtlasRT, {.format = Format::RGBA32F});
    }
    if (context.waterInterfacePlanned && view.waterInterfaceRT.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::WATER_INTERFACE, view.waterInterfaceRT, {.format = Format::RGBA32F});
    }
    // Forward でも画面空間効果のプリパスが GBuffer に書く。
    if (screenSpaceReady) {
        DeclareViewTarget(pipeline, resources, resname::GBUFFER, view.gbuffer, {.transient = false});
    }
    DeclareViewComputeTexture(pipeline, resources, resname::LENS_FLARE_SOURCE, view.bloomHalf);
    if (context.ssaoEnabled) {
        DeclareViewComputeTexture(pipeline, resources, resname::SSAO, view.ssaoBlur);
    }
    if (screenSpaceReady && context.settings.IsGtaoActive()) {
        DeclareViewComputeTexture(pipeline, resources, resname::GTAO_RESULT, view.gtaoBlur);
    }
    if (screenSpaceReady && context.settings.contactShadow.enabled) {
        DeclareViewComputeTexture(pipeline, resources, resname::CONTACT_SHADOW_RESULT, view.contactShadowResult);
    }
    // グラフの最終出力は OUTPUT。ここへ繋がらないパスは、実行されない (カリングされる)。
    pipeline.SetOutputs({resname::OUTPUT});
    return phaseHistoryRegistered;
}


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

void ClearWaterMediumInputs(RenderViewInputs& context, RenderViewResources& view)
{
    // 水の媒質 (水中の光の通り方を表す資源) の使用予定と、媒質の表・水域の一覧を空に戻す。
    context.waterMediumPlanned = false;
    context.waterInterfacePlanned = false;
    view.waterMedium.ClearTable();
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

/// @brief 拡張の準備を行い、通常経路の描画計画を解決し、拡張の計画値を決める。
/// @param[in,out] context 当該ビューの描画文脈。
/// @param[in,out] view 当該ビューの資源。
/// @param[in,out] shared ビューをまたいで共有する資源。
/// @param[in] renderExtensions 登録された拡張の一覧。
void PrepareViewPlan(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared,
    const RenderExtensionList& renderExtensions)
{
    // 拡張にビューの準備をさせ、通常の描画計画を解決し、その結果を拡張へ渡して、拡張固有の計画を決めさせる。
    const auto scope = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ViewExtensionPreparation", "Rendering"));
    for (const auto& extension : renderExtensions) {
        extension->PrepareView(context, view, shared);
    }
    const auto& settings = context.settings;
    const auto& plan = PrepareViewRenderPlan(context.resources, context.info, settings, view, {shared}, {context.experimentalFeaturesEnabled, renderExtensions});
    profiler::Profiler::EndScope(scope);
    for (const auto& extension : renderExtensions) {
        extension->PlanView(context, view, plan);
    }
}

void ApplyWaterPassOverrides(RenderViewInputs& context, RenderViewResources& view)
{
    // 設定でパスが無効にされたときの水の扱いを反映する。水界面のパスが無効なら使わない予定にする。
    // 水の媒質アトラスのパスが無効なら、無効になった水域の持ち主の印を後続パスへ伝えたうえで、媒質の入力を空にする。
    const auto& settings = context.settings;
    if (HasDisabledPassOverride(settings, "WaterInterface")) {
        context.waterInterfacePlanned = false;
    }
    if (!HasDisabledPassOverride(settings, "WaterMediumAtlas")) {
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
    // 呼ばれる時期: ビューを組む側が、SSR を使う計画 (ssrPassPlanned) を決めるのと同じとき。結果は状態 (ssrQueueComposite) に載り、パスはそれを読む。
    // 同一バイナリーで同期経路と比較できるよう、起動時の設定で切り替える。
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

    auto& resources = context.resources;
    const auto ssrShader = OwnedHandle(resources, &PostProcessResources::ssrShader);
    const auto ssrResolveShader = OwnedHandle(resources, &PostProcessResources::ssrResolveShader);
    const bool readsReflection = context.externalReflectionResolvePlanned
        ? settings.IsPassEnabled("ReflectionSourceLighting")
        : settings.IsPassEnabled("SSRResolve") && resources.Get(ssrResolveShader)
            && resources.Get(ReadPart<CommonRenderResources>(context).causticsPSO);
    return readsReflection && resources.Get(ssrShader)
        && resources.Get(view.ssrResult) && resources.Get(view.gbuffer) && resources.Get(view.hdr);
}

void AddTransparentPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const OpaqueRenderPlan& opaquePlan)
{
    // 半透明物と、その後に重ねる効果のパスを登録する。順序: 半透明 -> 水の合成 -> デカール (地面や壁に貼る絵) -> トレイル (軌跡) -> フロクセル霧 -> パーティクル -> パーティクルの可視化と TAA の反応マスク。
    // デカールには、不透明と水面を合成した後の深度を渡す。
    BuildGeometryTransparency(pipeline, opaquePlan);
    BuildWaterComposition(pipeline);

    // デカールには不透明と水面の合成後の深度を渡す。
    DeclareViewTarget(pipeline, context.resources, resname::DECAL_DEPTH, view.decalDepth);
    pipeline.AddPass<DecalDepthCopyPass>();
    pipeline.AddPass<DecalPass>();

    pipeline.AddPass<MeshTrailRenderPass>();
    pipeline.AddPass<TrailRenderPass>();

    // 粒子は同じフレームの霧を読み、直後の可視化と TAA 反応マスクが粒子の描画記録を使う。
    pipeline.AddPass<FroxelFogPass>();
    pipeline.AddPass<ParticlePass>();
    pipeline.AddPass<ParticleOverdrawPass>();
    pipeline.AddPass<ParticleReactivePass>();
}

void AddSceneHdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context,
    const std::vector<uint32_t>& customEffects, const ViewPipelineExtensions& extensions)
{
    // HDR の最後の段のパスを登録する。選択のマスク、シーン HDR 段のカスタム効果、自動露出 (測光)、深度の診断表示の順。
    // 診断線やレンズフレアは測光より後に足すので、Scene View の明るさに影響しない。
    if (extensions.selectionMask) {
        extensions.selectionMask();
    }

    // 全ジオメトリを描き終えた HDR にユーザー効果を重ねてから測光する。
    // 診断線とレンズフレアは測光より後に合成し、Scene View の露出へ影響させない。
    AddCustomHdrPasses(pipeline, context, "CustomSceneHDR", customEffects);
    pipeline.AddPass<AutoExposurePass>();
    if (extensions.depthDebug) {
        extensions.depthDebug();
    }
}

void AddPresentationPasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineExtensions& extensions, std::string_view source)
{
    // 画面に出すための最後の段を登録する。診断線・デバッグ表示、必要ならアップスケール (内部解像度から出力の大きさへ拡大) 、最後に UI を重ねる。
    // UI は、拡大して実際の出力の大きさに戻したあとに重ねる。
    // 深度を使わない診断線はトーンマップ後の内部解像度へ描く。
    for (const auto& extension : extensions.renderExtensions) {
        extension->AddPresentationDiagnostics(pipeline, context, view, shared, source);
    }
    if (extensions.overlayDebug) {
        extensions.overlayDebug(source.data()); // overlayDebug は const char* を受ける。source は resname の定数 (リテラル、NUL 終端) か Output 系の名前
    }

    // 内部解像度から出力の実寸へ戻したあとに UI を重ねる。
    if (source == resname::UPSCALE_SRC) {
        pipeline.AddPass<UpscalePass>();
    }
    if (extensions.ui) {
        extensions.ui();
    }
}

} // namespace

/// @pre effects はビュー設定の所有するコピーで、シェーダー読込中のコールバックでも生存する。
void PrepareCustomPostProcessing(ResourceManager& resources,
    const std::vector<CustomPostProcessSettings>& effects,
    std::vector<ResourceHandle<ShaderTag>>& customShaders, ViewPipelineOptions& options, CustomPostProcessLogState& log)
{
    // カスタムポストプロセス (利用者が書いたシェーダーによる効果) の準備。有効な効果のシェーダーを読み込み、段 (不透明の直後・シーン HDR・ポストプロセス) ごとに、効果の番号を振り分ける。
    // 数が前回から変わったときだけ、ログを出す。
    const profiler::ProfileScope profile(profiler::ProfilerMarker("RenderSystem::CustomPostProcessSetup", "Rendering"));
    // 前フレームの値が残らないよう、全件を無効なハンドルから始める (以前は毎フレーム作り直す表に書いていたため)。
    customShaders.assign(effects.size(), ResourceHandle<ShaderTag>{});
    // 同じ段の効果は RenderGraph の登録順に実行されるため、設定内の順番を保つ。
    options.customPostProcessIndices.reserve(effects.size());
    // 無効な効果と、シェーダーも材質も無い効果は飛ばす。それ以外を、段ごとの一覧へ入れる。
    for (uint32_t i = 0; i < static_cast<uint32_t>(effects.size()); ++i) {
        const auto& custom = effects[i];
        if (!custom.enabled) {
            continue;
        }
        // 材質経由のシェーダーとテクスチャは、パスの実行時に解決する。
        if (!custom.shaderPath.empty()) {
            customShaders[i] = resources.Shaders().Load(custom.shaderPath);
        }
        if (!customShaders[i].IsValid() && custom.materialPath.empty()) {
            continue;
        }
        switch (custom.stage) {
        case CustomPassStage::AfterOpaque:
            options.customAfterOpaqueIndices.push_back(i);
            break;
        case CustomPassStage::SceneHDR:
            options.customSceneHdrIndices.push_back(i);
            break;
        case CustomPassStage::PostProcess:
            options.customPostProcessIndices.push_back(i);
            break;
        }
    }
    // マスクの読み取りパスがない場合、RenderGraph はマスク生成を省く。
    if (options.customAfterOpaqueIndices.size() != log.afterOpaque
        || options.customSceneHdrIndices.size() != log.sceneHdr
        || options.customPostProcessIndices.size() != log.postProcess) {
        log.afterOpaque = options.customAfterOpaqueIndices.size();
        log.sceneHdr    = options.customSceneHdrIndices.size();
        log.postProcess = options.customPostProcessIndices.size();
        std::string names;
        for (const auto& custom : effects) {
            names += custom.name;
            names += custom.enabled ? "(on) " : "(off) ";
        }
        FBZZ_LOG_INFO("CustomPass: afterOpaque=%zu sceneHdr=%zu postProcess=%zu / %s",
                      log.afterOpaque, log.sceneHdr, log.postProcess,
                      names.empty() ? "(no effects)" : names.c_str());
    }
}

GpuProfilerViewMetadata PrepareViewGpuProfiling(RenderViewInputs& context, IGpuProfiler& profiler,
    RenderViewResources& view, uint32_t viewKey, uint64_t sceneGeneration)
{
    // このビューの GPU 計測 (パスごとの GPU 時間) の準備をする。計測の呼び出し先 (フック) を設定し、どのフレーム・ビュー・シーン・出力のものかを示す情報 (メタデータ) を返す。
    // メタデータがあるので、数フレーム遅れて届く計測値を、正しいビューに結び付けられる。
    FBZZ_PROFILE_SCOPE("RenderSystem::GpuProfilerSetup");
    profiler.GpuProfCollect();
    // 同じ区間のフックを、このビューのパイプラインと、入れ子のパイプラインを持つ処理 (context.gpuScopes) の両方へ渡す。
    view.pipeline.SetGpuProfilerHooks(
        [&profiler](std::string_view name) { profiler.GpuProfBeginPass(name.data()); },
        [&profiler](std::string_view name) { profiler.GpuProfEndPass(name.data()); });
    context.gpuScopes.begin = [&profiler](std::string_view name) { profiler.GpuProfBeginPass(name.data()); };
    context.gpuScopes.end = [&profiler](std::string_view name) { profiler.GpuProfEndPass(name.data()); };

    GpuProfilerViewMetadata metadata;
    metadata.applicationFrameSerial = context.resources.Lifetime().FrameStamp();
    metadata.viewId = viewKey;
    metadata.sceneGeneration = sceneGeneration;
    metadata.resourceEpoch = context.resources.Lifetime().CurrentEpoch().GetGeneration(); // 診断表示用の値。照合には使わない。
    metadata.outputId = context.outputRT.id;
    metadata.outputGeneration = context.outputRT.gen;
    metadata.width = view.width;
    metadata.height = view.height;
    return metadata;
}

void FinishViewPassCapture(const IGpuProfiler& profiler, const RenderViewResources& view, RenderPassCapture* capture)
{
    // パスごとの描画結果の保存 (キャプチャ) を終える。保存が要求されていないときは何もしない。
    if (!capture) {
        return;
    }
    FBZZ_PROFILE_SCOPE("RenderSystem::CaptureFinish");
    capture->Finish(view.pipeline.LastReport(), profiler.GpuProfGetSnapshot(), view.pipeline.LastGpuProfilerView());
}

void BuildViewPipeline(RenderPipeline& pipeline, RenderViewInputs& passCtx,
    RenderViewResources& viewTargets, CommonRenderResources& shared,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions)
{
    // 1 ビューの描画パイプライン (パスの並び) を組み立てる。ビューの描画の中心。
    // 流れ: 拡張の準備と描画計画の解決 -> 資源の申告 -> IBL の準備 -> ジオメトリの準備・描画 -> 拡張のパス -> オブジェクトマスク -> 不透明の直後のカスタム効果
    //       -> 半透明と水・デカール・パーティクル -> シーン HDR 段 -> ポストプロセス -> 最後の表示用の段。
    // 呼ばれる時期: ビューを描く前、毎フレーム。
    const profiler::ProfileScope buildPipelineScope(
        profiler::ProfilerMarker("RenderSystem::BuildPipeline", "Rendering"));
    // 前フレームのパスの並びを空にし、このフレーム用の準備を始める。
    pipeline.BeginBuild();
    // パスがビューごとの資源 (ビュー専用の描画先・水中媒質の表など) を部品として読めるよう、組み立ての最初に結び付ける。
    passCtx.viewResources = &viewTargets;
    // 繊維を描くパスの IsEnabled が計画から読めるよう、描く繊維があるかをここで 1 回だけ数える (シーン入力は計画から読ませない)。
    passCtx.fibersPresent = passCtx.renderInputs && !passCtx.renderInputs->View().fibers.empty();
    ResetPerBuildPassFlags(passCtx, extensions.renderExtensions);
    // 描画計画が無効なら、何も組み立てずに終了する。
    if (!viewTargets.renderPlan.IsValid()) {
        FBZZ_LOG_ERROR("ViewPipeline: the render plan cannot be executed.");
        return;
    }
    ResetWaterAndTaaState(passCtx, viewTargets);
    PrepareViewPlan(passCtx, viewTargets, shared, extensions.renderExtensions);
    const auto& plan = viewTargets.renderPlan;
    if (!plan.IsValid()) {
        return;
    }
    for (const auto& extension : extensions.renderExtensions) {
        // 拡張が、ビュー全体を自分で組み立てる方式 (レイトレーシングなど) を引き受けたら、通常の組み立てをここで終える。
        if (extension->BuildWholeView(pipeline, passCtx, viewTargets, shared, extensions)) {
            return;
        }
    }
    PrepareWaterMediumResources(passCtx, viewTargets);
    ApplyWaterPassOverrides(passCtx, viewTargets);
    const auto& opaquePlan = plan.rasterPlan;
    passCtx.ssrPassPlanned = IsSsrPlanned(passCtx, viewTargets, opaquePlan);
    passCtx.ssrQueueComposite = ResolveSsrQueueComposite(passCtx);
    const auto& rs = passCtx.settings;
    // エディターが編集した «このパスは載せない / これを待つ» をこのフレームへ効かせる。
    // エディターで設定された「このパスは載せない」「これを待つ」を、今フレームに反映する。
    pipeline.SetPassOverrides(rs.graph.passOverrides);
    pipeline.SetSchedulePolicy(rs.graph.schedulePolicy);
    const bool upscaleActive = viewTargets.needsUpscale && viewTargets.upscaleSrc.IsValid();
    const bool taaPhaseHistoryRegistered =
        DeclareRasterViewResources(pipeline, passCtx, viewTargets, opaquePlan.HasScreenSpaceInputs(), upscaleActive);

    // IBL BRDF LUT 焼き付け。512x512 の積分テーブルはシーンにも設定にも依存しない定数なので、
    // 毎フレーム呼ぶが実処理は世代追跡で初回のみ走る。
    // 環境光の反射に使う、BRDF の積分表 (LUT) を作るパス。内容はシーンにも設定にも依存しないので、実際の計算は最初の 1 回だけで、あとは何もしない。
    pipeline.AddPass<IBLBrdfBakePass>();

    if (extensions.begin) {
        extensions.begin();
    }

    // ジオメトリの準備 (影・クラスターなど) と、不透明物の描画パスを登録する。ディファードでは、GBuffer を書いた後に拡張のパスを差し込む。
    BuildGeometryPreparation(pipeline, plan.clusteredLighting);
    BuildGeometryPipeline(pipeline, opaquePlan, [&]() {
        for (const auto& extension : extensions.renderExtensions) {
            extension->AddAfterGBufferPasses(pipeline, passCtx, viewTargets, shared);
        }
    }, passCtx.IsScreenFirstReflectionPlanned());

    if (extensions.setup) {
        extensions.setup();
    }

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterOpaque);
    }

    // オブジェクトマスク。描くのはジオメトリなので不透明が出揃ったここで済ませる。
    // 半透明より前でよい: マスクの中身は «不透明の形と、その時点の深度» で決まり、
    // 深度を書かない半透明を待っても結果は変わらない。ここより後ろへ置くと、
    // AfterOpaque 段のカスタムパスがマスクを読めなくなる (順序が閉じない)。
    // 物体マスクを作る。描くのは形なので、不透明が出そろったここで行う。
    pipeline.AddPass<ObjectMaskPass>();

    // AfterOpaque 段のユーザーシェーダー
    // 背景だけが描かれていて、デカール・トレイル・パーティクル・半透明はまだ乗っていない。
    // 画面を歪める効果をこの後 (SceneHDR) に置くと、既に描かれたパーティクルごと曲がって
    // «エフェクトだけ別の場所に居る» 絵になる。
    // 不透明の直後の段のカスタム効果。デカールやパーティクルより前に置くことで、画面を歪める効果が、あとで描くエフェクトまで曲げてしまうのを防ぐ。
    AddCustomHdrPasses(pipeline, passCtx, "CustomAfterOpaque", options.customAfterOpaqueIndices);

    // 半透明・水・デカール・パーティクルなどを登録する。
    AddTransparentPasses(pipeline, passCtx, viewTargets, opaquePlan);

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterTransparent);
    }
    AddSceneHdrPasses(pipeline, passCtx, options.customSceneHdrIndices, extensions);

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::BeforePostProcess);
    }
    // アップスケールが必要なら、ポストプロセスの出力は内部解像度の中継先に書き、あとで拡大する。
    const std::string_view chainOutRes = upscaleActive ? resname::UPSCALE_SRC : resname::OUTPUT;
    AddPostProcessPasses(pipeline, passCtx, viewTargets, options, extensions, {chainOutRes, taaPhaseHistoryRegistered});

    AddPresentationPasses(pipeline, passCtx, viewTargets, shared, extensions, chainOutRes);
}
}
