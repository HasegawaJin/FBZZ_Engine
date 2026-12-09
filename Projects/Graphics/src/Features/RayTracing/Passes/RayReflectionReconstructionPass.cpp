/// @file    RayReflectionReconstructionPass.cpp
/// @brief   反射の静止履歴・空間境界と成功時だけの出力公開を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionReconstructionPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>

namespace fbzz::renderer {
void RayReflectionReconstructionPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    using Purpose = RenderResourceAccessPurpose;
    builder.Read(resname::EXTERNAL_REFLECTION_RAW, Purpose::SHADER_READ);
    builder.ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED).WriteBlackboard(bbkey::RAY_REFLECTION_RESULT);
    builder.Read(resname::RAY_REFLECTION_SURFACE, Purpose::SHADER_READ);
    if (m_state.reconstruction.constantsData.resolutionDivisor == 2) {
        builder.Read(resname::RAY_REFLECTION_HALF_RAW, Purpose::SHADER_READ);
    }
    if (m_state.reconstruction.constantsData.hasGBuffer) {
        builder.Read(resname::GBUFFER, Purpose::SHADER_READ);
    }
    if (m_spatial) {
        builder.Read(resname::RAY_REFLECTION_HISTORY, Purpose::SHADER_READ);
        builder.Write(resname::EXTERNAL_REFLECTION_RESULT, Purpose::UAV);
    } else {
        builder.Read(resname::RAY_REFLECTION_SURFACE_PREVIOUS, Purpose::SHADER_READ);
        builder.Read(resname::RAY_REFLECTION_HISTORY_PREVIOUS, Purpose::SHADER_READ);
        builder.Write(resname::RAY_REFLECTION_HISTORY, Purpose::UAV);
    }
}

namespace {

/// 半解像度の生反射を入力へ結び付け、解像度・GBuffer・バインドレス添字が揃っているかを返す。
bool BindReconstructionHalfRaw(PassResources& resources, const RenderViewInputs& context,
    const RayReflectionReconstructionConstants& constants, ComputeCall& call)
{
    if (constants.resolutionDivisor != 2) {
        return true;
    }
    call.srvInputs[srv::REFLECTION_RAW_HALF] = resources.Texture(resname::RAY_REFLECTION_HALF_RAW);
    const auto* halfRaw = context.resources.Get(call.srvInputs[srv::REFLECTION_RAW_HALF]);
    return !(!halfRaw || !constants.hasGBuffer || constants.traceWidth != context.width / 2 + context.width % 2
        || constants.traceHeight != context.height / 2 + context.height % 2
        || halfRaw->GetWidth() != constants.traceWidth || halfRaw->GetHeight() != constants.traceHeight
        || halfRaw->GetBindlessIndex() == INVALID_BINDLESS_INDEX);
}

/// 現フレームの GBuffer (アルベド・法線) を入力へ結び付け、取れたかを返す。GBuffer を使わないなら true。
bool BindReconstructionGBuffer(PassResources& resources, const RenderViewInputs& context,
    const RayReflectionReconstructionConstants& constants, ComputeCall& call)
{
    if (!constants.hasGBuffer) {
        return true;
    }
    call.srvInputs[srv::REFLECTION_RECON_ALBEDO] = context.resources.RenderTargets().GetColorTexture(resources.Target(resname::GBUFFER), 0);
    call.srvInputs[srv::REFLECTION_RECON_NORMAL] = context.resources.RenderTargets().GetColorTexture(resources.Target(resname::GBUFFER), 1);
    return context.resources.Get(call.srvInputs[srv::REFLECTION_RECON_ALBEDO])
        && context.resources.Get(call.srvInputs[srv::REFLECTION_RECON_NORMAL]);
}

/// 結び付けた入力・出力が、段階 (時間・空間) に必要な分だけ生きているかを返す。
bool AreReconstructionBindingsValid(const RenderViewInputs& context, const ComputeCall& call, bool spatial,
    uint32_t surfaceSlot, uint32_t previousSlot)
{
    return context.resources.Get(call.srvInputs[srv::REFLECTION_RAW]) && context.resources.Get(call.srvBuffers[surfaceSlot])
        && context.resources.Get(call.srvBuffers[previousSlot])
        && (spatial ? context.resources.Get(call.uavOutputs[uav::RAY_RESULT])
            : context.resources.Get(call.uavBuffers[StructuredUavIndex(uav::REFLECTION_RECON_HISTORY)]) && context.resources.Get(call.srvBuffers[srv::REFLECTION_RECON_HISTORY]));
}

} // namespace

