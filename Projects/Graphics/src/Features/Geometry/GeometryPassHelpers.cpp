/// @file    GeometryPassHelpers.cpp
/// @brief   Graphics の共通 PSO キャッシュ・影の定数バッファ・リボンの法線の計算。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/MaterialPipelineCache.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "RenderScenePassHelpers.hpp"
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
namespace fbzz::renderer {


namespace {

/// @brief 材質と影の PSO を管理器ごとに所有し、同じ描画状態で共有する。
class MaterialPipelineCache final : public IGpuResourceOwner {
    /// @brief 列挙値をビット幅で切り詰めず、描画状態の全項目で比較する。
    struct DescLess {
        bool operator()(const PipelineStateDesc& a, const PipelineStateDesc& b) const noexcept
        {
            return std::tie(a.rasterizer, a.blend, a.depth, a.depthBias, a.depthBiasSlope, a.stencil)
                 < std::tie(b.rasterizer, b.blend, b.depth, b.depthBias, b.depthBiasSlope, b.stencil);
        }
    };

    struct Entry {
        ResourceHandle<PipelineStateTag> handle; ///< 描画時に貸し出す PSO。
        bool transient = false; ///< 今の一時利用期間に新しく作ったか。
    };

public:
    /// @brief 描画状態は最初の利用時に決まるため、登録時には何も作らない。
    void CreateResources(ResourceManager&) override {}

    /// @brief デバイスを作り直す場合にも一時利用期間は継続し、古い PSO だけを全て返す。
    void ReleaseResources(ResourceManager& resources) override
    {
        for (const auto& item : m_pipelines) {
            resources.Release(item.second.handle);
        }
        m_pipelines.clear();
    }

    /// @brief 今後追加する設定だけを一時利用として扱う。
    void BeginTransient() { m_transientActive = true; }

    /// @brief 一時利用中に作った PSO を返し、開始前から共有していた設定を残す。
    void EndTransient(ResourceManager& resources)
    {
        if (!m_transientActive) {
            return;
        }
        m_transientActive = false;

        std::erase_if(m_pipelines, [&resources](const auto& item) {
            if (!item.second.transient) {
                return false;
            }
            resources.Release(item.second.handle);
            return true;
        });
    }

