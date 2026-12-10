/// @file    RenderResourceBinding.cpp
/// @brief   機能ごとの持ち主の資源と、ビュー別の資源を、パスが読むハンドル表 (RenderPassHandles) へ束縛する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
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

/// @brief パスが直接読む持ち主 (影・Deferred・反射プローブの共有資源) を、ここで作っておく。
/// @note ビューの描画計画 (PrepareViewRenderPlan) は持ち主を «作らずに» 引くので、計画より前に存在させる必要がある。
/// @note 持ち主は引いた時点で資源を作る。Reset の後は持ち主が作り直しているので、世代は見ない。
void EnsureLightingOwners(ResourceLifetime& lifetime)
{
    static_cast<void>(lifetime.AcquireOwnedSystem<ShadowResources>());
    static_cast<void>(lifetime.AcquireOwnedSystem<DeferredResources>());
    static_cast<void>(lifetime.AcquireOwnedSystem<ProbeCaptureResources>());
}

// 機能ごとの持ち主 (影・ポストプロセスなど) を引き、ハンドル表へ書かせる。持ち主は引いた時点で資源を作る。
// Reset の後は持ち主が作り直しているので、世代は見ない。
void BindOwnedSystemHandles(ResourceManager& resources, RenderPassHandles& handles)
{
    ResourceLifetime& lifetime = resources.Lifetime();
    EnsureLightingOwners(lifetime);
    lifetime.AcquireOwnedSystem<CommonRenderResources>().Bind(handles);
    static_cast<void>(lifetime.AcquireOwnedSystem<SkyResources>());
}

/// @brief フロクセル霧の散乱ボリューム 2 枚の役割 (今フレームに書く側・前フレームの履歴) の向きを、ビューごとに 1 回反転する。
void AdvanceFroxelPingPong(RenderViewResources& view)
{
    // 散乱ボリュームは 2 枚をフレームごとに入れ替える。Inject が scatter へ書きながら
    // history を読むので、同じテクスチャを UAV と SRV に同時に張れない。
    // 向きもビュー別。static だと 1 フレームに 2 回反転し、互いの履歴を読み合う。
    // 向きの読み方は RenderViewResources::FroxelScatter / FroxelScatterHistory (パスは向きを自分で計算しない)。
    view.froxelState.ping = !view.froxelState.ping;
}

/// @brief ビュー単位の拡張グラフィックス定数バッファを渡す。SSR・体積光・モーションブラー・GTAO・TAA・ブルーム・雲・露出の描画先は、パスが RenderViewResources を直接読む。
void BindAdvancedGraphicsHandles(RenderViewResources& view, RenderPassHandles& handles)
{
    // Advanced Graphics ハンドルを passHandles に束縛
    handles.advancedGraphicsCB   = view.advancedGraphicsCB;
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
    // ライト配列のバッファは、ビューごとにプールから借りる。ビューの資源へ置き、パスが直接読む。
    view.punctualLightBuffer = resources.Lifetime().AcquireOwnedSystem<ClusterLightResources>().AcquirePunctualLightBuffer(resources);

    // 機能ごとの持ち主が持つ非所有ハンドルを、このビューの RenderPassHandles へ書く。
    BindOwnedSystemHandles(resources, handles);
    AdvanceFroxelPingPong(view);
    BindAdvancedGraphicsHandles(view, handles);
}

}
