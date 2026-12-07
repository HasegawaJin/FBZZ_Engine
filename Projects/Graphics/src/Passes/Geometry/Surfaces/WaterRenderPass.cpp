/// @file    WaterRenderPass.cpp
/// @brief   抽出済みの水面を HDR へ描くフォワード透過パス (WaterRenderPass)。屈折用コピー・描画順・本描画・波頭のしぶきを順に行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include "WaterPatchDraw.hpp"
#include "WaterSceneCapture.hpp"
#include "../GeometryPipelineRequests.hpp"
#include "../../../Renderer/Visibility/GpuCullDrawQueue.hpp"
#include <Graphics/Passes/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Passes/Geometry/ForwardShadingBindings.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Pipeline/Resources/Constants/WaterConstantsCB.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <vector>
namespace fbzz::renderer {
namespace {
/// @brief 描画するビュー内の水面のうち、少なくとも 1 つが視錐台に入るか。
/// @param[in] ctx 描画パスの文脈。カメラ・錐台カリング設定・無効化した水域を読む。
/// @param[in] scene このパスが固定した水面入力。
/// @note カリング錐台はジッター無しのまま。半ピクセルのために可視判定を揺らす意味がない。
bool IsAnyWaterVisibleInView(RenderPassContext& ctx, const RenderInputs& scene)
{
    const math::Frustum frustum = math::Frustum::FromViewProjection(ctx.camera.GetGpuViewProjection());
    for (const auto& input : scene.View().water) {
        if (WaterMediumViewState(ctx).IsOwnerDisabled(input.medium.stableOwnerKey)) {
            continue;
        }
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        auto low = input.aabbMin, high = input.aabbMax;
        math::Vector2 outerMin, outerMax;
        if (ResolveWaterHorizonRectangle(input, ctx.camera, outerMin, outerMax)) {
            low.x = outerMin.x; low.z = outerMin.y;
            high.x = outerMax.x; high.z = outerMax.y;
        }
        if (!ctx.frustumCullingEnabled
            || WaterPatchVisitor::IsAabbVisible(frustum, input.constants.worldMatrix, low, high, input.margin)) {
            return true;
        }
    }
    return false;
}

/// @brief 水面入力を描く順序。海に接続した川と、川の接続を受ける海を先に合成する。
/// @note 公開済みの水中媒質の順序と番号は変えず、描画の順序だけを入れ替える。
class WaterForwardDrawOrder {
public:
    /// @param[in] water 描く水面入力の並び。
    explicit WaterForwardDrawOrder(const std::vector<RenderWaterInput>& water)
        : m_receivingOceanIndex(static_cast<uint32_t>(water.size()))
        , m_inputCount(static_cast<uint32_t>(water.size()))
    {
        if (std::any_of(water.begin(), water.end(), [](const RenderWaterInput& entry) {
                return entry.horizonReceiverKey != 0;
            })) {
            m_connectedDrawOrder.reserve(water.size());
            for (uint32_t i = 0; i < water.size(); ++i) {
                if (water[i].farOceanEnabled) {
                    m_connectedDrawOrder.push_back(i);
                }
            }
            for (uint32_t i = 0; i < water.size(); ++i) {
                if (!water[i].farOceanEnabled) {
                    m_connectedDrawOrder.push_back(i);
                }
            }
        }
        if (std::any_of(water.begin(), water.end(), [](const RenderWaterInput& entry) {
                return entry.constants.riverHorizonCaps[0].z > 0.0f || entry.constants.riverHorizonCaps[1].z > 0.0f;
            })) {
            const auto ocean = std::find_if(water.begin(), water.end(),
                [](const RenderWaterInput& entry) { return entry.farOceanEnabled; });
            m_receivingOceanIndex = static_cast<uint32_t>(ocean - water.begin());
        }
    }

    /// @brief drawIndex 番目に描く水面入力の番号。
    [[nodiscard]] uint32_t InputIndexAt(uint32_t drawIndex) const
    {
        // Composite the receiving ocean first without changing the published medium order or indices.
        if (!m_connectedDrawOrder.empty()) {
            return m_connectedDrawOrder[drawIndex];
        }
        if (m_receivingOceanIndex < m_inputCount) {
            if (drawIndex == 0) {
                return m_receivingOceanIndex;
            }
            if (drawIndex <= m_receivingOceanIndex) {
                return drawIndex - 1;
            }
        }
        return drawIndex;
    }

