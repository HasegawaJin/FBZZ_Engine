/// @file    GeometryPasses.hpp
/// @brief   Graphics 内の共通ジオメトリ束縛と描画パス。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/Effects/Particles/ParticleGpuSort.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Visibility/RenderVisibility.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Renderer/View/RenderPassNames.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <vector>
#include <algorithm>
namespace fbzz::renderer {
struct OcclusionPasses {
    bool meshGBuffer = true;
    bool meshForward = true;
    bool terrainGBuffer = true;
    bool terrainForward = true;
};
/// @note 確定した実行計画の色・深度パスだけを登録する。影・別カメラへ深度を流用しない。
FBZZ_GRAPHICS_API void PrepareViewOcclusion(RenderPassContext& ctx, OcclusionPasses passes = {});
FBZZ_GRAPHICS_API void RasterTerrainOccluders(RenderPassContext& ctx);
/// @return 公開データ、カメラ、カリング方針、パスの上書き設定、資源の世代のいずれかが変われば false。CPU の照会と GPU への転送はともにカリングを省く。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewOcclusionCurrent(const RenderPassContext& ctx);
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewOccluded(const RenderPassContext& ctx, const math::Vector3& center, float radius);
/// @param[in] worldMargin ワールド空間の変形余白 [m]。ローカル AABB へ二重に加えない。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewAabbOccluded(const RenderPassContext& ctx, const math::Matrix4& world,
    const math::Vector3& low, const math::Vector3& high, float worldMargin = 0);
