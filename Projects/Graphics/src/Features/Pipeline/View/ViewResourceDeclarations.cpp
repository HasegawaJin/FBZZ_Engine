/// @file    ViewResourceDeclarations.cpp
/// @brief   Raster のビューが使う資源のうち、実体をグラフの外が持つもの (出力・影・TAA の履歴・GBuffer・水・遮蔽) の申告。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include "ViewPipelineInternal.hpp"
#include "ViewTransients.hpp"
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>

namespace fbzz::renderer::view_pipeline_detail {
namespace {

void DeclareViewTarget(RenderPipeline& pipeline, ResourceManager& resources, GraphTargetId id,
    ResourceHandle<RenderTargetTag> handle, RenderGraphResourceDesc desc = {})
{
    // ビューが持つ描画先を、名前をつけてレンダーグラフ (パスの依存から実行順を決める仕組み) へ申告する。
    // 幅・高さ・色の枚数・深度の有無は、実際の資源から読み取る (登録側で解像度や MRT の面数を計算し直さない)。
    // 資源がまだ無ければ、他の資源と領域を共有しない設定にする。
    desc.kind = RenderGraphResourceKind::RenderTarget;
    if (const auto* target = resources.Get(handle)) {
        desc.width = target->GetWidth();
        desc.height = target->GetHeight();
        desc.colorCount = target->GetColorCount();
        desc.withDepth = resources.RenderTargets().GetDepthTexture(handle).IsValid();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTarget(id, handle, desc);
}

void DeclareGpuOcclusionResources(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view)
{
    // GPU オクルージョンカリング (隠れて見えない物を GPU で除く処理) に必要な資源を申告する。
    // 遮蔽用の深度、Hi-Z (階層的な深度) のバッファ、間接描画の引数のバッファの 3 つ。パスが無効、または対応していないビューでは、申告しない。
    const auto& settings = context.settings;
    const bool occlusionPassesEnabled = settings.IsPassEnabled(DEPTH_PREPASS)
        && settings.IsPassEnabled(BUILD_OCCLUSION_HIZ)
        && settings.IsPassEnabled(CULL_OCCLUDED_MESHES);
    if (!occlusionPassesEnabled || !SupportsViewGpuOcclusion(ViewVisibility{context})) {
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
    // 名前は «何フレーム前の位相か» の番号で付け、実体の方を毎フレーム回す。申告が毎フレーム同じになり、計画を使い回せる。
    for (uint32_t age = 0; age < TaaCycleCB::PHASE_COUNT; ++age) {
        DeclareViewTarget(pipeline, resources, resname::TAA_PHASE_HISTORIES.At(age), taa.PhaseHistoryByAge(context.frameStamp, age),
            {.external = true, .transient = false});
    }
    return true;
}

} // namespace

bool DeclareRasterViewResources(RenderPipeline& pipeline, const RenderViewInputs& context,
    RenderViewResources& view, bool screenSpaceReady, bool upscaleActive)
{
    // Raster (通常のラスタライズ描画) のビューで使う資源を、すべてレンダーグラフへ申告する。出力先・影・HDR・LDR・マスク・速度・ブルーム・SSR・体積光・水・GBuffer・AO など。
    // 申告された資源の読み書きの関係から、グラフがパスの実行順を決める。
    auto& resources = context.resources;

    // 影の描画先は ShadowResources が持つ。持ち主がまだ無ければ、空のハンドルで申告する。
    const auto* shadowResources = resources.Lifetime().TryGetOwnedSystem<ShadowResources>();
    const auto shadowTarget = [&](SizedRenderTarget ShadowResources::* member) {
        return shadowResources ? (shadowResources->*member).Handle() : ResourceHandle<RenderTargetTag>{};
    };

    // 最終出力、影 (シャドウマップ・静的な影・点光源・ライトクッキー) の描画先を申告する。
    // バックバッファを描画先にする場合はハンドルが無いので、出力ビューの寸法で申告する。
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

    // ビュー固有の中間資源 (HDR・LDR・マスク・速度・デカール・ブルーム・SSR・モーションブラー・体積光・AO・接触影・カスタム効果の中間) は、
    // グラフが所有する一時資源として申告する。確保は計画のあとで、実行されるパスが触るものだけ。
    DeclareViewTransients(pipeline, context, view, screenSpaceReady);
    DeclareGpuOcclusionResources(pipeline, context, view);
    const bool phaseHistoryRegistered = DeclareTaaPhaseHistory(pipeline, context);
    if (upscaleActive) {
        DeclareViewTarget(pipeline, resources, resname::UPSCALE_SRC, view.upscaleSrc);
    }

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
    // グラフの最終出力は OUTPUT。ここへ繋がらないパスは、実行されない (カリングされる)。
    pipeline.SetOutputs(resname::OUTPUT);
    return phaseHistoryRegistered;
}

} // namespace fbzz::renderer::view_pipeline_detail
