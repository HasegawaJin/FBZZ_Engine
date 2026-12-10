/// @file    RenderResourceBinding.cpp
/// @brief   機能ごとの持ち主の資源と、ビュー別の資源を、パスが読むハンドル表 (RenderPassHandles) へ束縛する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Features/Geometry/Effects/DecalResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/Geometry/VelocityResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Lighting/LightCookiePass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/DecalConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <bit>
#include <cmath>


namespace fbzz::renderer {

namespace {

// 機能ごとの持ち主 (影・ポストプロセスなど) を引き、ハンドル表へ書かせる。持ち主は引いた時点で資源を作る。
// Reset の後は持ち主が作り直しているので、世代は見ない。
void BindOwnedSystemHandles(ResourceManager& resources, RenderPassHandles& handles)
{
    ResourceLifetime& lifetime = resources.Lifetime();
    lifetime.AcquireOwnedSystem<CommonRenderResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ShadowResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ProbeCaptureResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<SkyResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ClusterLightResources>().Bind(resources, handles);
    lifetime.AcquireOwnedSystem<VelocityResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<SkinningComputeResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<DeferredResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<OutlineMaskResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<PostProcessResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<VolumetricCloudResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<FroxelFogResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<DecalResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ParticleResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<TrailResources>().Bind(handles);
}

// ビューが持つレンダーターゲット (ポストプロセス・ブルーム・水・雲・パーティクル・コースティクス) と、露出の資源のハンドルを渡す。
void BindViewTargetHandles(RenderViewResources& view, RenderPassHandles& handles)
{
    // selectionMaskRT / outlineRT はハンドルを配らない。
    // 名前 ("SelectionMask" / "Outline") から res.Target() で引く (登録簿を参照)。
    // ブルームのミップ連鎖の各段のハンドルと大きさ (1/2, 1/4, ... 最小 1) を渡す。
    handles.customPostProcessRT[0] = view.customPostProcess[0];
    handles.customPostProcessRT[1] = view.customPostProcess[1];
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        handles.bloomChain[i]     = view.bloomChain[i];
        handles.bloomUpChain[i]   = view.bloomUpChain[i];
        handles.bloomChainWidth[i]  = (std::max)(1u, view.width / (2u << i));
        handles.bloomChainHeight[i] = (std::max)(1u, view.height / (2u << i));
    }
    handles.bloomHalf         = view.bloomHalf;
    handles.ssaoRaw           = view.ssaoRaw;
    handles.waterMediumAtlasRT = &view.waterMediumAtlasRT;
    handles.waterInterfaceRT = &view.waterInterfaceRT;
    handles.exposureHistogram   = view.exposureHistogram;
    handles.exposureResult      = view.exposureResult;
    handles.exposureResetGeneration = view.exposureResetGeneration;
    handles.cloudRT             = &view.cloudRT;
    handles.waterSceneColorRT   = &view.waterSceneColorRT;
    handles.waterSceneDepthRT   = &view.waterSceneDepthRT;
    handles.cloudDepthRT        = &view.cloudDepthRT;
    handles.particleSceneColorRT = &view.particleSceneColorRT;
    handles.particleOverdrawRT   = &view.particleOverdrawRT;
    handles.particleReactiveRT   = &view.particleReactiveRT;
    handles.causticsDepthRT      = &view.causticsDepthRT;
}

// フロクセル霧の散乱ボリュームのハンドルを渡す。
void BindFroxelHandles(RenderViewResources& view, RenderPassHandles& handles)
{
    // 散乱ボリュームは 2 枚をフレームごとに入れ替える。Inject が scatter へ書きながら
    // history を読むので、同じテクスチャを UAV と SRV に同時に張れない。
    // 向きもビュー別。static だと 1 フレームに 2 回反転し、互いの履歴を読み合う。
    // フロクセル霧の 2 枚の散乱テクスチャは、フレームごとに役割 (今フレームに書く側・前フレームの履歴) を入れ替える。同じテクスチャを書き込みと読み取りに同時には使えないため。
    view.froxelState.ping = !view.froxelState.ping;
    handles.froxelScatter        = view.froxelState.ping
                                     ? view.froxelScatter : view.froxelScatterHistory;
    handles.froxelScatterHistory = view.froxelState.ping
                                     ? view.froxelScatterHistory : view.froxelScatter;
    handles.froxelIntegrated  = view.froxelIntegrated;
}

// 拡張グラフィックス・SSR・体積光・モーションブラー・GTAO の資源のハンドルを渡す。TAA の履歴はそのクラスに任せる。
void BindAdvancedGraphicsHandles(RenderViewResources& view, RenderPassHandles& handles)
{
    handles.decalMaskRT       = view.decalMask;
    handles.lightProbeSH[0]             = {};
    handles.lightProbeSH[1]             = {};
    handles.lightProbeVisibility[0]     = {};
    handles.lightProbeVisibility[1]     = {};

    // Advanced Graphics ハンドルを passHandles に束縛
    handles.advancedGraphicsCB   = view.advancedGraphicsCB;
    // SSR
    handles.ssrResult            = view.ssrResult;
    // Volumetric Lighting
    handles.volumetricResult     = view.volumetricResult;
    // TAA (ping-pong)
    view.taa.Bind(handles);
    // Motion Blur
    handles.motionBlurResult     = view.motionBlurResult;
    // GTAO
    handles.gtaoRaw              = view.gtaoRaw;
}

} // namespace

void RenderResources::BindPassHandles(RenderViewResources& view, RenderPassHandles& handles)
{
    // ビューの資源と、機能ごとの持ち主 (影・ポストプロセスなど) の資源を、描画パスが使う共有ハンドル表 (RenderPassHandles) へ書き込む。
    // パスは所有者を知らなくても、この表からテクスチャやバッファのハンドルを取り出せる。
    // 呼ばれる時期: ビューの描画の準備で、毎フレーム。
    auto& resources = Manager();
    if (!resources.Get(view.gbufferMaterialCB)) {
        view.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
    }
    handles.gbufferMaterialCB = view.gbufferMaterialCB;

    // 機能ごとの持ち主が持つ非所有ハンドルを、このビューの RenderPassHandles へ書く。
    BindOwnedSystemHandles(resources, handles);
    BindViewTargetHandles(view, handles);
    BindFroxelHandles(view, handles);
    BindAdvancedGraphicsHandles(view, handles);
}

}