    /// @brief 川の接続を受ける海の入力番号。無ければ水面入力数。
    [[nodiscard]] uint32_t ReceivingOceanIndex() const { return m_receivingOceanIndex; }

private:
    std::vector<uint32_t> m_connectedDrawOrder; ///< 海に接続した水面を先にした描画順。接続が無ければ空。
    uint32_t m_receivingOceanIndex = 0; ///< 川の接続を受ける海の入力番号。無ければ水面入力数。
    uint32_t m_inputCount = 0; ///< 水面入力数。
};

/// @brief 波頭のしぶき (WaterCrestSpray) を、水面の深度がすべて書かれたあとに owner ごとに描く。
/// @param[in,out] ctx 描画パスの文脈。
/// @param[in] scene このパスが固定した水面入力。
/// @param[in] handles 水面描画資源。
/// @param[in] owners しぶきを描く水面入力の番号。
/// @param[in] mediumBodyByWater 水面入力の番号から水中アトラスの水域番号への対応。無ければ 0xFFFFFFFF。
/// @param[in] lightCB ライト定数バッファ。
/// @param[in] mediumAtlasTexture 水中アトラスのテクスチャ。
/// @note すべての水面が深度を書いてから、透過のしぶきが深度を試験する。
/// @note 手続き的なインスタンス格子は WaterCrestSpray.hlsl と一致させる。
void DrawWaterCrestSpray(RenderPassContext& ctx, const RenderInputs& scene, const WaterDrawResources& handles,
    const std::vector<uint32_t>& owners, const std::vector<uint32_t>& mediumBodyByWater,
    ResourceHandle<ConstantBufferTag> lightCB, ResourceHandle<TextureTag> mediumAtlasTexture)
{
    constexpr uint32_t CREST_SPRAY_GRID_WIDTH = 21;
    ResourceManager& resources = ctx.resources;
    for (const uint32_t inputIndex : owners) {
        const auto& input = scene.View().water[inputIndex];
        const bool hasExclusions = !input.medium.exclusions.empty();
        auto constants = input.constants;
        constants.farOceanParams = {1.0f, 0.0f, input.farOceanRippleFadeDistance,
            hasExclusions ? static_cast<float>(mediumBodyByWater[inputIndex] + 1u) : 0.0f};
        resources.Update(handles.waterCB, &constants, sizeof(constants));
        DrawCall call;
        call.shader = handles.crestSprayShader;
        call.pipelineState = handles.crestSprayPSO;
        call.vertexCount = 3;
        call.instanceCount = CREST_SPRAY_GRID_WIDTH * CREST_SPRAY_GRID_WIDTH;
        call.layer = RenderLayer::TRANSPARENT_LAYER;
        call.constantBuffers[cb::CAMERA] = handles.cameraCB;
        call.constantBuffers[cb::WATER] = handles.waterCB;
        call.constantBuffers[cb::LIGHT] = lightCB;
        call.textures[srv::WATER_FOAM] = input.foam;
        if (hasExclusions) {
            call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
            call.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
        }
        SubmitCounted(ctx, call);
    }
}
}

/// @name IRenderPass

std::string_view WaterRenderPass::Name() const { return "WaterForward"; }

void WaterRenderPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // 平行光の影 (t9) に加え、BindForwardShadingResources が Spot/Point の影 (t28) と
    // Cookie (t31) を束縛する。申告しないと Shadow / LightCookie より先に走ってよいことになる。
    //
    // 屈折用のシーンカラー / 深度のコピーはこのパスの中で作って読み切る作業用で、
    // 他のパスからは見えない。元の HDR は下の ReadWrite で押さえてある。
    // SetAutoTarget は呼ばない。屈折用のコピーを作る間に束縛を 3 回切り替えるので、
    // 描き先は Execute の中で自分で張る。
    builder.ReadWrite(resname::HDR).Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}
void WaterRenderPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.renderInputs || ctx.renderInputs->View().water.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    const auto& handles = GetWaterDrawResources(resources);
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    const auto surfaceState = ctx.settings.IsWireframe() ? handles.wireframePSO : handles.waterPSO;
    WaterDrawResources::RequestSurfacePipeline(sink, ctx, handles.waterShader, surfaceState, hdr);
    for (const auto& input : ctx.renderInputs->View().water) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0 || !input.shader.IsValid()) {
            continue;
        }
        // 外観のシェーダーは、水面の頂点契約を満たすものだけが使われる。満たさなければ標準の水面シェーダーへ戻る。
        if (resources.Shaders().GetCapabilities(input.shader).SupportsWaterGeometry()) {
            WaterDrawResources::RequestSurfacePipeline(sink, ctx, input.shader, surfaceState, hdr);
        }
    }
    if (!ctx.settings.IsWireframe() && hdr.IsValid()) {
        RequestDrawPipeline(sink, handles.crestSprayShader, handles.crestSprayPSO, hdr);
    }
    // 屈折用のシーン色・深度のコピー先は、ビューが持つ作業 RT として Execute の中で初めて作られる。
    RequestDrawPipelineWithLayout(sink, handles.copyColorShader, ctx.handles.postprocPSO,
        PipelineTargetLayout::FromDesc(RenderTargetDesc{}));
    RequestDrawPipelineWithLayout(sink, handles.depthCopyShader, ctx.handles.defaultPSO,
        PipelineTargetLayout::FromDesc(CameraDepthTargetDesc(0)));
}

void WaterRenderPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // Pin before any resource callback so replacement of ctx.renderInputs cannot invalidate this pass's water references.
    const auto sceneOwner = ctx.renderInputs;
    renderer::IRenderer& renderer = ctx.renderer;
    renderer::ResourceManager& resources = ctx.resources;
    const renderer::RenderSettings* settings = &ctx.settings;
    const auto lightCB = ctx.handles.lightCB;
    const auto shadowDepthTexture = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    const auto shadowCB = ctx.handles.shadowCB;
    auto& handles = GetWaterDrawResources(resources);

    // 描画用の行列だけ TAA ジッターを乗せる。乗せないと水面だけ AA が効かず、
    // b0 経由で描く不透明物とサブピクセルずれた深度になって TAA の再投影が濁る。
    handles.UpdateCamera(ctx);

    if (!sceneOwner) {
        return;
    }
    if (!IsAnyWaterVisibleInView(ctx, *sceneOwner)) {
        return;
    }
    WaterSceneCapture sceneCapture;
    if (!sceneCapture.Capture(ctx, handles)) {
        return;
    }
    const auto sceneColor = sceneCapture.Color();
    const auto sceneDepth = sceneCapture.Depth();
    const WaterMediumBindings mediumBindings = WaterMediumBindings::Resolve(ctx);
    const bool mediumBindingsReady = mediumBindings.ready;
    const auto mediumAtlasTexture = mediumBindings.atlasTexture;
    std::vector<uint32_t> mediumBodyByWater(sceneOwner->View().water.size(), 0xFFFFFFFFu);
    if (mediumBindingsReady) {
        for (uint32_t bodyIndex = 0u; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
            const uint32_t inputIndex = ctx.handles.waterMediumBodies[bodyIndex].waterInputIndex;
            if (inputIndex < mediumBodyByWater.size()) {
                mediumBodyByWater[inputIndex] = bodyIndex;
            }
        }
    }

    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

    // しぶきの GameObject は UpdateWaterSplashes (WaterSystem) が作って消す。
    // 描画中にシーンを書き換えると、後続パスが握るエミッターがすり替わる。

    // 輪の寿命は WaterSystem が進める。ここで進めると SceneView と GameView で
    // 2 回進み、ビューを 2 つ開いた瞬間に波紋が倍速で消える。

    const bool crestSprayEnabled = !settings->IsWireframe() && handles.crestSprayShader.IsValid()
        && handles.crestSprayPSO.IsValid();
    std::vector<uint32_t> crestSprayOwners;
    const WaterForwardDrawOrder drawOrder(sceneOwner->View().water);
    const uint32_t receivingOceanIndex = drawOrder.ReceivingOceanIndex();
    bool receivingOceanDrawn = false;
    for (uint32_t drawIndex = 0u; drawIndex < sceneOwner->View().water.size(); ++drawIndex) {
        const uint32_t inputIndex = drawOrder.InputIndexAt(drawIndex);
        const auto& input = sceneOwner->View().water[inputIndex];
        if (WaterMediumViewState(ctx).IsOwnerDisabled(input.medium.stableOwnerKey)) {
            continue;
        }
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        resources.Update(handles.effectCB, &input.effects, sizeof(input.effects));
        if (!input.zoneMaterials.empty()) {
            std::array<WaterMaterialBlendTarget, 32> profiles{};
            std::copy(input.zoneMaterials.begin(), input.zoneMaterials.end(), profiles.begin());
            resources.Update(handles.zoneAppearanceCB, profiles.data(), sizeof(profiles));
        }
        const auto depthTex = sceneDepth;
        const auto colorTex = sceneColor.IsValid() ? sceneColor : handles.black;
        const auto rippleTex = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
        const auto requestedShader = input.shader.IsValid() ? input.shader : handles.waterShader;
        const bool acceptsAppearance = resources.Shaders().GetCapabilities(requestedShader).SupportsWaterGeometry();
        // CPU surface queries, selection and medium geometry cannot follow arbitrary project vertex code.
        const auto activeShader = acceptsAppearance ? requestedShader : handles.waterShader;
        if (!acceptsAppearance && input.shader.IsValid()) {
            const uint64_t key = (static_cast<uint64_t>(requestedShader.gen) << 32) | requestedShader.id;
            if (handles.rejectedGeometryWarnings.insert(key).second) {
                const auto* shader = resources.Get(requestedShader);
                FBZZ_LOG_WARN("Water shader '%s' requires water_surface_v1 + water_v1; using shared Water geometry and legacy appearance. Custom vertex displacement is not synchronized with CPU surface queries.",
                    shader ? shader->GetPath().c_str() : "<unavailable>");
            }
        }
        const bool standardWaterShader = acceptsAppearance
            || resources.Shaders().GetCapabilities(handles.waterShader).SupportsWaterGeometry();
        const uint32_t bodyIndex = mediumBodyByWater[inputIndex];
        const bool hasExclusions = !input.medium.exclusions.empty();
        const auto linkedRivers = mediumBindingsReady ? WaterMediumViewState(ctx).ResolveHorizonRiverMedia(input, *sceneOwner) : math::Vector4{};
        const bool bindOwnerMedium = mediumBindingsReady && bodyIndex != 0xFFFFFFFFu
            && (hasExclusions || input.horizonReceiverKey != 0
                || (input.farOceanEnabled && input.constants.opticalParams.x > 0.5f));
        if (hasExclusions && !bindOwnerMedium) {
            continue;
        }
        const bool crestSprayEligible = crestSprayEnabled && input.farOceanEnabled && input.constants.opticalParams.x > 0.5f
            && input.constants.crestFoamParams.z > 0.001f && input.constants.reflectParams.w > 0.1f
            && std::count_if(std::begin(input.constants.waveDir), std::end(input.constants.waveDir),
                [](const math::Vector4& wave) { return wave.w > 0.5f; }) >= 2
            && handles.IsDefaultAppearance(resources, requestedShader);
        bool drewHorizon = false;
        VisitWaterPatchDraws(input, ctx, true, standardWaterShader,
            [&](auto vertexBuffer, const WaterRasterIndices& indices, WaterCB cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw& gpu) {
            if (!receivingOceanDrawn) {
                cb.riverHorizonCaps[0] = {};
                cb.riverHorizonCaps[1] = {};
            }
            if (inputIndex == receivingOceanIndex) {
                receivingOceanDrawn = true;
            }
            drewHorizon |= cb.farOceanParams.x > 0.5f;
            cb.horizonLinkedRiverMedia = bindOwnerMedium ? linkedRivers : math::Vector4{};
            if (!ctx.handles.iblPrefilter.IsValid()) {
                cb.reflectParams.x = 0.0f;
            }
            // A negative owner ID exposes the camera's medium without enabling per-fragment exclusion tests.
            cb.farOceanParams.w = bindOwnerMedium
                ? (hasExclusions ? 1.0f : -1.0f) * static_cast<float>(bodyIndex + 1u) : 0.0f;
            resources.Update(handles.waterCB, &cb, sizeof(cb));
            renderer::DrawCall call;
            call.vertexBuffer = vertexBuffer;
            indices.Apply(call);
            call.shader       = activeShader;
            call.pipelineState = settings->IsWireframe() ? handles.wireframePSO : handles.waterPSO;
            call.instanceBuffer = instanceBuffer;
            call.instanceCount = instanceCount;
            call.layer        = renderer::RenderLayer::TRANSPARENT_LAYER;
            call.constantBuffers[cb::CAMERA] = handles.cameraCB;
            call.constantBuffers[cb::WATER] = handles.waterCB;
            call.constantBuffers[cb::MATERIAL] = acceptsAppearance && input.appearanceParameters.IsValid()
                ? input.appearanceParameters : handles.effectCB;
            call.constantBuffers[cb::LIGHT] = lightCB;
            call.constantBuffers[cb::SHADOW] = shadowCB;
            call.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
            if (!input.zoneMaterials.empty()) {
                call.constantBuffers[cb::WATER_ZONE_APPEARANCE] = handles.zoneAppearanceCB;
            }
            BindForwardShadingResources(call, ctx);
            if (bindOwnerMedium) {
                call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
                call.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
            }
            // Legacy register samplers may use t0/t1/t2/t7. All eight project slots remain available through bindless indices.
            if (acceptsAppearance) {
                for (const uint32_t slot : {srv::ALBEDO, srv::NORMAL, srv::METALLIC_ROUGH, srv::DEPTH}) {
                    call.textures[slot] = input.appearanceTextures[slot];
                }
            }
            call.textures[srv::WATER_FOAM]  = input.foam;
            // さざ波タイル (全水面で共有)
            call.textures[srv::WATER_DETAIL_NOISE]  = input.detailNoise;
            call.textures[srv::WATER_SCENE_DEPTH]  = depthTex;
            call.textures[srv::WATER_SCENE_COLOR]  = colorTex;
            call.textures[srv::WATER_RIPPLE]  = rippleTex;
            call.textures[srv::WATER_SHADOW]  = shadowDepthTexture;
            // TEX_IBL_PREFILTER: 空反射
            call.textures[srv::IBL_PREFILTER] = ctx.handles.iblPrefilter;
            // TEX_VELOCITY_FIELD: 焼いた速度場のアトラス。場が 1 枚も無くても **必ず束縛する**
            // — DX12 の null ディスクリプタは Texture2D 固定で、Texture3D を宣言した
            // スロットを空にすると次元が食い違う。
            call.textures[srv::VELOCITY_FIELD] = input.velocityField;
            if (gpu.indirect.indirectArguments.IsValid()) {
                const auto fallback = call;
                call.indirectArguments = gpu.indirect.indirectArguments;
                call.indirectArgumentOffset = gpu.indirect.indirectArgumentOffset;
                call.indirectCommandCount = gpu.indirect.candidateCount;
                call.indirectInstanceOffset = true;
                // The shared constants, compute and draw stay ordered with other transparent water groups.
                gpu_cull_detail::SubmitCullDraw(renderer, resources, gpu.compute, call, fallback);
                ++ctx.statsDrawCalls;
                ctx.statsVertexCount += DrawCallVertexCount(call);
                ctx.statsTriangleCount += static_cast<int>(static_cast<uint64_t>(indices.count / 3u) * gpu.visibleInstancesForStatistics);
            } else {
                SubmitCounted(ctx, call);
                if (instanceCount > 1u) {
                    ++ctx.statsInstancedBatches;
                    ctx.statsInstancedDrawsSaved += static_cast<int>(instanceCount) - 1;
                }
            }
        }, nullptr, 0, true, nullptr, standardWaterShader, activeShader == handles.waterShader);
        if (crestSprayEligible && drewHorizon) {
            crestSprayOwners.push_back(inputIndex);
        }
    }

    DrawWaterCrestSpray(ctx, *sceneOwner, handles, crestSprayOwners, mediumBodyByWater, lightCB, mediumAtlasTexture);
}

}