FBZZ_GRAPHICS_API void ExecuteShadowPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteForwardPasses(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteGBufferPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteDeferredDepthCopyPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteDeferredLightingPass(RenderPassContext& ctx);
/// @brief Forward に振り分けられた不透明メッシュを既存の HDR に描く。
/// @param[in,out] ctx Deferred ビューの描画資源とコマンドの状態。
FBZZ_GRAPHICS_API void ExecuteDeferredForwardOpaquePass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteDeferredForwardTransparentPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteForwardTransparentPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteSkinningRequests(RenderPassContext& ctx);
/// @return バッチ化が無効か、バックエンドまたはシェーダーが bindless 出力行を読めない場合は無効ハンドル。
FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> ResolveSkinningBatchShader(RenderPassContext& ctx);
/// @note 提出済みのフレーム処理の完了後、シーンのスキニングキャッシュを破棄する前に呼ぶ。
FBZZ_GRAPHICS_API void ReleaseSkinningRequestCaches(ResourceManager& resources);
class SkinningComputePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "SkinningCompute"; }
    void Setup(PassBuilder&, const RenderPassContext&) const override {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
/// @note 背景色とクリア方法は CameraComponent が持ち、renderer::Camera 経由で各パスへ届く。
/// @note 既定値は renderer::kDefaultBackgroundColor が正本。ここに定数を置くと、
/// @note カメラ設定を無視して塗る経路が生まれるため置かない。

/// @brief 描画開始時の hdrRT 初期化。clearMode の判断はこの 1 関数に閉じる。
/// @note Forward と Deferred が同じ判断を別々に書くと、片方だけ新しいモードに追従し損ね «描画パスによって背景が違う» という壊れ方をする。
inline void ClearForCamera(renderer::IRenderer& renderer, const renderer::Camera& camera)
{
    if (camera.m_clearMode == renderer::CameraClearMode::DepthOnly) {
        // カラーは前に描かれたものを残し、深度だけリセットする。
        // IRenderer::Clear は色と深度を両方消すため、ここでは使えない。
        renderer.ClearDepth();
        return;
    }
    renderer.Clear(camera.m_backgroundColor);
}

/// @brief マテリアルを前方描画するピクセルシェーダーへ、共通のシェーディング資源を束縛する。
/// @note 束縛対象: ライト供給元 (b9/t29、t30 は Clustered のみ) は Legacy 以外の全経路、Spot/Point のシャドウアトラスと Cookie (b12/t28/t31) は供給経路によらず常に、画面空間 AO と接触影 (t23/t24) は GBuffer が用意できているときだけ。
/// @note DX11 は PSSetShaderResources、DX12 はピクセル SRV テーブルへ別々に渡すが、DrawCall に詰める契約は共通なので、この関数で各描画パスの束縛漏れを防ぐ。
/// @note Forward/Deferred は Linear、Forward+/Deferred+ は Clustered。同じ t29 を読むため絵は一致し、違いはクラスタで絞るかどうかだけ。Legacy は統合配列を用意できない経路で b3 を読む。
/// @note シャドウ束縛は Legacy の早期 return より前に置く。Legacy でも Spot/Point の影と Cookie は効かせたいため (スロット番号は b12 の legacyPunctualSlots から引く)。
/// @note forceLinearLights: クラスタリストはメインカメラの視錐台に対し 1 回だけ作られるため、別視点のパスが読むとタイル座標も Z スライスも対応が取れず画面の別の場所のライトを拾う。そうしたパスは統合配列を全数走査する Linear へ落とす (カリングは効かないが顔ぶれは必ず正しい)。
inline void BindForwardShadingResources(renderer::DrawCall& drawCall, const RenderPassContext& ctx,
                                        bool forceLinearLights = false)
{
    const auto mediumAtlas = ctx.waterMediumPassActive && ctx.handles.waterMediumAtlasRT
        && ctx.handles.waterMediumAtlasRT->IsValid()
        ? ctx.resources.GetColorTexture(*ctx.handles.waterMediumAtlasRT, 0)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    if (ctx.waterMediumPassActive && ctx.handles.waterMediumTable.IsValid() && mediumAtlas.IsValid()) {
        drawCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
        drawCall.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlas;
    } else {
        drawCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = {};
        drawCall.textures[srv::WATER_MEDIUM_ATLAS] = {};
    }

    // t23 / t24: 画面空間 AO と接触影。Deferred は DeferredLighting が全画面でまとめて適用できるが Forward には合流点が無いため、各マテリアルが自分の画素で引く。
    // Deferred の中の Forward 描画 (半透明・エフェクト・スキンド) は DeferredLighting を通らないためここでも同じ遮蔽が要る。DeferredLighting 本体は自前で t9/t24 を宣言し共有ヘッダーをコンパイル時に外しているため二重適用にはならない。
    if (ctx.screenAoTexture.IsValid()) {
        drawCall.textures[srv::SCREEN_AO] = ctx.screenAoTexture;
    }
    if (ctx.screenContactShadowTexture.IsValid()) {
        drawCall.textures[srv::CONTACT_SHADOW] = ctx.screenContactShadowTexture;
    }
    // t22 / t21: Light Probe Volume の SH (内側 / 外側)。引くかどうかは b8 の probeVolumes[i].intensity が決める。
    if (ctx.handles.lightProbeSH[0].IsValid()) {
        drawCall.textures[srv::LIGHT_PROBE_SH] = ctx.handles.lightProbeSH[0];
    }
    if (ctx.handles.lightProbeSH[1].IsValid()) {
        drawCall.textures[srv::LIGHT_PROBE_SH_OUTER] = ctx.handles.lightProbeSH[1];
    }
    drawCall.indirectReadTextures = { ctx.handles.lightProbeVisibility[0], ctx.handles.lightProbeVisibility[1] };

    if (!forceLinearLights && ctx.handles.punctualShadowCB.IsValid()) {
        // b12
        drawCall.constantBuffers[cb::PUNCTUAL_SHADOW] = ctx.handles.punctualShadowCB;
        drawCall.textures[srv::PUNCTUAL_SHADOW] =
            // t28
            ctx.resources.GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        drawCall.textures[srv::LIGHT_COOKIE] =
            // t31
            ctx.resources.GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }

    if (ctx.Lighting().clusterLightMode == ClusterLightMode::Legacy) {
        return;
    }

    if (forceLinearLights) {
        drawCall.constantBuffers[cb::CLUSTER] = ctx.handles.clusterLinearCB;
        drawCall.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = ctx.handles.punctualLightBuffer;
        // t30 は束縛しない。Linear では読まれない
        return;
    }

    drawCall.constantBuffers[cb::CLUSTER] = ctx.handles.clusterCB;
    drawCall.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = ctx.handles.punctualLightBuffer;
    if (UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
        drawCall.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = ctx.handles.clusterIndexBuffer;
    }
}

/// @note パーティクル最大描画数。RenderSystem の VB/IB 確保と ParticlePass で共有する。
constexpr int kMaxParticleDraw = 10000;

/// @brief リボン 1 点ぶんの法線 (帯の幅方向)。カメラへ正対する向きを返す。
/// @note 帯は板なので、幅方向を進行方向とカメラ方向の両方に直交させないと視点によって「線」に潰れる。Trail ノードと粒子リボンで同じ式を使う。
[[nodiscard]] FBZZ_GRAPHICS_API math::Vector3 ComputeCameraFacingRibbonNormal(
    const math::Vector3& direction, const math::Vector3& cameraPos, const math::Vector3& point);

/// @note ポリラインの各点に「帯の幅方向」を割り当てる。隣り合う線分の法線を平均 (マイター) する。
/// @param[in] normalOf (正規化済み進行方向, 点) -> 幅方向。Trail ノードは alignment で、
/// @note 粒子リボンはカメラ正対で決めるため、そこだけを呼び出し側に委ねる
/// @note 長さ 0 の線分は寄与しない。前後とも 0 なら RIGHT を残す
template<class NormalFn>
void BuildRibbonMiterNormals(const std::vector<math::Vector3>& points,
                             NormalFn&& normalOf,
                             std::vector<math::Vector3>& outNormals)
{
    outNormals.assign(points.size(), math::Vector3::RIGHT);

    for (std::size_t i = 0; i < points.size(); ++i) {
        math::Vector3 left{}, right{};
        bool hasLeft = false, hasRight = false;
        if (i > 0) {
            const math::Vector3 direction = points[i] - points[i - 1u];
            if (direction.LengthSq() > math::EPSILON * math::EPSILON) {
                left = normalOf(direction.Normalized(), points[i]);
                hasLeft = true;
            }
        }
        if (i + 1u < points.size()) {
            const math::Vector3 direction = points[i + 1u] - points[i];
            if (direction.LengthSq() > math::EPSILON * math::EPSILON) {
                right = normalOf(direction.Normalized(), points[i]);
                hasRight = true;
            }
        }

        if (hasLeft && hasRight) {
            math::Vector3 miter = left + right;
            miter = miter.LengthSq() > math::EPSILON * math::EPSILON ? miter.Normalized() : right;
            // 鋭角では 1/cos が発散して帯が破裂する。0.5 (=120度) で頭打ちにする。
            const float cosHalfAngle = (std::max)(math::Vector3::Dot(miter, left), 0.5f);
            outNormals[i] = miter * (1.0f / cosHalfAngle);
        } else if (hasLeft || hasRight) {
            outNormals[i] = hasRight ? right : left;
        }
    }
}


class CullStatsRollback {
public:
    explicit CullStatsRollback(RenderPassContext& ctx)
        : m_ctx(ctx)
        , m_totalObjects(ctx.statsTotalObjects)
        , m_frustumCulled(ctx.statsFrustumCulled)
        , m_occlusionCulled(ctx.statsOcclusionCulled)
        , m_distanceCulled(ctx.statsDistanceCulled)
        , m_smallObjectCulled(ctx.statsSmallObjectCulled)
        , m_gpuVisibilityUnknownObjects(ctx.statsGpuVisibilityUnknownObjects) {}
    ~CullStatsRollback()
    {
        m_ctx.statsTotalObjects      = m_totalObjects;
        m_ctx.statsFrustumCulled     = m_frustumCulled;
        m_ctx.statsOcclusionCulled   = m_occlusionCulled;
        m_ctx.statsDistanceCulled    = m_distanceCulled;
        m_ctx.statsSmallObjectCulled = m_smallObjectCulled;
        m_ctx.statsGpuVisibilityUnknownObjects = m_gpuVisibilityUnknownObjects;
    }
    CullStatsRollback(const CullStatsRollback&) = delete;
    CullStatsRollback& operator=(const CullStatsRollback&) = delete;

private:
    RenderPassContext& m_ctx;
    int m_totalObjects;
    int m_frustumCulled;
    int m_occlusionCulled;
    int m_distanceCulled;
    int m_smallObjectCulled;
    int m_gpuVisibilityUnknownObjects;
};

inline void DeclareScreenSpaceOcclusionReads(PassBuilder& builder, const RenderPassContext& ctx)
{
    if (ctx.ssaoEnabled) {
        builder.Read(resname::SSAO);
    }
    if (ctx.settings.IsGtaoActive()) {
        builder.Read(resname::GTAO_RESULT);
    }
    if (ctx.settings.contactShadow.enabled) {
        builder.Read(resname::CONTACT_SHADOW_RESULT);
    }
}

FBZZ_GRAPHICS_API renderer::ResourceHandle<renderer::PipelineStateTag> GetOrCreateMaterialPSO(
    renderer::ResourceManager& resources,
    renderer::BlendMode        blend,
    bool                       doubleSided,
    int32_t                    depthBias      = 0,
    float                      depthBiasSlope = 0.0f,
    bool                       wireframe = false);
FBZZ_GRAPHICS_API void UpdateShadowConstants(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void UpdatePunctualShadowConstants(RenderPassContext& ctx);
/// @note GPU へ書き込まず、当該ビューの現在のライト／影入力を値として組み立てる。
[[nodiscard]] FBZZ_GRAPHICS_API ShadowConstantsCB MakeShadowConstants(const RenderPassContext& ctx);
/// @note b12 の光源形状と sourceRadius は影・cookie provider を外す捕捉でも維持する。
[[nodiscard]] FBZZ_GRAPHICS_API PunctualShadowConstantsCB MakePunctualShadowConstants(const RenderPassContext& ctx);
class SkyPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

class SunMoonPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

class LightCookiePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "LightCookie"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

class ClusterLightCullPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ClusterLightCull"; }
    void Setup(PassBuilder&, const RenderPassContext&) const override {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

class ObjectMaskPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ObjectMask"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

class WaterCausticsPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterCaustics"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

FBZZ_GRAPHICS_API void ExecuteSkyPass                        (RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteSunMoonPass                    (RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteSkyCapturePass                 (RenderPassContext& ctx, bool animateCloudSettings = false);
FBZZ_GRAPHICS_API void ExecuteSkyLightBakePass               (RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteLightCookiePass                (RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ReleaseLightCookieCache               ();
FBZZ_GRAPHICS_API void ExecuteClusterLightCullPass           (RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteObjectMaskPass                (RenderPassContext& ctx);
class DecalDepthCopyPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "DecalDepthCopy"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
class DecalPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Decal"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
FBZZ_GRAPHICS_API void ExecuteDecalPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteDecalDepthCopyPass(RenderPassContext& ctx);
class ForwardOpaquePass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
enum class GBufferPassMode {
    /// @brief Forward 経路の «深度と法線のプリパス»。画面空間効果への入力だけを作る。
    /// @note Forward に GBuffer は無い。DeferredLighting は動かず、ここで書いた値を読むのは
    /// @note SSAO / GTAO / SSR / 接触影だけ。同じ RT を使うだけで役割が違う。
    /// @see Docs/design/pipeline-boundary.md §4
    DepthNormalPrepass,
    Deferred,       ///< @brief Deferred 本経路。ライティングしないので何も読まない
};
class GBufferPass final : public IRenderPass {
public:
    explicit GBufferPass(GBufferPassMode mode) : m_mode(mode) {}
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    OcclusionDepthRole GetOcclusionDepthRole() const override
    {
        return m_mode == GBufferPassMode::Deferred ? OcclusionDepthRole::MESH_GBUFFER : OcclusionDepthRole::NONE;
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;

private:
    GBufferPassMode m_mode;
};
class DeferredDepthCopyPass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::DEFERRED_DEPTH_COPY; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::DEFERRED_DEPTH_COPY; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
/// @brief Deferred ビューの不透明 Forward 描画を HDR に合成する。
class DeferredForwardOpaquePass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::DEFERRED_FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
class ForwardTransparentPass final : public IRenderPass {
public:
    explicit ForwardTransparentPass(bool deferred = false, bool waterfalls = false)
        : m_deferred(deferred), m_waterfalls(waterfalls) {}
    /// @note Deferred の旧 ID は保存済み passOverrides との互換性のため維持する。
    std::string_view Name() const override
    {
        if (m_waterfalls) {
            return "WaterfallSurfaces";
        }
        return m_deferred ? "DeferredForwardTransparent" : "ForwardTransparent";
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
private:
    bool m_deferred;
    bool m_waterfalls;
};
using DeferredForwardTransparentPass = ForwardTransparentPass;
class DeferredLightingPass final : public IRenderPass {
public:
    explicit DeferredLightingPass(bool reflectionSource = false) : m_reflectionSource(reflectionSource) {}
    std::string_view Name() const override
    {
        return m_reflectionSource ? "ReflectionSourceLighting" : "DeferredLighting";
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;

private:
    bool m_reflectionSource;
};
class ShadowPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Shadow"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
class VelocityPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Velocity"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
class ParticlePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Particle"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
class ParticleOverdrawPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ParticleOverdraw"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
class ParticleReactivePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ParticleReactive"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
FBZZ_GRAPHICS_API void ExecuteParticlePass(RenderPassContext& context);
FBZZ_GRAPHICS_API void ExecuteParticleOverdrawPass(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void ExecuteParticleReactivePass(RenderPassContext& ctx);
}
