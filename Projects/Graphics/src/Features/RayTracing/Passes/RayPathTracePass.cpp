/// @file    RayPathTracePass.cpp
/// @brief   型付き Path 資源と RAW UAV 履歴の依存を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/Passes/RayPathTracePass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>

namespace fbzz::renderer {

bool MakeRayPathCameraConstants(const Camera& camera, RayPathTraceConstants& output)
{
    RayDebugConstants constants{};
    if (!MakeRayDebugCameraConstants(camera, constants)) {
        return false;
    }
    output.cameraPosition = constants.cameraPosition;
    output.cameraRight = constants.cameraRight;
    output.cameraUp = constants.cameraUp;
    output.cameraForward = constants.cameraForward;
    output.nearDistance = constants.nearDistance;
    output.farDistance = constants.farDistance;
    output.orthographic = constants.orthographic;
    return true;
}

void RayPathTracePass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    using Purpose = RenderResourceAccessPurpose;
    builder.WriteBlackboard(bbkey::RAY_PATH_DISPATCHED);
    if (m_state.gameProfile) {
        builder.Read(resname::GBUFFER, Purpose::SHADER_READ);
        builder.Write(resname::RAY_GAME_TRANSPORT, Purpose::UAV);
        builder.Write(resname::RAY_GAME_SURFACE, Purpose::UAV);
        if (m_state.gpu.instanceCount) {
            builder.Read(resname::RAY_GAME_MOTION_INSTANCES, Purpose::SHADER_READ);
        }
    } else {
        builder.ReadWrite(resname::RAY_PATH_HISTORY, Purpose::UAV);
        builder.Write(resname::RAY_PATH_IDS, Purpose::UAV);
    }
    for (const std::string_view name : {resname::RAY_PATH_RESULT, resname::RAY_PATH_SURFACE, resname::RAY_PATH_MATERIAL, resname::RAY_PATH_GEOMETRY}) {
        builder.Write(name, Purpose::UAV);
    }
    builder.Read(resname::RAY_PATH_ENVIRONMENT, Purpose::SHADER_READ);
    if (m_state.constantsData.emitterCount) {
        builder.Read(resname::RAY_PATH_EMITTERS, Purpose::SHADER_READ);
    }
    if (m_state.constantsData.deltaLightCount) {
        builder.Read(resname::RAY_PATH_DELTA_LIGHTS, Purpose::SHADER_READ);
    }
    if (m_state.constantsData.shapeLightCount) {
        builder.Read(resname::RAY_PATH_SHAPES, Purpose::SHADER_READ);
    }
    if (m_state.constantsData.environmentTableCount) {
        builder.Read(resname::RAY_PATH_ENVIRONMENT_TABLE, Purpose::SHADER_READ);
    }
    if (m_state.gpu.instanceCount) {
        builder.Read(resname::RAY_SCENE_TLAS, Purpose::TRACE_READ);
        builder.Read(resname::RAY_HIT_RECORDS, Purpose::SHADER_READ);
        builder.Read(resname::RAY_SURFACE_MATERIALS, Purpose::SHADER_READ);
        for (size_t i = 0; i < m_state.gpu.readBuffers.size(); ++i) {
            builder.Read(IndexedResourceName(resname::RAY_READ_BUFFER_PREFIX, i), Purpose::SHADER_READ);
        }
        for (size_t i = 0; i < m_state.gpu.readTextures.size(); ++i) {
            builder.Read(IndexedResourceName(resname::RAY_READ_TEXTURE_PREFIX, i), Purpose::SHADER_READ);
        }
    }
}

