/// @file    TaaHistoryResources.cpp
/// @brief   TAA (時間方向のアンチエイリアス) の履歴テクスチャの用意・無効化・ハンドル表への束縛。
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

void TaaHistoryResources::Prepare(ResourceManager& resources, uint32_t width, uint32_t height)
{
    // TAA (時間をまたぐアンチエイリアス) の履歴テクスチャ (前フレームの色・深度、位相別の色) を、画面サイズに合わせて用意する。
    // 呼ばれる時期: TAA が有効なビューの準備で、フレームごと。履歴が足りなければ作り直し、位相履歴の確保に失敗したら基本の TAA だけで動く。
    // 個別に準備する利用元でも、解像度変更時には位相の確保を改めて試す。
    // 画面サイズが変わっていたら、古いサイズの履歴は使えないので全部捨てる。
    const auto* previous = resources.Get(m_colorA.Get());
    if (previous && (previous->GetWidth() != width || previous->GetHeight() != height)) {
        Disable();
    }

    // まず基本の履歴 (色と深度の 2 組) を用意する。失敗したら今フレームは諦める。
    if (!PrepareColorHistory(resources, width, height)) {
        return;
    }
    if (m_phaseAllocationFailed) {
        return;
    }
    // 位相履歴 (数フレームぶんの未蓄積の色) と、その定数バッファを用意する。全部そろっていれば何もしない。
    if (!resources.Get(m_cycle.Get())) {
        m_cycle.Reset(resources.Buffers().CreateConstant(sizeof(TaaCycleCB)));
    }
    bool ready = resources.Get(m_cycle.Get()) != nullptr;
    for (const auto& phase : m_phases) {
        ready = ready && resources.Get(phase.Get()) != nullptr;
    }
    if (ready) {
        return;
    }

    // 途中までしかそろっていないときは作り直す。確保できなければ「確保失敗」を覚えて、基本の TAA のまま動き続け、警告を出す。
    // 途中までの位相履歴はローカル所有のまま返却し、基本の TAA に戻す。
    Invalidate();
    m_phases = {};
    if (TryCreatePhases(resources, width, height)) {
        return;
    }
    m_phaseAllocationFailed = true;
    FBZZ_LOG_WARN("TAA: phase history allocation failed; using the previous temporal resolve");
}

bool TaaHistoryResources::PrepareColorHistory(ResourceManager& resources, uint32_t width, uint32_t height)
{
    // TAA の基本の履歴 (色と深度を持つ 2 枚: ピンポン用) を用意する。すでに両方あれば何もしない。
    // 2 枚そろって初めて公開し、片方だけ作れたときは捨てて次のフレームで再試行する。
    if (resources.Get(m_colorA.Get()) && resources.Get(m_colorB.Get())) {
        return true;
    }
    m_colorA.Reset();
    m_colorB.Reset();
    Invalidate();
    flip = false;

    // 色と深度は常に 2 組揃えて公開する。失敗時は途中までの資源を戻し、次のフレームで再試行する。
    OwnedResource<RenderTargetTag> first = resources.RenderTargets().Create(width, height, TAA_HISTORY_DESC);
    if (!resources.Get(first.Get())) {
        return false;
    }
    OwnedResource<RenderTargetTag> second = resources.RenderTargets().Create(width, height, TAA_HISTORY_DESC);
    if (!resources.Get(second.Get())) {
        return false;
    }
    m_colorA = std::move(first);
    m_colorB = std::move(second);
    return true;
}

bool TaaHistoryResources::TryCreatePhases(ResourceManager& resources, uint32_t width, uint32_t height)
{
    // 位相履歴 (フレームごとに別の 1 枚を使う、未蓄積の色のテクスチャ群) をまとめて作る。1 枚でも失敗したら、1 枚も公開しない (false)。
    if (!resources.Get(m_cycle.Get())) {
        return false;
    }
    decltype(m_phases) pending;
    for (auto& phase : pending) {
        phase.Reset(resources.RenderTargets().Create(width, height, TAA_PHASE_DESC));
        if (!resources.Get(phase.Get())) {
            return false;
        }
    }
    m_phases = std::move(pending);
    return true;
}

void TaaHistoryResources::Disable()
{
    // TAA の履歴をすべて破棄する。TAA を使わない設定のときや、サイズが変わったときに呼ばれる。
    m_colorA.Reset();
    m_colorB.Reset();
    m_phases = {};
    m_cycle.Reset();
    m_phaseAllocationFailed = false;
    flip = false;
    Invalidate();
    previousDepthInputs.clear();
    currentDepthInputs.clear();
}

void TaaHistoryResources::Bind(RenderPassHandles& handles) const
{
    // 履歴テクスチャのハンドルと、ピンポンの向きを、描画パスが使う共有ハンドル表へ書く。
    handles.taaHistoryA = m_colorA.Get();
    handles.taaHistoryB = m_colorB.Get();
    for (size_t phase = 0; phase < m_phases.size(); ++phase) {
        handles.taaRawHistory[phase] = m_phases[phase].Get();
    }
    handles.taaCycleCB = m_cycle.Get();
    handles.taaFlip = flip;
}

} // namespace fbzz::renderer
