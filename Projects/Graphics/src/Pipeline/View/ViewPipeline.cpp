/// @file    ViewPipeline.cpp
/// @brief   ビューの資源宣言と描画・ポスト処理パスの構成。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Pipeline/Capture/RenderPassCapture.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Pipeline/Culling/GpuHiZ.hpp>
#include <Graphics/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Pipeline/PipelineRequestSubmission.hpp>
#include <Graphics/Passes/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Passes/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Passes/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Passes/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Passes/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Passes/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Passes/Geometry/VelocityPass.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Passes/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Passes/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Passes/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Pipeline/Passes/RenderPassInjectionPoint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Logger/Logger.hpp>
#include "../../Passes/PostProcess/PostProcessGraphPasses.hpp"
#include "../../Renderer/Resources/Buffers/BufferStateReadScope.hpp"
#include "TaaDepthWitness.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>
#include <utility>

namespace fbzz::renderer {
namespace {

void AppendTaaFloat(std::vector<uint64_t>& witness, float value)
{
    witness.push_back(std::bit_cast<uint32_t>(value));
}

template<typename Tag>
void AppendTaaHandle(std::vector<uint64_t>& witness, ResourceHandle<Tag> handle)
{
    witness.push_back((static_cast<uint64_t>(handle.gen) << 32u) | handle.id);
}

bool AppendTaaWorld(std::vector<uint64_t>& witness, const math::Matrix4& matrix)
{
    for (const auto& row : matrix.m) {
        for (const float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
            AppendTaaFloat(witness, value);
        }
    }
    return true;
}

/// @note 葉の風を使わない標準頂点だけを静止扱いし、alpha clip は全定数と実テクスチャ内容版まで比較する。
/// @see Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl GBufferVS / PSMain; Assets/Shaders/Material/Surface/PBR.hlsl VSMain / PSMain.
bool AppendTaaDepthMaterial(std::vector<uint64_t>& witness, const RenderMaterial& material,
    ResourceManager& resources)
{
    const auto& contract = material.shaderCapabilities;
    const bool standardOpaque = contract.vertex == ShaderVertexContract::STANDARD_SURFACE
        && contract.HasOpaqueOutput();
    const bool standardClip = contract.vertex == ShaderVertexContract::STANDARD_SURFACE
        && contract.SupportsGBuffer() && material.capabilities.gbufferEquivalentShader;
    if (!material.valid || (!standardOpaque && !standardClip)) {
        return false;
    }
    float leafWindStrength;
    std::memcpy(&leafWindStrength, material.gbufferParams.data()+68, sizeof(leafWindStrength));
    // 同じ材質値でも風は時刻で位置を変えるため、静止した深度履歴の証明には使えない。
    /// @see Assets/Shaders/Rendering/LeafWind.hlsli FbzzLeafWind sampleTime.
    if (!std::isfinite(leafWindStrength) || leafWindStrength!=0.0f) {
        return false;
    }
    AppendTaaHandle(witness, material.shader);
    witness.push_back(static_cast<uint64_t>(contract.vertex));
    witness.push_back(static_cast<uint64_t>(contract.surface));
    witness.push_back(static_cast<uint64_t>(contract.opacity));
    witness.push_back(static_cast<uint64_t>(contract.variants));
    witness.push_back(static_cast<uint64_t>(contract.preview));
    witness.push_back(static_cast<uint64_t>(material.capabilities.blend));
    witness.push_back(material.capabilities.gbufferEquivalentShader);
    witness.push_back(material.capabilities.advancedLobe);
    witness.push_back(material.doubleSided);
    witness.push_back(static_cast<uint32_t>(material.renderQueue));
    witness.push_back(static_cast<uint32_t>(material.depthBias));
    AppendTaaFloat(witness, material.depthBiasSlope);
    const auto parameters = std::bit_cast<std::array<uint64_t, 12>>(material.gbufferParams);
    witness.insert(witness.end(), parameters.begin(), parameters.end());
    const auto& surface = material.surface;
    witness.push_back(surface.standardSurfaceSupported);
    witness.push_back(static_cast<uint64_t>(surface.issue));
    AppendTaaFloat(witness, surface.baseColor.x);
    AppendTaaFloat(witness, surface.baseColor.y);
    AppendTaaFloat(witness, surface.baseColor.z);
    AppendTaaFloat(witness, surface.baseColor.w);
    AppendTaaFloat(witness, surface.alphaCutoff);
    for (const float value : surface.uvTiling) {
        AppendTaaFloat(witness, value);
    }
    for (const float value : surface.uvOffset) {
        AppendTaaFloat(witness, value);
    }
    witness.push_back(surface.textureMask);
    for (const auto handle : material.textures) {
        AppendTaaHandle(witness, handle);
        if (!handle.IsValid()) { witness.push_back(0u); continue; }
        const auto* texture = resources.Get(handle);
        if (!texture) {
            return false;
        }
        const auto version = texture->GetContentVersion();
        if (version == 0) {
            return false;
        }
        witness.push_back(version);
    }
    return true;
}

}
namespace taa_depth_detail {
/// @note 不透明深度の入力だけを証明する。透明色の静止や新しい多層履歴の保証は含めない。
/// @see Docs/design/shader-capabilities.md
bool BuildDepthWitness(RenderPassContext& context, std::vector<uint64_t>& witness)
{
    witness.clear();
    const auto input = context.renderInputs;
    if (!input || input->sceneGeneration == 0 || input->snapshotSerial == 0) {
        return false;
    }

    // 通常のメッシュと別の手順で生成される形状・描画があれば、深度の再利用条件を証明できない。
    const bool hasProceduralGeometry = !input->View().terrains.empty() || !input->View().water.empty() || !input->View().fibers.empty()
        || !input->View().instances.empty();
    if (hasProceduralGeometry) {
        return false;
    }
    const bool hasAdditionalPasses = !input->View().customPost.empty() || !input->View().particles.empty()
        || !input->View().trails.empty() || !input->View().meshTrails.empty() || !input->View().decals.empty();
    if (hasAdditionalPasses) {
        return false;
    }

    // 描画結果に影響する管理世代とビュー設定を履歴の照合キーへ記録する。
    auto& resources = context.resources;
    const auto owner = resources.GetInstanceId();
    const ResourceEpoch epoch = resources.CurrentEpoch();
    const auto shaders = resources.GetShaderVersion();
    witness.push_back(owner);
    witness.push_back(epoch.GetGeneration());
    witness.push_back(shaders);
    witness.push_back(input->sceneGeneration);
    witness.push_back(context.cullingMask);
    witness.push_back(context.width);
    witness.push_back(context.height);
    witness.push_back(static_cast<uint64_t>(context.settings.viewMode));
    witness.push_back(static_cast<uint64_t>(context.settings.geometryDrawMode));
    witness.push_back(context.settings.gpuInstancing);
    witness.push_back(context.frustumCullingEnabled);
    witness.push_back(context.occlusionCullingEnabled);
    witness.push_back(context.cullDistanceSpherical);
    witness.push_back(context.hasLayerCullDistances);
    AppendTaaFloat(witness, context.cullingBoundsPadding);
    AppendTaaFloat(witness, context.cullMaxDistance);
    AppendTaaFloat(witness, context.smallObjectScreenHeight);
    for (const float distance : context.cullLayerDistances) {
        AppendTaaFloat(witness, distance);
    }
    const auto objects = input->Objects();
    witness.push_back(objects.size());
    witness.push_back(input->items.size());
    for (const auto& object : objects) {
        if (object.skinned || object.firstItem > input->items.size()
            || object.itemCount > input->items.size() - object.firstItem) {
            return false;
        }
        witness.push_back(object.sourceIndex);
        witness.push_back(object.sourceGeneration);
        witness.push_back(object.firstItem);
        witness.push_back(object.itemCount);
        witness.push_back(object.layer);
        witness.push_back(object.lodVisible);
        witness.push_back(object.colorEligible);
        witness.push_back(object.castShadows);
        AppendTaaFloat(witness, object.lodDither);
        AppendTaaFloat(witness, object.boundsCenter.x);
        AppendTaaFloat(witness, object.boundsCenter.y);
        AppendTaaFloat(witness, object.boundsCenter.z);
        AppendTaaFloat(witness, object.boundsRadius);
        AppendTaaFloat(witness, object.leafWindBoundsPadding);
        if (!std::isfinite(object.leafWindBoundsPadding) || object.leafWindBoundsPadding!=0.0f) {
            return false;
        }
        AppendTaaFloat(witness, object.sortPosition.x);
        AppendTaaFloat(witness, object.sortPosition.y);
        AppendTaaFloat(witness, object.sortPosition.z);
        if (!AppendTaaWorld(witness, object.world)) {
            return false;
        }
    }
    buffer_state_detail::BufferStateReadScope readScope(resources, context.renderer);
    for (const auto& item : input->items) {
        if (item.Geometry().objectIndex >= objects.size()) {
            return false;
        }
        witness.push_back(item.Geometry().objectIndex);
        witness.push_back(item.Geometry().materialSlot);
        witness.push_back(item.Geometry().sourceSubmesh);
        witness.push_back(item.visible);
        witness.push_back(item.slotVisible);
        witness.push_back(static_cast<uint64_t>(item.material.capabilities.blend));
        const bool transparent = item.material.capabilities.blend != BlendMode::OPAQUE_BLEND;
        if (transparent) {
            continue;
        }
        if (item.Geometry().deformedVertexBuffer.IsValid() || item.Geometry().preparedSkinning) {
            return false;
        }
        AppendTaaHandle(witness, item.Geometry().vertexBuffer);
        AppendTaaHandle(witness, item.Geometry().indexBuffer);
        witness.push_back(item.Geometry().vertexCount);
        witness.push_back(item.Geometry().indexCount);
        witness.push_back(item.Geometry().vertexStride);
        witness.push_back(item.Geometry().vertexPositionOffset);
        witness.push_back(item.Geometry().reliableOccluder);
        AppendTaaFloat(witness, item.Geometry().boundsCenter.x);
        AppendTaaFloat(witness, item.Geometry().boundsCenter.y);
        AppendTaaFloat(witness, item.Geometry().boundsCenter.z);
        AppendTaaFloat(witness, item.Geometry().boundsRadius);
        AppendTaaFloat(witness, item.Geometry().occluderRadius);
        const std::array<ResourceHandle<BufferTag>, 2> handles{item.Geometry().vertexBuffer, item.Geometry().indexBuffer};
        std::array<BufferResourceState, 2> states{};
        for (const auto handle : handles) {
            BufferResourceMetadata metadata;
            if (!resources.GetBufferMetadata(handle, metadata) || metadata.gpuWritable) {
                return false;
            }
        }
        // 一度の CPU drain 境界だけを再利用し、借用 IBuffer::Update を含む実版は各入力から読み直す。
        readScope.Read(handles, states);
        for (const auto& state : states) {
            if (!state.live || state.contentVersion == 0 || state.bindlessUavIndex != UINT32_MAX) {
                return false;
            }
            witness.push_back(state.sizeBytes);
            witness.push_back(state.stride);
            witness.push_back(state.contentVersion);
        }
        if (!AppendTaaDepthMaterial(witness, item.material, resources)) {
            return false;
        }
    }
    return input == context.renderInputs && owner == resources.GetInstanceId()
        && epoch.IsCurrent(resources) && shaders == resources.GetShaderVersion();
}

}
namespace {

constexpr std::array<std::string_view, 2> CUSTOM_POST_TARGETS{"CustomPostProcess0", "CustomPostProcess1"};

bool HasDisabledPassOverride(const RenderSettings& settings, std::string_view name)
{
    return std::any_of(settings.passOverrides.begin(), settings.passOverrides.end(),
        [&](const RenderPassOverride& entry) { return entry.name == name && !entry.enabled; });
}

void DeclareViewTarget(RenderPipeline& pipeline, ResourceManager& resources, std::string_view name,
    ResourceHandle<RenderTargetTag> handle, RenderGraph::ResourceDesc desc = {})
{
    // 実体を読み、解像度や MRT の面数を登録側で再計算しない。
    desc.kind = RenderGraph::ResourceKind::RenderTarget;
    if (const auto* target = resources.Get(handle)) {
        desc.width = target->GetWidth();
        desc.height = target->GetHeight();
        desc.colorCount = target->GetColorCount();
        desc.withDepth = resources.GetDepthTexture(handle).IsValid();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTarget(name, handle, desc);
}

void DeclareViewComputeTexture(RenderPipeline& pipeline, ResourceManager& resources, std::string_view name,
    ResourceHandle<TextureTag> handle)
{
    // CreateComputeTexture で生成する 2D UAV は RGBA16F。未確保でも論理名は残す。
    RenderGraph::ResourceDesc desc{.kind = RenderGraph::ResourceKind::Texture, .format = Format::RGBA16F};
    if (const auto* texture = resources.Get(handle)) {
        desc.width = texture->GetWidth();
        desc.height = texture->GetHeight();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTexture(name, handle, desc);
}

void DeclareGpuOcclusionResources(RenderPipeline& pipeline, const RenderPassContext& context, RenderViewResources& view)
{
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
    RenderGraph::ResourceDesc buffer{.stride = sizeof(float), .allowAliasing = false};
    pipeline.DeclareStructuredBuffer(OCCLUSION_HIZ, {}, buffer);
    buffer.stride = OCCLUSION_DRAW_ARGUMENT_STRIDE;
    pipeline.DeclareStructuredBuffer(OCCLUSION_DRAW_ARGUMENTS, {}, buffer);
}

bool DeclareTaaPhaseHistory(RenderPipeline& pipeline, const RenderPassContext& context)
{
    auto& resources = context.resources;
    const auto& handles = context.handles;
    if (!context.settings.IsTaaActive() || !resources.Get(handles.taaCycleCB)) {
        return false;
    }
    if (!std::all_of(std::begin(handles.taaRawHistory), std::end(handles.taaRawHistory),
            [&](auto target) { return resources.Get(target) != nullptr; })) {
        return false;
    }

    // 履歴は前フレームから供給され、グラフの一時資源と共有しない。
    for (uint32_t phase = 0; phase < std::size(handles.taaRawHistory); ++phase) {
        DeclareViewTarget(pipeline, resources, TaaRawHistoryName(phase), handles.taaRawHistory[phase],
            {.external = true, .transient = false});
    }
    return true;
}

bool DeclareRasterViewResources(RenderPipeline& pipeline, const RenderPassContext& context,
    RenderViewResources& view, const RenderSharedResources& shared, bool screenSpaceReady, bool upscaleActive)
{
    auto& resources = context.resources;
    // バックバッファを描画先にする場合はハンドルが無いので、出力ビューの寸法で申告する。
    DeclareViewTarget(pipeline, resources, resname::OUTPUT, context.outputRT,
        {.width = context.outputWidth, .height = context.outputHeight, .withDepth = true, .external = true, .transient = false});
    DeclareViewTarget(pipeline, resources, resname::SHADOW_MAP, shared.shadowMapRT.Handle(), {.transient = false});
    if (context.staticShadowCache.atlas.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::STATIC_SHADOW_MAP, context.staticShadowCache.atlas, {.transient = false});
    }
    DeclareViewTarget(pipeline, resources, resname::PUNCTUAL_SHADOW_MAP, shared.punctualShadowRT, {.transient = false});
    if (context.staticPunctualShadowCache.atlas.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::STATIC_PUNCTUAL_SHADOW_MAP, context.staticPunctualShadowCache.atlas, {.transient = false});
    }
    DeclareViewTarget(pipeline, resources, resname::LIGHT_COOKIE_ATLAS, shared.lightCookieRT, {.transient = false});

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

    DeclareViewComputeTexture(pipeline, resources, resname::BLOOM, view.bloomFull);
    DeclareViewComputeTexture(pipeline, resources, resname::SSR_RESULT, view.ssrResult);
    DeclareViewComputeTexture(pipeline, resources, resname::MOTION_BLUR_RESULT, view.motionBlurResult);
    DeclareViewComputeTexture(pipeline, resources, resname::VOLUMETRIC_RESULT, view.volumetricResult);
    DeclareViewComputeTexture(pipeline, resources, resname::VOLUMETRIC_RAW, view.volumetricRaw);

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
    pipeline.SetOutputs({resname::OUTPUT});
    return phaseHistoryRegistered;
}

template<typename Execute>
void AddCustomColorPass(RenderPipeline& pipeline, std::string_view name, std::string_view input,
    std::string_view output, bool readsObjectMask, bool readsVelocity, Execute&& execute)
{
    using Usage = RenderGraph::ResourceUsage;
    std::vector<RenderGraph::ResourceAccess> accesses;
    accesses.reserve(4u);
    accesses.push_back({std::string(input), Usage::Read});
    if (readsObjectMask) {
        accesses.push_back({std::string(resname::OBJECT_MASK), Usage::Read});
    }
    if (readsVelocity) {
        // 速度の生成より後に走る段だけが、更新済みかどうかを読める。
        accesses.push_back({BlackboardResourceName(bbkey::VELOCITY_WRITTEN.name), Usage::Read,
            RenderGraph::ResourceAccessPurpose::OPTIONAL_READ});
    }
    accesses.push_back({std::string(output), Usage::Write});
    pipeline.AddRawPass(name, std::move(accesses), std::forward<Execute>(execute));
}

void AddCustomHdrPasses(RenderPipeline& pipeline, RenderPassContext& context, std::string_view prefix,
    const std::vector<uint32_t>& indices)
{
    // オブジェクトマスクを使う段は、マスクの生成が終わってから HDR の効果を描く。
    for (size_t position = 0; position < indices.size(); ++position) {
        const auto name = std::string(prefix) + std::to_string(position);
        AddCustomColorPass(pipeline, name, resname::HDR, resname::HDR, context.objectMaskEnabled, false,
            [&context, effectIndex = indices[position]] { ExecuteCustomHdrPass(context, effectIndex); });
    }
}

struct CustomLdrEffect {
    std::string name; ///< 無効にした効果があっても変わらないパス上書き用の名前。
    uint32_t index; ///< ビューのカスタム効果リストと描画入力に共通する添字。
};

std::vector<CustomLdrEffect> CollectCustomLdrEffects(const RenderPassContext& context,
    const RenderViewResources& view, const std::vector<uint32_t>& indices)
{
    if (!view.customPostProcess[0].IsValid() || !view.customPostProcess[1].IsValid()) {
        return {};
    }

    std::vector<CustomLdrEffect> effects;
    effects.reserve(indices.size());
    for (size_t position = 0; position < indices.size(); ++position) {
        std::string name = "CustomPostProcess" + std::to_string(position);
        if (context.settings.IsPassEnabled(name)) {
            effects.push_back({std::move(name), indices[position]});
        }
    }
    return effects;
}

std::string_view AddCustomLdrPasses(RenderPipeline& pipeline, RenderPassContext& context,
    const std::vector<CustomLdrEffect>& effects, std::string_view current, std::string_view output, bool hasNextEffect)
{
    // 残った効果だけで中間ターゲットを交互に使う。末尾の効果はチェーン終端へ直接描く。
    constexpr uint32_t OUTPUT_SLOT = static_cast<uint32_t>(CUSTOM_POST_TARGETS.size());
    for (size_t position = 0; position < effects.size(); ++position) {
        const auto& effect = effects[position];
        const bool writesOutput = position + 1u == effects.size() && !hasNextEffect;
        const auto outputSlot = writesOutput ? OUTPUT_SLOT : static_cast<uint32_t>(position % CUSTOM_POST_TARGETS.size());
        const auto next = writesOutput ? output : CUSTOM_POST_TARGETS[outputSlot];
        AddCustomColorPass(pipeline, effect.name, current, next, context.objectMaskEnabled, true,
            [&context, effectIndex = effect.index, outputSlot] {
                ExecuteCustomPostProcessPass(context, effectIndex, outputSlot);
            });
        current = next;
    }
    return current;
}

/// @brief カスタムポストプロセスの PSO を、グラフの実行前に作らせる。
/// @note 各効果は lambda で登録される生のパスで IRenderPass::RequestPipelines を持たないので、準備段階のここで送る。
/// @note 描画先はビューが持つハンドルで決まり、グラフの実行前に分かる。
void RequestCustomPipelines(RenderPassContext& context, const RenderViewResources& view, const ViewPipelineOptions& options)
{
    std::vector<uint32_t> hdrEffects = options.customAfterOpaqueIndices;
    hdrEffects.insert(hdrEffects.end(), options.customSceneHdrIndices.begin(), options.customSceneHdrIndices.end());
    if (hdrEffects.empty() && options.customPostProcessIndices.empty()) {
        return;
    }
    PipelineRequestSink requests;
    RequestCustomPostProcessPipelines(requests, context, view.hdr, hdrEffects, options.customPostProcessIndices);
    SubmitPipelineRequests(context.renderer, context.resources, requests);
}

void AddPostProcessPasses(RenderPipeline& pipeline, RenderPassContext& context, RenderViewResources& view,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions,
    std::string_view output, bool phaseHistoryRegistered)
{
    const auto& settings = context.settings;
    const bool taaEnabled = settings.IsTaaActive();
    const bool motionBlurEnabled = settings.motionBlur.enabled;
    const bool velocityNeeded = view.velocity.IsValid() && settings.IsPassEnabled("Velocity")
        && (motionBlurEnabled || taaEnabled);
    if (velocityNeeded) {
        pipeline.AddPass<VelocityPass>();
    }
    if (motionBlurEnabled) {
        pipeline.AddPass<MotionBlurPass>(velocityNeeded);
    }
    // レンズフレアを足した HDR から Bloom を生成する。
    pipeline.AddPass<LensFlarePass>();
    pipeline.AddPass<BloomPass>();

    // 上書きで外れたパスを除いてから Composite の出力と中継先を決める。
    const auto customEffects = CollectCustomLdrEffects(context, view, options.customPostProcessIndices);
    const bool fxaaEnabled = settings.postProcess.fxaaEnabled && settings.IsPassEnabled("FXAA");
    const bool outlineEnabled = context.selectionOutlineEnabled && extensions.selectionOutline
        && settings.IsPassEnabled("SelectionOutline");
    const bool needsLdr = taaEnabled || !customEffects.empty() || outlineEnabled || fxaaEnabled;
    std::string_view current = needsLdr ? resname::LDR : output;
    pipeline.AddPass<CompositePass>(current);

    if (taaEnabled) {
        pipeline.AddPass<TaaPass>(view, velocityNeeded, phaseHistoryRegistered);
    }
    current = AddCustomLdrPasses(pipeline, context, customEffects, current, output, outlineEnabled || fxaaEnabled);
    if (outlineEnabled) {
        const std::string_view outlineOutput = fxaaEnabled ? resname::OUTLINE : output;
        pipeline.AddRawPass("SelectionOutline", {current, resname::SELECTION_MASK, resname::HDR}, {outlineOutput},
            extensions.selectionOutline);
        current = outlineOutput;
    }

    // TAA が最後なら、履歴に残した最新 LDR を等倍で終端へ届ける。
    if (fxaaEnabled) {
        pipeline.AddPass<PostProcessOutputPass>(current, output, PostProcessOutputPass::Filter::FXAA);
    } else if (current != output) {
        pipeline.AddPass<PostProcessOutputPass>(current, output, PostProcessOutputPass::Filter::COPY);
    }
}

void ResetPerBuildPassFlags(RenderPassContext& context)
{
    context.rayPathViewActive = false;
    context.ssrPassPlanned = false;
    context.hybridReflectionResolveActive = false;
}

void ClearWaterMediumInputs(RenderPassContext& context)
{
    auto& handles = context.handles;
    context.waterMediumPlanned = false;
    context.waterInterfacePlanned = false;
    handles.waterMediumTable = {};
    handles.waterMediumBodyCount = 0;
    handles.waterMediumTileResolution = 0;
    handles.waterMediumBodies.clear();
}

void ResetWaterAndTaaState(RenderPassContext& context, RenderViewResources& view)
{
    ClearWaterMediumInputs(context);
    context.waterMediumQualityLimited = false;
    context.handles.waterMediumAtlasRT = &view.waterMediumAtlasRT;
    context.handles.waterInterfaceRT = &view.waterInterfaceRT;
    context.handles.waterMediumDisabledOwnerKeys.clear();
    context.handles.waterMediumQualityLimitedOwnerKeys.clear();

    if (context.settings.IsTaaActive()) {
        return;
    }
    view.taa.Invalidate();
    view.taa.previousDepthInputs.clear();
    view.taa.currentDepthInputs.clear();
}

struct PreparedRayView {
    bool debugReady = false; ///< 診断表示のパスを登録できる状態か。
    bool pathReady = false; ///< パストレーシングを実行できる状態か。
};

PreparedRayView PrepareRayView(RenderPassContext& context, RenderViewResources& view,
    RenderSharedResources& shared)
{
    const auto scope = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::RayViewPreparation", "Rendering"));
    PreparedRayView prepared;
    prepared.debugReady = PrepareRayDebugView(context, view, shared);
    const bool reflectionReady = PrepareRayReflectionView(context, view, shared, view.renderPlan.rasterPlan);
    prepared.pathReady = PrepareRayPathView(context, view, shared);
    const auto& settings = context.settings;
    const auto& plan = PrepareViewRenderPlan(context.resources, context.renderer, settings, view, shared, context.handles,
        context.experimentalRayTracingEnabled);
    profiler::Profiler::EndScope(scope);

    // レイ反射が縮退した場合も、Deferred 表面で使える SSR と IBL は残す。
    context.rayReflectionPlanned = reflectionReady && plan.reflection.enabled;
    context.hybridReflectionResolveActive = context.experimentalRayTracingEnabled
        && settings.modeRequest.mode == RenderMode::HYBRID && plan.rasterPlan.UsesDeferredLighting()
        && !settings.IsUnlit() && !settings.IsWireframe() && !IsRayDebugView(settings.viewMode);
    if (!context.rayReflectionPlanned) {
        view.rayReflection.reconstruction.historyValid = false;
        view.rayReflection.reconstruction.prepared = false;
        context.rayReflectionReconstructionPrepared = false;
    }
    return prepared;
}

void ApplyWaterPassOverrides(RenderPassContext& context)
{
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
        auto& disabledOwners = context.handles.waterMediumDisabledOwnerKeys;
        for (const auto& body : context.handles.waterMediumBodies) {
            if (body.waterInputIndex >= water.size()) {
                continue;
            }
            const uint64_t owner = water[body.waterInputIndex].medium.stableOwnerKey;
            if (std::find(disabledOwners.begin(), disabledOwners.end(), owner) == disabledOwners.end()) {
                disabledOwners.push_back(owner);
            }
        }
    }
    ClearWaterMediumInputs(context);
}

bool IsSsrPlanned(const RenderPassContext& context, const RenderViewResources& view, const OpaqueRenderPlan& opaquePlan)
{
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

    const auto& handles = context.handles;
    auto& resources = context.resources;
    const bool readsReflection = context.hybridReflectionResolveActive
        ? settings.IsPassEnabled("ReflectionSourceLighting")
        : settings.IsPassEnabled("SSRResolve") && resources.Get(handles.ssrResolveShader) && resources.Get(handles.causticsPSO);
    return readsReflection && resources.Get(handles.ssrShader)
        && resources.Get(view.ssrResult) && resources.Get(view.gbuffer) && resources.Get(view.hdr);
}

void AddTransparentPasses(RenderPipeline& pipeline, RenderPassContext& context, RenderViewResources& view,
    const OpaqueRenderPlan& opaquePlan)
{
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

void AddSceneHdrPasses(RenderPipeline& pipeline, RenderPassContext& context,
    const std::vector<uint32_t>& customEffects, const ViewPipelineExtensions& extensions)
{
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

void AddPresentationPasses(RenderPipeline& pipeline, ResourceManager& resources, RenderViewResources& view,
    RenderSharedResources& shared, const ViewPipelineExtensions& extensions, std::string_view source, bool rayDebugReady)
{
    // 深度を使わない診断線はトーンマップ後の内部解像度へ描く。
    if (rayDebugReady) {
        BuildRayDebugPipeline(pipeline, view, shared, resources, source);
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
    RenderPassHandles& passHandles, ViewPipelineOptions& options)
{
    const profiler::ProfileScope profile(profiler::ProfilerMarker("RenderSystem::CustomPostProcessSetup", "Rendering"));
    passHandles.customPostProcessShaders.resize(effects.size());
    // 同じ段の効果は RenderGraph の登録順に実行されるため、設定内の順番を保つ。
    options.customPostProcessIndices.reserve(effects.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(effects.size()); ++i) {
        const auto& custom = effects[i];
        if (!custom.enabled) {
            continue;
        }
        // 材質経由のシェーダーとテクスチャは、パスの実行時に解決する。
        if (!custom.shaderPath.empty()) {
            passHandles.customPostProcessShaders[i] = resources.LoadShader(custom.shaderPath);
        }
        if (!passHandles.customPostProcessShaders[i].IsValid() && custom.materialPath.empty()) {
            continue;
        }
        switch (custom.stage) {
        case CustomPassStage::AfterOpaque: options.customAfterOpaqueIndices.push_back(i); break;
        case CustomPassStage::SceneHDR:    options.customSceneHdrIndices.push_back(i);    break;
        case CustomPassStage::PostProcess: options.customPostProcessIndices.push_back(i); break;
        }
    }
    // マスクの読み取りパスがない場合、RenderGraph はマスク生成を省く。
    {
        static size_t sAfterOpaque = SIZE_MAX;
        static size_t sSceneHdr    = SIZE_MAX;
        static size_t sPostProcess = SIZE_MAX;
        if (options.customAfterOpaqueIndices.size() != sAfterOpaque
            || options.customSceneHdrIndices.size() != sSceneHdr
            || options.customPostProcessIndices.size() != sPostProcess) {
            sAfterOpaque = options.customAfterOpaqueIndices.size();
            sSceneHdr    = options.customSceneHdrIndices.size();
            sPostProcess = options.customPostProcessIndices.size();
            std::string names;
            for (const auto& custom : effects) {
                names += custom.name;
                names += custom.enabled ? "(on) " : "(off) ";
            }
            FBZZ_LOG_INFO("CustomPass: afterOpaque=%zu sceneHdr=%zu postProcess=%zu / %s",
                          sAfterOpaque, sSceneHdr, sPostProcess,
                          names.empty() ? "(効果なし)" : names.c_str());
        }
    }
}

GpuProfilerViewMetadata PrepareViewGpuProfiling(RenderPassContext& context, RenderViewResources& view,
    uint32_t viewKey, uint64_t sceneGeneration)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::GpuProfilerSetup");
    auto& renderer = context.renderer;
    renderer.GpuProfCollect();
    view.pipeline.SetGpuProfilerHooks(
        [&renderer](std::string_view name) { renderer.GpuProfBeginPass(name.data()); },
        [&renderer](std::string_view name) { renderer.GpuProfEndPass(name.data()); });

    GpuProfilerViewMetadata metadata;
    metadata.applicationFrameSerial = context.resources.FrameStamp();
    metadata.viewId = viewKey;
    metadata.sceneGeneration = sceneGeneration;
    metadata.resourceEpoch = context.resources.CurrentEpoch().GetGeneration(); // 診断表示用の値。照合には使わない。
    metadata.outputId = context.outputRT.id;
    metadata.outputGeneration = context.outputRT.gen;
    metadata.width = view.width;
    metadata.height = view.height;
    return metadata;
}

void FinishViewPassCapture(RenderPassContext& context, const RenderViewResources& view, RenderPassCapture* capture)
{
    if (!capture) {
        return;
    }
    FBZZ_PROFILE_SCOPE("RenderSystem::CaptureFinish");
    capture->Finish(view.pipeline.LastReport(), context.renderer.GpuProfGetSnapshot(), view.pipeline.LastGpuProfilerView());
}

void BuildViewPipeline(RenderPipeline& pipeline, RenderPassContext& passCtx,
    RenderViewResources& viewTargets, RenderSharedResources& shared,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions)
{
    const profiler::ProfileScope buildPipelineScope(
        profiler::ProfilerMarker("RenderSystem::BuildPipeline", "Rendering"));
    pipeline.BeginBuild();
    ResetPerBuildPassFlags(passCtx);
    if (!viewTargets.renderPlan.IsValid()) {
        FBZZ_LOG_ERROR("ViewPipeline: 実行できない描画構成です");
        return;
    }
    ResetWaterAndTaaState(passCtx, viewTargets);
    const auto ray = PrepareRayView(passCtx, viewTargets, shared);
    const auto& plan = viewTargets.renderPlan;
    if (!plan.IsValid()) {
        return;
    }
    if (ray.pathReady && plan.effectiveMode == RenderMode::PATH_TRACING) {
        BuildRayPathViewPipeline(pipeline, passCtx, viewTargets, shared, extensions);
        return;
    }
    viewTargets.rayPath.history.Reset();
    PrepareWaterMediumResources(passCtx, viewTargets);
    ApplyWaterPassOverrides(passCtx);
    const auto& opaquePlan = plan.rasterPlan;
    passCtx.ssrPassPlanned = IsSsrPlanned(passCtx, viewTargets, opaquePlan);
    const auto& rs = passCtx.settings;
    // エディターが編集した «このパスは載せない / これを待つ» をこのフレームへ効かせる。
    pipeline.SetPassOverrides(rs.passOverrides);
    pipeline.SetSchedulePolicy(rs.schedulePolicy);
    const bool upscaleActive = viewTargets.needsUpscale && viewTargets.upscaleSrc.IsValid();
    const bool taaPhaseHistoryRegistered =
        DeclareRasterViewResources(pipeline, passCtx, viewTargets, shared, opaquePlan.HasScreenSpaceInputs(), upscaleActive);

    // IBL BRDF LUT 焼き付け。512x512 の積分テーブルはシーンにも設定にも依存しない定数なので、
    // 毎フレーム呼ぶが実処理は世代追跡で初回のみ走る。
    pipeline.AddPass<IBLBrdfBakePass>();

    if (extensions.begin) {
        extensions.begin();
    }

    BuildGeometryPreparation(pipeline, plan.clusteredLighting);
    BuildGeometryPipeline(pipeline, opaquePlan, [&]() {
        if (passCtx.rayReflectionPlanned) {
            BuildRayReflectionPipeline(pipeline, viewTargets, shared, passCtx);
        }
    }, passCtx.IsHybridSsrPlanned());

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
    pipeline.AddPass<ObjectMaskPass>();

    // AfterOpaque 段のユーザーシェーダー
    // 背景だけが描かれていて、デカール・トレイル・パーティクル・半透明はまだ乗っていない。
    // 画面を歪める効果をこの後 (SceneHDR) に置くと、既に描かれたパーティクルごと曲がって
    // «エフェクトだけ別の場所に居る» 絵になる。
    AddCustomHdrPasses(pipeline, passCtx, "CustomAfterOpaque", options.customAfterOpaqueIndices);

    AddTransparentPasses(pipeline, passCtx, viewTargets, opaquePlan);

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterTransparent);
    }
    AddSceneHdrPasses(pipeline, passCtx, options.customSceneHdrIndices, extensions);

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::BeforePostProcess);
    }
    const std::string_view chainOutRes = upscaleActive ? resname::UPSCALE_SRC : resname::OUTPUT;
    AddPostProcessPasses(pipeline, passCtx, viewTargets, options, extensions, chainOutRes, taaPhaseHistoryRegistered);

    RequestCustomPipelines(passCtx, viewTargets, options);

    AddPresentationPasses(pipeline, passCtx.resources, viewTargets, shared, extensions, chainOutRes, ray.debugReady);
}
}