void RayPathTracePass::Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&)
{
    m_state.dispatchSucceeded = false;
    resources.Blackboard(bbkey::RAY_PATH_DISPATCHED) = false;
    auto constants = m_state.constantsData;
    if (!MakeRayPathCameraConstants(context.camera, constants)
        || constants.samplesPerDispatch == 0 || constants.samplesPerDispatch > 64
        || constants.sampleBase > UINT32_MAX - 1u - constants.samplesPerDispatch) {
        return;
    }
    constants.width = context.width;
    constants.height = context.height;
    constants.instanceCount = m_state.gpu.instanceCount;
    ComputeCall call;
    call.shader = m_shader;
    call.constantBuffers[cb::RAY_PATH_TRACE] = m_state.constants;
    call.uavOutputs[uav::RAY_RESULT] = resources.Texture(resname::RAY_PATH_RESULT);
    call.uavOutputs[uav::RAY_PATH_SURFACE] = resources.Texture(resname::RAY_PATH_SURFACE);
    call.uavOutputs[uav::RAY_PATH_MATERIAL] = resources.Texture(resname::RAY_PATH_MATERIAL);
    call.uavOutputs[uav::RAY_PATH_GEOMETRY] = resources.Texture(resname::RAY_PATH_GEOMETRY);
    if (m_state.gameProfile) {
        call.constantBuffers[cb::RAY_GAME_TRACE] = m_state.game.traceConstants;
        call.uavBuffers[StructuredUavIndex(uav::RAY_GAME_TRANSPORT)] = resources.StructuredBuffer(resname::RAY_GAME_TRANSPORT);
        call.uavBuffers[StructuredUavIndex(uav::RAY_GAME_SURFACE)] = resources.StructuredBuffer(resname::RAY_GAME_SURFACE);
        const auto target = resources.Target(resname::GBUFFER);
        call.srvInputs[srv::RAY_PATH_ALBEDO] = context.resources.RenderTargets().GetColorTexture(target, 0);
        call.srvInputs[srv::RAY_PATH_NORMAL] = context.resources.RenderTargets().GetColorTexture(target, 1);
        call.srvInputs[srv::RAY_PATH_DEPTH] = context.resources.RenderTargets().GetDepthTexture(target);
        call.srvInputs[srv::RAY_PATH_EMISSION] = context.resources.RenderTargets().GetColorTexture(target, 2);
        if (constants.instanceCount) {
            call.srvBuffers[srv::RAY_GAME_MOTION] = resources.StructuredBuffer(resname::RAY_GAME_MOTION_INSTANCES);
        }
        if (!context.resources.Get(call.constantBuffers[cb::RAY_GAME_TRACE])) {
            return;
        }
        for (const uint32_t slot : {srv::RAY_PATH_ALBEDO, srv::RAY_PATH_NORMAL, srv::RAY_PATH_DEPTH, srv::RAY_PATH_EMISSION}) {
            if (!context.resources.Get(call.srvInputs[slot])) {
                return;
            }
        }
        if (constants.instanceCount && !context.resources.Get(call.srvBuffers[srv::RAY_GAME_MOTION])) {
            return;
        }
        context.resources.Update(m_state.game.traceConstants, &m_state.game.traceData, sizeof(RayGameTraceConstants));
    } else {
        call.uavBuffers[StructuredUavIndex(uav::RAY_PATH_HISTORY)] = resources.StructuredBuffer(resname::RAY_PATH_HISTORY);
        call.uavBuffers[StructuredUavIndex(uav::RAY_PATH_IDS)] = resources.StructuredBuffer(resname::RAY_PATH_IDS);
    }
    call.srvInputs[srv::RAY_PATH_ENVIRONMENT] = resources.Texture(resname::RAY_PATH_ENVIRONMENT);
    if (constants.environmentMode == 2 && !context.resources.Get(call.srvInputs[srv::RAY_PATH_ENVIRONMENT])) {
        return;
    }
    if (constants.emitterCount) {
        call.srvBuffers[srv::RAY_EMITTERS] = resources.StructuredBuffer(resname::RAY_PATH_EMITTERS);
    }
    if (constants.deltaLightCount) {
        call.srvBuffers[srv::RAY_PATH_LIGHTS] = resources.StructuredBuffer(resname::RAY_PATH_DELTA_LIGHTS);
    }
    if (constants.shapeLightCount) {
        call.srvBuffers[srv::RAY_PATH_SHAPES] = resources.StructuredBuffer(resname::RAY_PATH_SHAPES);
    }
    if (constants.environmentTableCount) {
        call.srvBuffers[srv::RAY_PATH_ENV_TABLE] = resources.StructuredBuffer(resname::RAY_PATH_ENVIRONMENT_TABLE);
    }
    if ((constants.emitterCount && !context.resources.Get(call.srvBuffers[srv::RAY_EMITTERS]))
        || (constants.deltaLightCount && !context.resources.Get(call.srvBuffers[srv::RAY_PATH_LIGHTS]))
        || (constants.shapeLightCount && !context.resources.Get(call.srvBuffers[srv::RAY_PATH_SHAPES]))
        || (constants.environmentTableCount && !context.resources.Get(call.srvBuffers[srv::RAY_PATH_ENV_TABLE]))) {
        return;
    }
    if (constants.instanceCount) {
        call.accelerationStructures[srv::RAY_SCENE] = resources.AccelerationStructure(resname::RAY_SCENE_TLAS);
        call.srvBuffers[srv::RAY_HIT_RECORDS] = resources.StructuredBuffer(resname::RAY_HIT_RECORDS);
        call.srvBuffers[srv::RAY_MATERIALS] = resources.StructuredBuffer(resname::RAY_SURFACE_MATERIALS);
        for (size_t i = 0; i < m_state.gpu.readBuffers.size(); ++i) {
            call.indirectReadBuffers.push_back(resources.Buffer(IndexedResourceName(resname::RAY_READ_BUFFER_PREFIX, i)));
        }
        for (size_t i = 0; i < m_state.gpu.readTextures.size(); ++i) {
            call.indirectReadTextures.push_back(resources.Texture(IndexedResourceName(resname::RAY_READ_TEXTURE_PREFIX, i)));
        }
    }
    if (!context.width || !context.height || !context.resources.Get(m_shader)
        || !context.resources.Get(m_state.constants)) {
        return;
    }
    for (const uint32_t slot : {uav::RAY_RESULT, uav::RAY_PATH_SURFACE, uav::RAY_PATH_MATERIAL, uav::RAY_PATH_GEOMETRY}) {
        if (!context.resources.Get(call.uavOutputs[slot])) {
            return;
        }
    }
    for (const auto buffer : call.uavBuffers) {
        const auto* native = context.resources.Get(buffer);
        if (!native || native->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
            return;
        }
    }
    context.resources.Update(m_state.constants, &constants, sizeof(constants));
    call.dispatchX = (context.width + 7) / 8;
    call.dispatchY = (context.height + 7) / 8;
    context.commands.Dispatch(call, context.resources);
    if (m_state.gameProfile) {
        ++m_state.game.frameSampleIndex;
        m_state.dispatchSucceeded = true;
    } else {
        m_state.dispatchSucceeded = m_state.history.Commit(constants.samplesPerDispatch);
    }
    resources.Blackboard(bbkey::RAY_PATH_DISPATCHED) = m_state.dispatchSucceeded;
}

} // namespace fbzz::renderer
