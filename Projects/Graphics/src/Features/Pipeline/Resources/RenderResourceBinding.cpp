/// @file    RenderResourceBinding.cpp
/// @brief   ビューの描画の準備として、共有の持ち主を作り、ビューごとの資源 (G バッファの材質 CB・局所光源バッファ・フロクセルの向き) を整える。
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

/// @brief 共有の持ち主 (影・共通資源・空など) を引いて作っておく。持ち主は引いた時点で資源を作る。
/// @param[in,out] resources 持ち主を引く資源管理器。
/// @note Reset の後は持ち主が作り直しているので、世代は見ない。
void EnsureOwnedSystems(ResourceManager& resources)
{
    ResourceLifetime& lifetime = resources.Lifetime();
    EnsureLightingOwners(lifetime);
    static_cast<void>(lifetime.AcquireOwnedSystem<CommonRenderResources>());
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

} // namespace

void RenderResources::PrepareViewResources(RenderViewResources& view)
{
    // 共有の持ち主を作り、ビューごとの資源を整える。パスは持ち主とビューの資源を直接読む。
    // 呼ばれる時期: ビューの描画の準備で、毎フレーム。
    auto& resources = Manager();
    if (!resources.Get(view.gbufferMaterialCB)) {
        view.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
    }
    // ライト配列のバッファは、ビューごとにプールから借りる。ビューの資源へ置き、パスが直接読む。
    view.punctualLightBuffer = resources.Lifetime().AcquireOwnedSystem<ClusterLightResources>().AcquirePunctualLightBuffer(resources);

    EnsureOwnedSystems(resources);
    AdvanceFroxelPingPong(view);
}

}
