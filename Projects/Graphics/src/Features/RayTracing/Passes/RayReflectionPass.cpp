/// @file    RayReflectionPass.cpp
/// @brief   一段反射の型付き geometry・表面・GBuffer 入力を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionPass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <cstddef>

namespace fbzz::renderer {
static_assert(sizeof(Vertex) == 60 && offsetof(Vertex, position) == 0
    && offsetof(Vertex, normal) == 12 && offsetof(Vertex, color) == 44);

void RayReflectionPass::Setup(PassBuilder& builder, const RenderViewInputs& context) const
{
    using Purpose = RenderResourceAccessPurpose;
    builder.Read(resname::GBUFFER, Purpose::SHADER_READ)
           .WriteBlackboard(bbkey::RAY_REFLECTION_DISPATCHED)
           .WriteBlackboard(bbkey::RAY_REFLECTION_RESULT);
    if (context.IsScreenFirstReflectionPlanned()) {
        builder.Read(resname::SSR_RESULT, Purpose::SHADER_READ).ReadBlackboardIfWritten(bbkey::SSR_DISPATCH_RECORDED);
    }
    builder.Read(resname::RAY_REFLECTION_IRRADIANCE, Purpose::SHADER_READ);
    builder.Read(resname::RAY_REFLECTION_PREFILTER, Purpose::SHADER_READ);
    builder.Read(resname::RAY_REFLECTION_BRDF_LUT, Purpose::SHADER_READ);
    if (m_lighting.diffuseIndirectEnabled) {
        builder.Read(resname::RAY_REFLECTION_LIGHT_PROBE0, Purpose::SHADER_READ);
        builder.Read(resname::RAY_REFLECTION_LIGHT_PROBE1, Purpose::SHADER_READ);
        for (size_t slot = 0; slot < 2; ++slot) {
            if (context.handles.lightProbeVisibility[slot].IsValid()) {
                builder.Read(IndexedResourceName(resname::RAY_REFLECTION_PROBE_VISIBILITY_PREFIX, slot), Purpose::SHADER_READ);
            }
        }
    }
    if (m_lighting.emitterCount) {
        builder.Read(resname::RAY_REFLECTION_EMITTERS, Purpose::SHADER_READ);
    }
    if (m_lighting.deltaLightCount) {
        builder.Read(resname::RAY_REFLECTION_DELTA_LIGHTS, Purpose::SHADER_READ);
    }
    if (m_lighting.shapeCount) {
        builder.Read(resname::RAY_REFLECTION_SHAPES, Purpose::SHADER_READ);
    }
    if (m_lighting.environmentTableCount) {
        builder.Read(resname::RAY_REFLECTION_ENVIRONMENT, Purpose::SHADER_READ);
        builder.Read(resname::RAY_REFLECTION_ENVIRONMENT_TABLE, Purpose::SHADER_READ);
    }
    builder.Write(m_reconstruction ? resname::EXTERNAL_REFLECTION_RAW : resname::EXTERNAL_REFLECTION_RESULT, Purpose::UAV);
    if (m_reconstruction && m_halfRaw.IsValid()) {
        builder.Write(resname::RAY_REFLECTION_HALF_RAW, Purpose::UAV);
    }
    if (m_reconstruction) {
        builder.Write(resname::RAY_REFLECTION_SURFACE, Purpose::UAV);
    }
    if (m_scene.instanceCount) {
        builder.Read(resname::RAY_SCENE_TLAS, Purpose::TRACE_READ);
        builder.Read(resname::RAY_HIT_RECORDS, Purpose::SHADER_READ);
        builder.Read(resname::RAY_SURFACE_MATERIALS, Purpose::SHADER_READ);
        for (size_t i = 0; i < m_scene.readBuffers.size(); ++i) {
            builder.Read(IndexedResourceName(resname::RAY_READ_BUFFER_PREFIX, i), Purpose::SHADER_READ);
        }
        for (size_t i = 0; i < m_scene.readTextures.size(); ++i) {
            builder.Read(IndexedResourceName(resname::RAY_READ_TEXTURE_PREFIX, i), Purpose::SHADER_READ);
        }
    }
}

namespace {

/// 反射の定数を組み立てるための入力。
struct ReflectionConstantsInput {
    const RaySceneGpu& scene; ///< GPU 側のシーン。
    const RayReflectionLightingResources& lighting; ///< 反射用のライティング資源。
    bool incomplete = false; ///< シーンが不完全か。
    bool reconstruction = false; ///< 再構成資源を使うか。
    ResourceHandle<TextureTag> ssrResult; ///< 画面空間反射の結果。使わなければ無効なハンドル。
};

/// 反射の定数のうち、光源・環境テーブルに関する値を埋める。
void FillReflectionLightingConstants(RayReflectionConstants& constants, const RayReflectionLightingResources& lighting)
{
    constants.emitterCount = lighting.emitterCount;
    constants.deltaLightCount = lighting.deltaLightCount;
    constants.shapeCount = lighting.shapeCount;
    constants.environmentTableCount = lighting.environmentTableCount;
    constants.environmentFaceSize = lighting.environmentFaceSize;
    constants.environmentRotation = lighting.environmentRotation;
    constants.environmentIntensity = lighting.environmentIntensity;
    constants.environmentMode = lighting.constantEnvironmentKnown ? 1u : 0u;
    if (lighting.environmentTableCount) {
        constants.environmentMode = 2u;
    }
    constants.environmentRadiance[0] = lighting.constantEnvironmentRadiance.x;
    constants.environmentRadiance[1] = lighting.constantEnvironmentRadiance.y;
    constants.environmentRadiance[2] = lighting.constantEnvironmentRadiance.z;
}

/// 反射の定数を、カメラ・品質・ライティング・シーンから組み立てる。
/// @param[in] context 描画文脈。
/// @param[in] camera カメラの基底。
/// @param[in] input 定数を決めるシーン・ライティングなどの入力。
/// @return 組み立てた定数。画像バインドに依存する iblReady と半解像度の幅・高さは呼び出し側が埋める。
RayReflectionConstants MakeReflectionConstants(const RenderViewInputs& context, const RayDebugConstants& camera,
    const ReflectionConstantsInput& input)
{
    const auto& lighting = input.lighting;
    RayReflectionConstants constants{};
    const auto quality = IsHybridQualityValid(context.settings.hybridQuality)
        ? context.settings.hybridQuality : HybridQualitySettings{};
    constants.sampleCount = quality.reflectionSamples;
    constants.cameraPosition = camera.cameraPosition;
    constants.cameraRight = camera.cameraRight;
    constants.cameraUp = camera.cameraUp;
    constants.cameraForward = camera.cameraForward;
    constants.orthographic = camera.orthographic;
    constants.nearDistance = camera.nearDistance;
    constants.farDistance = camera.farDistance;
    constants.maxDistance = quality.maxTraceDistance > 0 ? quality.maxTraceDistance : camera.farDistance;
    constants.traceDistanceLimited = quality.maxTraceDistance > 0 ? 1u : 0u;
    constants.width = context.width;
    constants.height = context.height;
    constants.traceWidth = context.width;
    constants.traceHeight = context.height;
    constants.instanceCount = input.scene.instanceCount;
    constants.incomplete = input.incomplete;
    constants.frameIndex = static_cast<uint32_t>(context.frameStamp);
    constants.sceneLighting = lighting.sceneLighting;
    constants.diffuseIndirectEnabled = lighting.diffuseIndirectEnabled ? 1u : 0u;
    constants.reflectionResolveEnabled = context.externalReflectionResolvePlanned ? 1u : 0u;
    constants.reflectionSsrEnabled = context.resources.Get(input.ssrResult) ? 1u : 0u;
    constants.glassEnabled = lighting.glassEnabled ? 1u : 0u;
    constants.glassBoundaryLimit = constants.glassEnabled ? quality.glassBoundaryLimit : 0u;
    constants.hybridPolicyFlags = (input.scene.hybridCandidatePolicy ? 1u : 0u) | (quality.glassStochastic ? 2u : 0u);
    // カメラが変わった場合や正射影の画素別原点では、準備時の透視投影による証明を再利用できない。
    constants.cameraOriginProvenAir = constants.glassEnabled && !camera.orthographic
        && lighting.cameraOriginProvenAir
        && lighting.provenAirOrigin.x == camera.cameraPosition.x
        && lighting.provenAirOrigin.y == camera.cameraPosition.y
        && lighting.provenAirOrigin.z == camera.cameraPosition.z ? 1u : 0u;
    FillReflectionLightingConstants(constants, lighting);
    constants.writeMetadata = input.reconstruction ? 1u : 0u;
    constants.jitterNdcX = context.taaJitterNdcX;
    constants.jitterNdcY = context.taaJitterNdcY;
    const auto& light = context.Lighting().lightData;
    constants.lightDirection = {light.lightDir.x, light.lightDir.y, light.lightDir.z, context.Lighting().shadowStrength};
    constants.lightColorIntensity = {light.lightColor.x, light.lightColor.y, light.lightColor.z, light.lightIntensity};
    constants.ambientRadiance = {light.ambientColor.x, light.ambientColor.y, light.ambientColor.z, 0};
    return constants;
}

/// 半解像度の生反射テクスチャが使える形なら、出力へ結び付けてトレース解像度を半分にする。
void BindHalfRawOutput(PassResources& resources, const RenderViewInputs& context, ComputeCall& call,
    RayReflectionConstants& constants)
{
    const auto halfRawHandle = resources.Texture(resname::RAY_REFLECTION_HALF_RAW);
    const auto* halfRaw = context.resources.Get(halfRawHandle);
    if (halfRaw && halfRaw->GetWidth() == context.width / 2 + context.width % 2
        && halfRaw->GetHeight() == context.height / 2 + context.height % 2
        && halfRaw->GetBindlessIndex() != INVALID_BINDLESS_INDEX
        && halfRaw->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX) {
        call.uavOutputs[uav::RAY_REFLECTION_HALF] = halfRawHandle;
        constants.traceWidth = halfRaw->GetWidth();
        constants.traceHeight = halfRaw->GetHeight();
    }
}

/// GBuffer・SSR・IBL・ライトプローブ・光源表・環境の入力を呼び出しへ結び付ける。
void BindReflectionInputs(PassResources& resources, const RenderViewInputs& context,
    const RayReflectionLightingResources& lighting, ResourceHandle<TextureTag> ssrResult,
    RayReflectionConstants& constants, ComputeCall& call)
{
    const auto gbuffer = resources.Target(resname::GBUFFER);
    call.srvInputs[srv::GBUFFER0] = context.resources.RenderTargets().GetColorTexture(gbuffer, 0);
    call.srvInputs[srv::GBUFFER1] = context.resources.RenderTargets().GetColorTexture(gbuffer, 1);
    call.srvInputs[srv::DEPTH] = context.resources.RenderTargets().GetDepthTexture(gbuffer);
    if (constants.glassEnabled) {
        call.srvInputs[srv::GBUFFER_EMISSION] = context.resources.RenderTargets().GetColorTexture(gbuffer, 2);
    }
    if (constants.reflectionSsrEnabled) {
        call.srvInputs[srv::SCREEN_REFLECTION] = ssrResult;
    }
    call.srvInputs[srv::IBL_IRRADIANCE] = resources.Texture(resname::RAY_REFLECTION_IRRADIANCE);
    call.srvInputs[srv::IBL_PREFILTER] = resources.Texture(resname::RAY_REFLECTION_PREFILTER);
    call.srvInputs[srv::IBL_BRDF_LUT] = resources.Texture(resname::RAY_REFLECTION_BRDF_LUT);
    if (constants.diffuseIndirectEnabled) {
        call.srvInputs[srv::RAY_REFLECTION_PROBE] = resources.Texture(resname::RAY_REFLECTION_LIGHT_PROBE0);
        call.srvInputs[srv::RAY_REFLECTION_PROBE_OUTER] = resources.Texture(resname::RAY_REFLECTION_LIGHT_PROBE1);
        for (size_t slot = 0; slot < 2; ++slot) {
            if (const auto texture = resources.Texture(IndexedResourceName(resname::RAY_REFLECTION_PROBE_VISIBILITY_PREFIX, slot)); texture.IsValid()) {
                call.indirectReadTextures.push_back(texture);
            }
        }
    }
    if (lighting.emitterCount) {
        call.srvBuffers[srv::RAY_EMITTERS] = resources.StructuredBuffer(resname::RAY_REFLECTION_EMITTERS);
    }
    if (lighting.deltaLightCount) {
        call.srvBuffers[srv::RAY_REFLECTION_LIGHTS] = resources.StructuredBuffer(resname::RAY_REFLECTION_DELTA_LIGHTS);
    }
    if (lighting.shapeCount) {
        call.srvBuffers[srv::RAY_REFLECTION_SHAPES] = resources.StructuredBuffer(resname::RAY_REFLECTION_SHAPES);
    }
    if (lighting.environmentTableCount) {
        call.srvInputs[srv::RAY_REFLECTION_ENVIRONMENT] = resources.Texture(resname::RAY_REFLECTION_ENVIRONMENT);
        call.srvBuffers[srv::RAY_REFLECTION_ENV_TABLE] = resources.StructuredBuffer(resname::RAY_REFLECTION_ENVIRONMENT_TABLE);
    }
    constants.iblReady = call.constantBuffers[cb::ADVANCED_GRAPHICS].IsValid() && call.srvInputs[srv::IBL_IRRADIANCE].IsValid()
        && call.srvInputs[srv::IBL_PREFILTER].IsValid() && call.srvInputs[srv::IBL_BRDF_LUT].IsValid();
}

/// TLAS・ヒット表・材質表・読み取り資源を呼び出しへ結び付ける。
void BindReflectionScene(PassResources& resources, const RaySceneGpu& scene, ComputeCall& call)
{
    call.accelerationStructures[srv::RAY_SCENE] = resources.AccelerationStructure(resname::RAY_SCENE_TLAS);
    call.srvBuffers[srv::RAY_HIT_RECORDS] = resources.StructuredBuffer(resname::RAY_HIT_RECORDS);
    call.srvBuffers[srv::RAY_MATERIALS] = resources.StructuredBuffer(resname::RAY_SURFACE_MATERIALS);
    for (size_t i = 0; i < scene.readBuffers.size(); ++i) {
        call.indirectReadBuffers.push_back(resources.Buffer(IndexedResourceName(resname::RAY_READ_BUFFER_PREFIX, i)));
    }
    for (size_t i = 0; i < scene.readTextures.size(); ++i) {
        call.indirectReadTextures.push_back(resources.Texture(IndexedResourceName(resname::RAY_READ_TEXTURE_PREFIX, i)));
    }
}

} // namespace

void RayReflectionPass::Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&)
{
    resources.Blackboard(bbkey::RAY_REFLECTION_DISPATCHED) = false;
    if (m_reconstruction) {
        m_reconstruction->rawSucceeded = false;
        m_reconstruction->temporalSucceeded = false;
    }
    RayDebugConstants camera{};
    if (!MakeRayDebugCameraConstants(context.camera, camera)) {
        return;
    }
    const auto ssrResult = context.IsScreenFirstReflectionPlanned() && resources.Blackboard(bbkey::SSR_DISPATCH_RECORDED)
        ? resources.Texture(resname::SSR_RESULT) : ResourceHandle<TextureTag>{};
    auto constants = MakeReflectionConstants(context, camera,
        {m_scene, m_lighting, m_incomplete, m_reconstruction != nullptr, ssrResult});
    ComputeCall call;
    call.shader = m_shader;
    call.constantBuffers[cb::RAY_REFLECTION] = m_constants;
    call.constantBuffers[cb::ADVANCED_GRAPHICS] = context.handles.advancedGraphicsCB;
    call.uavOutputs[uav::RAY_RESULT] = resources.Texture(m_reconstruction ? resname::EXTERNAL_REFLECTION_RAW : resname::EXTERNAL_REFLECTION_RESULT);
    if (m_reconstruction && m_halfRaw.IsValid()) {
        BindHalfRawOutput(resources, context, call, constants);
    }
    resources.Blackboard(bbkey::RAY_REFLECTION_RESULT) = call.uavOutputs[uav::RAY_RESULT];
    if (m_reconstruction) {
        call.uavBuffers[StructuredUavIndex(uav::RAY_REFLECTION_METADATA)] = resources.StructuredBuffer(resname::RAY_REFLECTION_SURFACE);
    }
    BindReflectionInputs(resources, context, m_lighting, ssrResult, constants, call);
    context.resources.Update(m_constants, &constants, sizeof(constants));
    call.dispatchX = (context.width + 7) / 8;
    call.dispatchY = (context.height + 7) / 8;
    if (m_scene.instanceCount) {
        BindReflectionScene(resources, m_scene, call);
    }
    const auto gbuffer = resources.Target(resname::GBUFFER);
    if (!call.shader.IsValid() || !call.uavOutputs[uav::RAY_RESULT].IsValid() || !gbuffer.IsValid()
        || !call.srvInputs[srv::GBUFFER0].IsValid() || !call.srvInputs[srv::GBUFFER1].IsValid() || !call.srvInputs[srv::DEPTH].IsValid()
        || (constants.glassEnabled && !context.resources.Get(call.srvInputs[srv::GBUFFER_EMISSION]))) {
        return;
    }
    const bool dispatched = context.commands.TryDispatch(call, context.resources);
    resources.Blackboard(bbkey::RAY_REFLECTION_DISPATCHED) = dispatched;
    if (m_reconstruction) {
        m_reconstruction->rawSucceeded = dispatched;
        if (!dispatched) {
            m_reconstruction->historyValid = false;
        }
    }
}

}