    /// @brief 同じ設定の有効な PSO を再利用し、初回または失効後にだけ作成する。
    ResourceHandle<PipelineStateTag> Acquire(ResourceManager& resources, const PipelineStateDesc& desc)
    {
        // 既存の PSO を一時利用中に借りても、元の寿命を変えない。
        auto& entry = m_pipelines[desc];
        if (resources.IsLive(entry.handle)) {
            return entry.handle;
        }

        entry.handle = resources.Pipelines().Create(desc);
        entry.transient = m_transientActive;
        return entry.handle;
    }

private:
    std::map<PipelineStateDesc, Entry, DescLess> m_pipelines; ///< 設定ごとの PSO とその寿命。
    bool m_transientActive = false; ///< 新しい設定を一時利用として記録する期間か。
};

/// @brief 通常の材質と影の描画で同じ管理器のキャッシュを使う。
ResourceHandle<PipelineStateTag> GetOrCreateCachedMaterialPSO(
    ResourceManager& resources, const PipelineStateDesc& desc)
{
    return resources.Lifetime().AcquireOwnedSystem<MaterialPipelineCache>().Acquire(resources, desc);
}

} // namespace

void BeginTransientMaterialPipelines(ResourceManager& resources)
{
    resources.Lifetime().AcquireOwnedSystem<MaterialPipelineCache>().BeginTransient();
}

void EndTransientMaterialPipelines(ResourceManager& resources)
{
    if (auto* cache = resources.Lifetime().TryGetOwnedSystem<MaterialPipelineCache>()) {
        cache->EndTransient(resources);
    }
}

renderer::ResourceHandle<renderer::PipelineStateTag> GetOrCreateMaterialPSO(
    renderer::ResourceManager& resources,
    renderer::BlendMode        blend,
    bool                       doubleSided,
    int32_t                    depthBias,
    float                      depthBiasSlope,
    MaterialFillMode           fill)
{
    // 材質の描画設定から、描画用 PSO を取得 (無ければ作成) する。
    // 両面描画はバックフェースカリングを無効化する。
    const renderer::RasterizerMode raster = fill == MaterialFillMode::WIREFRAME
        ? (doubleSided ? renderer::RasterizerMode::WIREFRAME_NOCULL : renderer::RasterizerMode::WIREFRAME)
        : (doubleSided ? renderer::RasterizerMode::SOLID_NOCULL : renderer::RasterizerMode::SOLID);
    // 不透明なら深度テストと書き込みの両方を有効 (DEPTH_ON)、半透明などなら読み取りのみ (DEPTH_READ) にする。
    // 半透明・加算は深度書き込みをオフにし、背後のオブジェクトが透けて見えるようにする。
    const renderer::DepthMode depth = (IsOpaqueBlend(blend))
        ? renderer::DepthMode::DEPTH_ON
        : renderer::DepthMode::DEPTH_READ;

    return GetOrCreateCachedMaterialPSO(resources, {raster, blend, depth, depthBias, depthBiasSlope});
}

ResourceHandle<PipelineStateTag> GetOrCreateOpaqueShadowPSO(
    ResourceManager& resources, bool doubleSided, int32_t depthBias, float depthBiasSlope)
{
    // 影用の不透明 PSO を取得 (無ければ作成) する。影は深度だけを書けばよいので、ピクセルシェーダーを使わない深度書き込みの設定にする。
    const auto raster = doubleSided ? RasterizerMode::SOLID_NOCULL : RasterizerMode::SOLID;
    return GetOrCreateCachedMaterialPSO(resources,
        {raster, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_WRITE_NO_PS, depthBias, depthBiasSlope});
}

ResourceHandle<PipelineStateTag> GetOrCreateDepthPrepassPSO(
    ResourceManager& resources, bool doubleSided, int32_t depthBias, float depthBiasSlope)
{
    // 色より先に書く深度を、色の描画の深度より奥へずらす量 (D32_FLOAT の最小の刻みで数える)。
    // 「手前なら描く」の判定は等しい深度を通さない。頂点の計算が PSO ごとに最後の数桁だけ違っても色が抜けないように、数桁ぶんの余裕を取る。
    // 近い面が 0.1 m のカメラなら 20 m 先で 0.05 mm に満たないので、ほかの面の隠れ方は変わらない。
    constexpr int32_t SETBACK = 16;
    const auto raster = doubleSided ? RasterizerMode::SOLID_NOCULL : RasterizerMode::SOLID;
    return GetOrCreateCachedMaterialPSO(resources,
        {raster, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_PREPASS, depthBias - SETBACK, depthBiasSlope});
}


ShadowConstantsCB MakeShadowConstants(const ViewCore& core, const ShadowSettings& shadow)
{
    // 太陽光などの平行光源の影 (カスケードシャドウマップ) をシェーダーが読むための定数を作る。
    // カスケードは、視点からの距離で複数に分けた影の範囲。その行列・位置・バイアス・雲の影の設定を、シェーダー側の構造体へ詰める。
    ShadowConstantsCB data{};

    // 全カスケードが共有する 1 枚のアトラスなので、テクセルサイズはアトラス全体基準。
    // カスケード内 UV → アトラス UV への写像は HLSL 側 (cascadeAtlasRect) が行う。
    const float texel = 1.0f / static_cast<float>((std::max)(shadow.mapResolution, 1u));
    data.shadowMapTexelSize[0] = texel;
    data.shadowMapTexelSize[1] = texel;

    // カスケード数は 1 から上限の間に収める。ぼかし幅 (cascadeBlend) は 0 から 0.5 に収める。
    const int count = std::clamp(core.PassInputs().Lighting().shadowCascadeCount, 1, renderer::kMaxShadowCascades);
    data.cascadeCount     = count;
    data.cascadeBlend     = std::clamp(shadow.cascadeBlend, 0.0f, 0.5f);
    // 可視化は分割している時だけ意味がある。1 分割で有効なままだと画面全体が
    // カスケード 0 の色に染まるだけなので、ここで落とす。
    data.cascadeDebugView = (shadow.debugVisualizeCascades && count > 1) ? 1 : 0;

    // カスケードごとの行列・アトラス上の位置・バイアスを書く。
    float bias[renderer::kMaxShadowCascades] = {};
    for (int i = 0; i < renderer::kMaxShadowCascades; ++i) {
        // 未使用スロットは最遠カスケードで埋める。HLSL 側は cascadeCount までしか
        // 見ないが、未初期化の行列が残ると RenderDoc 等で追うときに紛らわしい。
        const ShadowCascade& cascade = core.PassInputs().Lighting().shadowCascades[(i < count) ? i : count - 1];
        data.cascadeViewProjection[i] = cascade.viewProjection;
        data.cascadeAtlasRect[i]      = cascade.atlasRect;
        bias[i]                       = cascade.biasNDC;
    }
    // カスケードごとの奥行きの境界 (splitFar) を書く。カスケード数が少ないときは、最後のカスケードの値で埋める。
    data.cascadeBias = { bias[0], bias[1], bias[2], bias[3] };
    data.cascadeSplitFar = {
        core.PassInputs().Lighting().shadowCascades[0].splitFar,
        core.PassInputs().Lighting().shadowCascades[(std::min)(1, count - 1)].splitFar,
        core.PassInputs().Lighting().shadowCascades[(std::min)(2, count - 1)].splitFar,
        core.PassInputs().Lighting().shadowCascades[(std::min)(3, count - 1)].splitFar
    };
    // カメラの位置と向きを書く (カスケードの選択に使う)。
    const math::Vector3 forward = core.GetCamera().GetForward();
    data.shadowCameraPosition = { core.GetCamera().m_position.x, core.GetCamera().m_position.y, core.GetCamera().m_position.z, 0.0f };
    data.shadowCameraForward = { forward.x, forward.y, forward.z, 0.0f };

    // 単一のライト行列で足りるパス向け (= 最遠カスケード)。
    // cascadeCount == 1 のときはカスケード 0 と同一なので、従来の単一シャドウマップ経路と一致する。
    data.lightViewProjection = core.PassInputs().Lighting().lightVP;
    data.shadowBias          = core.PassInputs().Lighting().shadowBiasNDC;
    data.shadowStrength      = core.PassInputs().Lighting().shadowStrength;
    data.shadowPcfRadius     = shadow.pcfRadius;

    data.cloudShadowStrength = core.PassInputs().Lighting().cloudShadowStrength;
    data.cloudShadowCoverage = core.PassInputs().Lighting().cloudShadowCoverage;
    data.cloudShadowScale    = core.PassInputs().Lighting().cloudShadowScale;
    data.cloudShadowSpeed    = core.PassInputs().Lighting().cloudShadowSpeed;
    data.cloudShadowTime     = core.PassInputs().Lighting().cloudShadowTime;
    data.cloudShadowWindX    = core.PassInputs().Lighting().cloudShadowWindX;
    data.cloudShadowWindZ    = core.PassInputs().Lighting().cloudShadowWindZ;

    return data;
}

void UpdateShadowConstants(const ViewCore& core, const ShadowSettings& shadow)
{
    // 作った影の定数を GPU の定数バッファへ書き込む。
    const auto data = MakeShadowConstants(core, shadow);
    core.Resources().Update(core.Owner<ShadowResources>().shadowCB, &data, sizeof(data));
}

PunctualShadowConstantsCB MakePunctualShadowConstants(const ViewCore& core, const ShadowSettings& shadow)
{
    // 点光源・スポットライト (一点から出る光) の影、ライトクッキー (光の形を決める型紙のテクスチャ)、大きさを持つ光源の定数を作る。
    PunctualShadowConstantsCB data{};

    // 全スロットが 1 枚のアトラスを共有するので、テクセルサイズはアトラス全体基準。
    // タイル内 UV → アトラス UV への写像は HLSL 側 (punctualShadowRect) が行う。
    const float texel =
        1.0f / static_cast<float>((std::max)(core.PassInputs().Lighting().punctualShadowResolution, 1u));
    data.punctualShadowTexel[0] = texel;
    data.punctualShadowTexel[1] = texel;
    data.punctualShadowPcf      = std::clamp(shadow.punctualPcfRadius, 0, 3);

    // 影のスロットごとに、行列・アトラス上の範囲・パラメーターを書く。
    // 未使用スロットは 0 のまま残す。HLSL 側は punctualShadowCount までしか見ない。
    const int count = std::clamp(core.PassInputs().Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows);
    data.punctualShadowCount = count;
    for (int i = 0; i < count; ++i) {
        const PunctualShadowView& view = core.PassInputs().Lighting().punctualShadowViews[i];
        data.punctualShadowVP[i]     = view.viewProjection;
        data.punctualShadowRect[i]   = view.atlasRect;
        data.punctualShadowParams[i] =
            { view.biasNDC, view.shadowStrength, view.penumbraTexels, 0.0f };
    }

    // ライトクッキーも 1 枚のアトラスにまとめられているので、アトラスの大きさからテクセルの大きさを求め、各クッキーの行列と範囲を書く。
    data.lightCookieTexel[0] = 1.0f / static_cast<float>(kLightCookieAtlasWidth);
    data.lightCookieTexel[1] = 1.0f / static_cast<float>(kLightCookieAtlasHeight);
    const int cookieCount = std::clamp(core.PassInputs().Lighting().lightCookieViewCount, 0, kMaxLightCookies);
    data.lightCookieCount = cookieCount;
    for (int i = 0; i < cookieCount; ++i) {
        data.lightCookieVP[i]   = core.PassInputs().Lighting().lightCookieViews[i].viewProjection;
        data.lightCookieRect[i] = core.PassInputs().Lighting().lightCookieViews[i].atlasRect;
    }

    // レガシー経路の「大きさを持つ光源」。b3 に型が無いので実体ごと載せる。
    // レイアウトは PunctualShadowConstants.hlsli のコメントと FBZZ_PunctualAt が正本。
    // 大きさを持つ光源 (面光源) を、定数バッファの中へ 1 件あたり固定の行数で並べて書く。
    const int shapedCount = std::clamp(core.PassInputs().Lighting().legacyShapedLightCount, 0, kMaxLegacyShapedLights);
    data.legacyShapedLightCount = shapedCount;
    for (int i = 0; i < shapedCount; ++i) {
        const PunctualLightGPU& a = core.PassInputs().Lighting().legacyShapedLights[i];
        math::Vector4* dst = &data.legacyShapedLight[i * kLegacyShapedLightStride];
        dst[0] = { a.position,  a.range };
        dst[1] = { a.color,     a.intensity };
        dst[2] = { a.direction, 0.0f };
        dst[3] = { a.tangent,   a.halfWidth };
        dst[4] = { a.bitangent, a.halfHeight };
        // y は両面フラグ。PunctualLightGPU では outerCos の枠に載せてある。
        // z は影のスロット番号。legacyPunctualSlots は b3 の 12 枠に紐付いた表なので、
        // b3 に席の無い「大きさを持つ光源」はそこから引けない。空いている枠へ載せる。
        dst[5] = { static_cast<float>(a.type), a.outerCos,
                   static_cast<float>(a.shadowIndex), 0.0f };
    }

    // レガシー経路のスロット番号と光源半径。「無し」は -1 (ctx 側の既定値がそう)。0 は「スロット 0」という有効な番号のため 0 埋めでは済ませられず、影を持たないライトが他のライトのシャドウマップを引いてしまう。
    for (int i = 0; i < kMaxLegacyPunctualLights; ++i) {
        data.legacyPunctualSlots[i] = {
            static_cast<float>(core.PassInputs().Lighting().legacyShadowSlots[i]),
            static_cast<float>(core.PassInputs().Lighting().legacyCookieSlots[i]),
            core.PassInputs().Lighting().legacySourceRadius[i],
            0.0f
        };
    }

    return data;
}

void UpdatePunctualShadowConstants(const ViewCore& core, const ShadowSettings& shadow)
{
    // 点光源の影の定数を GPU へ書き込む。定数バッファが作られていないなら何もしない。
    const auto& shadowResources = core.Owner<ShadowResources>();
    if (!shadowResources.punctualShadowCB.IsValid()) {
        return;
    }
    const auto data = MakePunctualShadowConstants(core, shadow);
    core.Resources().Update(shadowResources.punctualShadowCB, &data, sizeof(data));
}


math::Vector3 ComputeCameraFacingRibbonNormal(
    const math::Vector3& direction, const math::Vector3& cameraPos, const math::Vector3& point)
{
    // 帯状の形 (リボン・トレイル) の面が、カメラの方を向くように、帯の幅方向を表す法線を返す。
    // 帯の面をカメラへ向けるには、幅方向を「進行方向 × 視線方向」に取る。
    // カメラへの向きを求める。距離が 0 に近いときは、上方向を使う。
    math::Vector3 up = cameraPos - point;
    if (up.LengthSq() > math::EPSILON * math::EPSILON) {
        up = up.Normalized();
    }
    else {
        up = math::Vector3::UP;
    }
    // 進行方向と視線がほぼ平行だと外積が退化して帯が消える。安定な軸へ逃がす。
    if (std::abs(math::Vector3::Dot(direction, up)) > 0.99f) {
        up = math::Vector3::UP;
    }
    if (std::abs(math::Vector3::Dot(direction, up)) > 0.99f) {
        up = math::Vector3::RIGHT;
    }

    // 外積で「進行方向」と「視線方向」の両方に垂直な向きを求める。これが帯の幅方向になる。結果が 0 に近ければ右方向を返す。
    const math::Vector3 normal = math::Vector3::Cross(direction, up);
    return normal.LengthSq() > math::EPSILON * math::EPSILON
        ? normal.Normalized() : math::Vector3::RIGHT;
}



}