void RayReflectionReconstructionPass::Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&)
{
    auto& state = m_state.reconstruction;
    const auto reject = [&]() {
        state.historyValid = false;
        state.temporalSucceeded = false;
        resources.Blackboard(bbkey::RAY_REFLECTION_RESULT) = m_state.output;
    };
    if (!state.prepared || !state.rawSucceeded || !resources.Blackboard(bbkey::RAY_REFLECTION_DISPATCHED) || !context.resources.Get(m_shader) || !context.resources.Get(state.constants) || (m_spatial && !state.temporalSucceeded)) {
        reject();
        return;
    }
    auto constants = state.constantsData;
    if (constants.width != context.width || constants.height != context.height) {
        reject();
        return;
    }
    constants.stage = m_spatial ? 1u : 0u;
    ComputeCall call;
    call.shader = m_shader;
    call.constantBuffers[cb::RAY_REFLECTION_RECONSTRUCTION] = state.constants;
    call.srvInputs[srv::REFLECTION_RAW] = resources.Texture(resname::EXTERNAL_REFLECTION_RAW);
    if (!BindReconstructionHalfRaw(resources, context, constants, call)) {
        reject();
        return;
    }
    const auto surfaceSlot = m_spatial ? srv::REFLECTION_SPATIAL_HISTORY : srv::REFLECTION_RECON_SURFACE;
    const auto previousSlot = m_spatial ? srv::REFLECTION_SPATIAL_SURFACE : srv::REFLECTION_RECON_PREVIOUS_SURFACE;
    call.srvBuffers[surfaceSlot] = resources.StructuredBuffer(m_spatial ? resname::RAY_REFLECTION_HISTORY : resname::RAY_REFLECTION_SURFACE);
    call.srvBuffers[previousSlot] = resources.StructuredBuffer(m_spatial ? resname::RAY_REFLECTION_SURFACE : resname::RAY_REFLECTION_SURFACE_PREVIOUS);
    if (!BindReconstructionGBuffer(resources, context, constants, call)) {
        reject();
        return;
    }
    if (m_spatial) {
        call.uavOutputs[uav::RAY_RESULT] = resources.Texture(resname::EXTERNAL_REFLECTION_RESULT);
    } else {
        call.srvBuffers[srv::REFLECTION_RECON_HISTORY] = resources.StructuredBuffer(resname::RAY_REFLECTION_HISTORY_PREVIOUS);
        call.uavBuffers[StructuredUavIndex(uav::REFLECTION_RECON_HISTORY)] = resources.StructuredBuffer(resname::RAY_REFLECTION_HISTORY);
    }
    if (!AreReconstructionBindingsValid(context, call, m_spatial, surfaceSlot, previousSlot)) {
        reject();
        return;
    }
    // Distinct previous/current history resources prevent inter-pixel reprojection races; spatial reads only after backend UAV ordering.
    // Update supplies an immutable submission snapshot: stage1 cannot mutate stage0's in-flight constants.
    context.resources.Update(state.constants, &constants, sizeof(constants));
    call.dispatchX = (context.width + 7) / 8;
    call.dispatchY = (context.height + 7) / 8;
    if (!context.commands.TryDispatch(call, context.resources)) {
        reject();
        return;
    }
    if (!m_spatial) {
        state.temporalSucceeded = true;
    }
    else {
        resources.Blackboard(bbkey::RAY_REFLECTION_RESULT) = state.output;
        state.surfaceReadIndex ^= 1u;
        state.historyValid = true;
        state.lastFrameStamp = context.frameStamp;
        state.previousJitterX = constants.currentJitterX;
        state.previousJitterY = constants.currentJitterY;
        state.committedCamera = constants;
    }
}
} // namespace fbzz::renderer
