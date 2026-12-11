/// @file    DeferredLightingPass.cpp
/// @brief   Deferred のライティングパス (GBuffer からの照明・AO・反射・水中の媒質) と、直接ライトマップの加算。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "RenderScenePassHelpers.hpp"
#include "Lighting/StencilShadowVolume.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CameraClear.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <optional>
#include <tuple>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>

namespace fbzz::renderer {

namespace {

/// @param[in] rayReflectionRecorded レイ反射の結果で直接ライトマップの寄与を置き換えるかどうか。
void ApplyDirectLightmaps(const RenderViewInputs& context, RenderPassOutputs& out, const DrawCall& lighting, bool rayReflectionRecorded)
{
    // 直接ライトマップ (静的な物体に、あらかじめ焼いておいた直接光の明るさ) を、Deferred のライティングの後で HDR バッファへ足し込む。
    // ライティングパスの最後に呼ばれ、対象のメッシュを GBuffer と同じ位置で描き直して明るさの差分だけを加算する。
    // ライトマップが無い、旧方式のライティング、CPU 描画ではない、またはレイ反射が結果を置き換える場合は何もしない。
    if (!context.renderInputs || context.renderInputs->View().directLightmaps.empty()
        || context.Lighting().clusterLightMode == ClusterLightMode::Legacy
        || context.settings.geometry.drawMode != GeometryDrawMode::CPU || rayReflectionRecorded) {
        return;
    }
    const auto& snapshot = *context.renderInputs;
    // 必要なシェーダー・定数バッファ・PSO がそろっていなければ何もしない。
    const auto& deferred = context.resources.Lifetime().AcquireOwnedSystem<DeferredResources>();
    const auto& common = context.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>();
    if (!deferred.directLightmapShader.IsValid() || !deferred.directLightmapTileConstants.IsValid()
        || !common.causticsPSO.IsValid()) {
        return;
    }

    // 描画コールの共通部分を用意する。頂点バッファからは頂点数を使わず、メッシュのインデックスで描く。
    // GBuffer と同じ姿勢で受光メッシュを描き、拡散直接光の差分だけを HDR に加算する。
    DrawCall draw = lighting;
    draw.shader = deferred.directLightmapShader;
    draw.vertexCount = 0;
    draw.constantBuffers[cb::OBJECT] = ReadPart<CommonRenderResources>(context).objectCB;
    draw.constantBuffers[cb::MATERIAL] = deferred.directLightmapTileConstants.Get();
    const auto objects = snapshot.Objects();
    std::array<math::Vector4, DIRECT_LIGHTMAP_MAX_TILES> tiles{};
    // ライトマップを持つオブジェクトごとに、描く対象として有効か (可視・GBuffer 経路・深度バイアス無し) を確かめる。
    for (const auto& lightmap : snapshot.View().directLightmaps) {
        const auto& object = objects[lightmap.objectIndex];
        const auto& item = snapshot.items[object.firstItem];
        if (!object.colorEligible || !item.visible || !MatchesView(context.cullingMask, object)
            || !IsRenderObjectVisible(ViewVisibility{context}, out, object) || !item.Geometry().indexBuffer.IsValid()
            || ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer
            || item.material.depthBias != 0 || item.material.depthBiasSlope != 0.0f) {
            continue;
        }
        // 両面描画の材質かどうかで PSO を切り替える。
        draw.pipelineState = item.material.doubleSided ? deferred.directLightmapTwoSided.Get() : common.causticsPSO;
        if (!draw.pipelineState.IsValid()) {
            continue;
        }
        // ライトマップはタイル (小さな区画) に分かれている。このオブジェクトのタイル情報を定数バッファへ書き込む。
        const auto tileCount = (std::min)(lightmap.lights.size(), tiles.size());
        std::copy_n(lightmap.lights.begin(), tileCount, tiles.begin());
        context.resources.Update(draw.constantBuffers[cb::MATERIAL], tiles.data(), sizeof(tiles));
        // オブジェクトの定数に、タイルの列数・行数・解像度・個数を載せてシェーダーへ渡す。
        auto transform = ObjectConstants(object);
        transform.objectParams = {static_cast<float>(lightmap.columns), static_cast<float>(lightmap.rows),
            static_cast<float>(lightmap.resolution), static_cast<float>(tileCount)};
        context.resources.Update(draw.constantBuffers[cb::OBJECT], &transform, sizeof(transform));
        draw.vertexBuffer = item.Geometry().vertexBuffer;
        draw.indexBuffer = item.Geometry().indexBuffer;
        draw.indexCount = item.Geometry().indexCount;
        // ライトマップ用の 2 番目の UV と、ライトマップのアトラス (複数をまとめた 1 枚のテクスチャ) を結び付けて描く。
        draw.vsBuffers[0] = lightmap.uv2;
        draw.textures[srv::ALBEDO] = lightmap.atlas;
        SubmitCounted(ViewCore{context}, out, draw);
    }
}

} // namespace

namespace {
/// Deferred ライティングが AO (アンビエントオクルージョン) として使うテクスチャと強さ。
struct LightingAmbientOcclusion {
    ResourceHandle<TextureTag> texture; ///< AO テクスチャ。使わなければ無効。
    float intensity = 0.0f;             ///< シェーダーが乗算する強さ。0 なら乗算しない。
};

/// AO 入力の選択: GTAO が有効ならそれを、無ければ SSAO を DeferredLighting の AO として供給する。水中では使わない。
/// DeferredLighting は AO テクスチャ (TEX_SSAO=t9) を ssaoIntensity>0 のとき乗算する 1 経路設計のため、GTAO もこの共通経路に流し込む。
/// GTAO.cs は出力に gtaoIntensity を織り込み済みのため、二重適用を避けて ssaoIntensity=1.0 で「そのまま乗算」する。SSAO は raw 出力なので intensity をここで適用する。
LightingAmbientOcclusion SelectLightingAmbientOcclusion(const RenderViewInputs& ctx)
{
    const auto& rs = ctx.settings;
    LightingAmbientOcclusion ao;
    const bool underwater = ctx.Environment().underwater.enabled;
    const bool gtaoActive = rs.IsGtaoActive() && ctx.Res().Texture(resname::GTAO_RESULT).IsValid();
    if (gtaoActive && !underwater) {
        ao.texture = ctx.Res().Texture(resname::GTAO_RESULT);
        ao.intensity = 1.0f;
    } else if (ctx.ssaoEnabled && !underwater) {
        ao.texture = ctx.Res().Texture(resname::SSAO);
        ao.intensity = rs.postProcess.ambientOcclusion.intensity;
    }
    return ao;
}

/// ライティングが使う反射の状態 (レイトレーシング・画面空間・従来のどれを使うか)。
struct LightingReflectionState {
    bool rayRecorded = false;               ///< レイ反射が記録される (ライトマップの寄与を置き換える) か。
    bool rayActive = false;                 ///< レイ反射の結果を読むか。
    ResourceHandle<TextureTag> rayResult;   ///< レイ反射の結果。rayActive のときだけ有効。
    bool ssrActive = false;                 ///< 画面空間反射の結果を読むか。
    ResourceHandle<TextureTag> ssrResult;   ///< 画面空間反射の結果。
    float resolveStage = 0.0f;              ///< シェーダーへ渡す反射解決の段階 (ReflectionResolveStage の値)。
};

/// 反射の使い方を、このパスより前に記録されたかどうかで決める。
/// 最終の照明はレイ反射の記録結果を読む。反射ソースの照明はレイ反射より前に走るので、計画の値を見る。
LightingReflectionState ResolveLightingReflection(const RenderViewInputs& ctx, bool reflectionSource)
{
    LightingReflectionState state;
    const bool rayReflectionDispatched = !reflectionSource && ctx.externalReflectionPlanned
        && ctx.Res().Blackboard(bbkey::RAY_REFLECTION_DISPATCHED);
    state.rayRecorded = reflectionSource ? ctx.externalReflectionPlanned : rayReflectionDispatched;
    if (rayReflectionDispatched) {
        // 記録に成功したときは RayReflectionPass が結果を書いている。
        state.rayResult = ctx.Res().Blackboard(bbkey::RAY_REFLECTION_RESULT);
    }
    state.rayActive = rayReflectionDispatched && ctx.resources.Get(state.rayResult);
    const bool reflectionResolveActive = ctx.externalReflectionResolvePlanned && !reflectionSource;
    state.ssrResult = ctx.IsScreenFirstReflectionPlanned() && !reflectionSource && ctx.Res().Blackboard(bbkey::SSR_DISPATCH_RECORDED)
        ? ctx.Res().Texture(resname::SSR_RESULT) : ResourceHandle<TextureTag>{};
    state.ssrActive = state.ssrResult == ReadPart<RenderViewResources>(ctx).ssrResult && ctx.resources.Get(state.ssrResult);
    state.resolveStage = static_cast<float>(reflectionSource
        ? ReflectionResolveStage::SOURCE : (reflectionResolveActive
            ? ReflectionResolveStage::FINAL : ReflectionResolveStage::LEGACY));
    return state;
}

/// 水中の媒質 (水の濁りや色) の情報があれば、その表とアトラスを渡す。無ければ空にして、前の描画の値を引かないようにする。
void BindLightingWaterMedium(const RenderViewInputs& ctx, DrawCall& dc)
{
    const auto& view = ReadPart<RenderViewResources>(ctx);
    const auto mediumAtlas = IsWaterMediumActive(ctx) && view.waterMediumAtlasRT.IsValid()
        ? ctx.resources.RenderTargets().GetColorTexture(view.waterMediumAtlasRT, 0)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    if (IsWaterMediumActive(ctx) && view.waterMedium.table.IsValid() && mediumAtlas.IsValid()) {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = view.waterMedium.table;
        dc.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlas;
    } else {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = {};
        dc.textures[srv::WATER_MEDIUM_ATLAS] = {};
    }
}

/// ライティングの描画コールへ、定数バッファ・水中媒質・クラスターライティング・点光源の影を結び付ける。
void BindLightingBuffers(const RenderViewInputs& ctx, DrawCall& dc)
{
    const auto& common = ReadPart<CommonRenderResources>(ctx);
    const auto& shadow = ReadPart<ShadowResources>(ctx);
    const auto& cluster = ReadPart<ClusterLightResources>(ctx);
    dc.constantBuffers[cb::CAMERA] = common.frameCB;
    dc.constantBuffers[cb::LIGHT] = common.lightCB;
    dc.constantBuffers[cb::SHADOW] = shadow.shadowCB;
    dc.constantBuffers[cb::POSTPROC] = ReadPart<PostProcessResources>(ctx).postprocCB;
    // b8: iblIntensity など IBL パラメータを含む AdvancedGraphicsCB
    // iblIntensity == 0.0 のとき HLSL は IBL テクスチャをサンプルせず fallback ambient を使う
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = ReadPart<RenderViewResources>(ctx).advancedGraphicsCB;
    BindLightingWaterMedium(ctx, dc);
    // b9 + t29/t30: クラスタライティング。Legacy モードのときは束縛しない。b9 が未束縛だと clusterLightMode が 0 (= Legacy) として読まれ、シェーダーは b3 の固定長配列へフォールバックするため従来と完全に同じ経路になる。
    // クラスターライティング (画面を小さな区画に分けて、区画ごとに当たる光のリストを持つ方式) の資源を結び付ける。旧方式のときは結び付けない。
    if (ctx.Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        dc.constantBuffers[cb::CLUSTER] = cluster.clusterCB;
        dc.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = ReadPart<RenderViewResources>(ctx).punctualLightBuffer;
        // クラスタリストは Clustered モードでしか読まれない (Linear は全数走査)。
        if (UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
            dc.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = cluster.clusterIndexBuffer;
        }
    }
    // b12 + t28 + t31: Spot / Point のシャドウと Cookie。
    // 供給経路 (Legacy / Clustered) によらず束縛する。
    // 点光源・スポットライトの影と、ライトクッキーのテクスチャを結び付ける。
    if (shadow.punctualShadowCB.IsValid()) {
        auto& targets = ctx.resources.RenderTargets();
        dc.constantBuffers[cb::PUNCTUAL_SHADOW] = shadow.punctualShadowCB;
        dc.textures[srv::PUNCTUAL_SHADOW]        = targets.GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        dc.textures[srv::LIGHT_COOKIE]        = targets.GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
}

/// GBuffer の各チャンネル・深度・影・AO・接触影・IBL・反射・ライトプローブ (空間の光を記録した点) のテクスチャを、シェーダーのスロットへ結び付ける。
void BindLightingTextures(const RenderViewInputs& ctx, const LightingAmbientOcclusion& ao, const LightingReflectionState& reflection, DrawCall& dc)
{
    auto& targets = ctx.resources.RenderTargets();
    const auto gbuffer = ctx.Res().Target(resname::GBUFFER);
    dc.textures[srv::GBUFFER0]        = targets.GetColorTexture(gbuffer, 0);
    dc.textures[srv::GBUFFER1]        = targets.GetColorTexture(gbuffer, 1);
    // Deferred の t3 は材質の emissive texture ではなく、GBuffer に保持した線形 HDR emission。
    dc.textures[srv::EMISSIVE]        = targets.GetColorTexture(gbuffer, 2);
    dc.textures[srv::DEPTH]        = targets.GetDepthTexture(gbuffer);
    dc.textures[srv::SHADOW]        = targets.GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    // TEX_SSAO スロット: GTAO(優先) or SSAO の AO テクスチャ
    dc.textures[srv::SSAO]        = ao.texture;
    // TEX_CONTACT_SHADOW: 有効時のみ接触影マスクを供給。無効時は未バインド (シェーダーが
    // contactShadowStrength>0 のガードでサンプルを回避する)。
    dc.textures[srv::CONTACT_SHADOW]       = (ctx.settings.contactShadow.enabled && ctx.Res().Texture(resname::CONTACT_SHADOW_RESULT).IsValid())
        ? ctx.Res().Texture(resname::CONTACT_SHADOW_RESULT)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    dc.textures[srv::IBL_IRRADIANCE]       = ctx.iblIrradiance;
    dc.textures[srv::IBL_PREFILTER]       = ctx.iblPrefilter;
    dc.textures[srv::IBL_BRDF_LUT]       = ReadPart<SkyResources>(ctx).iblBrdfLut;
    // t20 はこのパスと Composite のレイ反射用。無効時は b5 の gate で読まない。
    if (reflection.rayActive) {
        dc.textures[srv::RAY_REFLECTION] = reflection.rayResult;
    }
    if (reflection.ssrActive) {
        dc.textures[srv::SCREEN_REFLECTION] = reflection.ssrResult;
    }
    // TEX_LIGHT_PROBE_SH / _OUTER: 無効ハンドルなら未束縛 (b8 の probeVolumes[i].intensity が 0 で引かない)
    dc.textures[srv::LIGHT_PROBE_SH]       = ctx.lightProbeSH[0];
    dc.textures[srv::LIGHT_PROBE_SH_OUTER]       = ctx.lightProbeSH[1];
    dc.indirectReadTextures = { ctx.lightProbeVisibility[0], ctx.lightProbeVisibility[1] };
}
}

/// @name Deferred ライティング (フルスクリーン PBR)
void ExecuteDeferredLightingPass(const RenderViewInputs& ctx, RenderPassOutputs& out, bool reflectionSource)
{
    // Deferred のライティングパス。GBuffer の情報から画素ごとに光の計算 (PBR: 物理に基づく反射) を行い、結果を HDR バッファへ書く。
    // フルスクリーン描画 (画面全体を覆う 1 枚の三角形) を使い、影・IBL (空の光を環境として使う照明)・AO・反射・ライトプローブなどを 1 回で合成する。
    auto& renderer  = ctx.commands;
    auto& resources = ctx.resources;
    const auto& post = ReadPart<PostProcessResources>(ctx);

    // Sky 色・深度を保持したまま上書きするため SetRenderTarget のみ (Clear しない)。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    // アンビエントオクルージョン (AO: 隅など光が回り込みにくい場所を暗くする効果) の入力を選ぶ。
    const auto ao = SelectLightingAmbientOcclusion(ctx);

    // 反射の使い方 (レイトレーシング・画面空間・従来) を、シェーダーへの定数で伝える。結果は、このパスより前に記録されたかどうかで決まる。
    PostProcCB lightingPostData{};
    lightingPostData.ssaoIntensity = ao.intensity;
    const auto reflection = ResolveLightingReflection(ctx, reflectionSource);
    lightingPostData.rayReflectionEnabled = reflection.rayActive ? 1.0f : 0.0f;
    lightingPostData.reflectionResolveEnabled = reflection.resolveStage;
    lightingPostData.reflectionSsrEnabled = reflection.ssrActive ? 1.0f : 0.0f;
    resources.Update(post.postprocCB, &lightingPostData, sizeof(PostProcCB));

    // ライティングのシェーダーか GBuffer が無ければ描けない。
    const auto& deferred = ReadPart<DeferredResources>(ctx);
    if (!deferred.deferredLightingShader.IsValid() || !ctx.Res().Target(resname::GBUFFER).IsValid()) {
        return;
    }

    renderer::DrawCall dc;
    // 描画コールを組み立てる。頂点数 3 は、全画面を覆う 1 枚の大きな三角形を描くため。
    dc.shader             = deferred.deferredLightingShader;
    dc.pipelineState      = ReadPart<CommonRenderResources>(ctx).postprocPSO;
    dc.vertexCount        = 3;
    BindLightingBuffers(ctx, dc);
    BindLightingTextures(ctx, ao, reflection, dc);
    renderer.Submit(dc, resources);
    // ステンシルシャドウ (形から作る影) があれば、その影を重ね、最後に直接ライトマップを加算する。
    if (ctx.Lighting().stencilLight.w > 0.0f && DrawStencilShadowVolumes(ViewCore{ctx})) {
        lightingPostData.stencilShadowStrength = ctx.Lighting().stencilLight.w;
        resources.Update(post.postprocCB, &lightingPostData, sizeof(lightingPostData));
        dc.pipelineState = ctx.resources.Lifetime().AcquireOwnedSystem<ShadowResources>().stencilShadePso;
        renderer.Submit(dc, resources);
    }
    ApplyDirectLightmaps(ctx, out, dc, reflection.rayRecorded);
    if (reflection.ssrActive) {
        ctx.Res().Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = true;
    }
}

} // namespace fbzz::renderer
