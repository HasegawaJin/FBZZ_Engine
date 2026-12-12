/// @file    RayReflectionReconstructionPass.cpp
/// @brief   反射の静止履歴・空間境界と成功時だけの出力公開を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionReconstructionPass.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>

namespace fbzz::renderer {
void RayReflectionReconstructionPass::Setup(PassBuilder& builder) const
{
    using Purpose = PassBuilder::Purpose;
    builder.Read(resname::EXTERNAL_REFLECTION_RAW, Purpose::SHADER_READ);
    // 反射を記録したかを読み、再構成の成否で結果の置き場所を書き換える。
    builder.ReadWriteBlackboard(bbkey::EXTERNAL_REFLECTION_OUTCOME);
    builder.Read(resname::RAY_REFLECTION_SURFACE.Current(), Purpose::SHADER_READ);
    if (m_state.reconstruction.constantsData.resolutionDivisor == 2) {
        builder.Read(resname::RAY_REFLECTION_HALF_RAW, Purpose::SHADER_READ);
    }
    if (m_state.reconstruction.constantsData.hasGBuffer) {
        builder.Read(resname::GBUFFER, Purpose::SHADER_READ);
    }
    if (m_spatial) {
        builder.Read(resname::RAY_REFLECTION_HISTORY.Current(), Purpose::SHADER_READ);
        builder.Write(resname::EXTERNAL_REFLECTION_RESULT, Purpose::UAV);
    } else {
        builder.Read(resname::RAY_REFLECTION_SURFACE.Previous(), Purpose::SHADER_READ);
        builder.Read(resname::RAY_REFLECTION_HISTORY.Previous(), Purpose::SHADER_READ);
        builder.Write(resname::RAY_REFLECTION_HISTORY.Current(), Purpose::UAV);
    }
}

namespace {

/// 半解像度の生反射を入力へ結び付け、解像度・GBuffer・バインドレス添字が揃っているかを返す。
bool BindReconstructionHalfRaw(PassResources& resources, const RayReflectionReconstructionPass::Inputs& in,
    const RayReflectionReconstructionConstants& constants, ComputeCall& call)
{
    if (constants.resolutionDivisor != 2) {
        return true;
    }
    call.srvInputs[srv::REFLECTION_RAW_HALF] = resources.Texture(resname::RAY_REFLECTION_HALF_RAW);
    const auto* halfRaw = in.core.Resources().Get(call.srvInputs[srv::REFLECTION_RAW_HALF]);
    return !(!halfRaw || !constants.hasGBuffer || constants.traceWidth != in.layout.width / 2 + in.layout.width % 2
        || constants.traceHeight != in.layout.height / 2 + in.layout.height % 2
        || halfRaw->GetWidth() != constants.traceWidth || halfRaw->GetHeight() != constants.traceHeight
        || halfRaw->GetBindlessIndex() == INVALID_BINDLESS_INDEX);
}

/// 現フレームの GBuffer (アルベド・法線) を入力へ結び付け、取れたかを返す。GBuffer を使わないなら true。
bool BindReconstructionGBuffer(PassResources& resources, ResourceManager& gpu,
    const RayReflectionReconstructionConstants& constants, ComputeCall& call)
{
    if (!constants.hasGBuffer) {
        return true;
    }
    call.srvInputs[srv::REFLECTION_RECON_ALBEDO] = gpu.RenderTargets().GetColorTexture(resources.Target(resname::GBUFFER), 0);
    call.srvInputs[srv::REFLECTION_RECON_NORMAL] = gpu.RenderTargets().GetColorTexture(resources.Target(resname::GBUFFER), 1);
    return gpu.Get(call.srvInputs[srv::REFLECTION_RECON_ALBEDO]) && gpu.Get(call.srvInputs[srv::REFLECTION_RECON_NORMAL]);
}

/// 結び付けた入力・出力が、段階 (時間・空間) に必要な分だけ生きているかを返す。
bool AreReconstructionBindingsValid(ResourceManager& gpu, const ComputeCall& call, bool spatial,
    uint32_t surfaceSlot, uint32_t previousSlot)
{
    return gpu.Get(call.srvInputs[srv::REFLECTION_RAW]) && gpu.Get(call.srvBuffers[surfaceSlot])
        && gpu.Get(call.srvBuffers[previousSlot])
        && (spatial ? gpu.Get(call.uavOutputs[uav::RAY_RESULT])
            : gpu.Get(call.uavBuffers[StructuredUavIndex(uav::REFLECTION_RECON_HISTORY)]) && gpu.Get(call.srvBuffers[srv::REFLECTION_RECON_HISTORY]));
}

} // namespace

void RayReflectionReconstructionPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    auto& state = m_state.reconstruction;
    auto& gpu = in.core.Resources();
    auto& outcome = resources.Blackboard(bbkey::EXTERNAL_REFLECTION_OUTCOME);
    const bool reflectionRecorded = outcome != ExternalReflectionOutcome::NOT_RECORDED;
    // 再構成に失敗したら、記録済みの生の結果 (EXTERNAL_REFLECTION_RAW) を後段に読ませる。
    const auto reject = [&]() {
        state.historyValid = false;
        state.temporalSucceeded = false;
        if (reflectionRecorded) {
            outcome = ExternalReflectionOutcome::RAW;
        }
    };
    if (!state.prepared || !state.rawSucceeded || !reflectionRecorded || !gpu.Get(m_shader) || !gpu.Get(state.constants) || (m_spatial && !state.temporalSucceeded)) {
        reject();
        return;
    }
    auto constants = state.constantsData;
    if (constants.width != in.layout.width || constants.height != in.layout.height) {
        reject();
        return;
    }
    constants.stage = m_spatial ? 1u : 0u;
    ComputeCall call;
    call.shader = m_shader;
    call.constantBuffers[cb::RAY_REFLECTION_RECONSTRUCTION] = state.constants;
    call.srvInputs[srv::REFLECTION_RAW] = resources.Texture(resname::EXTERNAL_REFLECTION_RAW);
    if (!BindReconstructionHalfRaw(resources, in, constants, call)) {
        reject();
        return;
    }
    const auto surfaceSlot = m_spatial ? srv::REFLECTION_SPATIAL_HISTORY : srv::REFLECTION_RECON_SURFACE;
    const auto previousSlot = m_spatial ? srv::REFLECTION_SPATIAL_SURFACE : srv::REFLECTION_RECON_PREVIOUS_SURFACE;
    call.srvBuffers[surfaceSlot] = resources.StructuredBuffer(m_spatial ? resname::RAY_REFLECTION_HISTORY.Current() : resname::RAY_REFLECTION_SURFACE.Current());
    call.srvBuffers[previousSlot] = resources.StructuredBuffer(m_spatial ? resname::RAY_REFLECTION_SURFACE.Current() : resname::RAY_REFLECTION_SURFACE.Previous());
    if (!BindReconstructionGBuffer(resources, gpu, constants, call)) {
        reject();
        return;
    }
    if (m_spatial) {
        call.uavOutputs[uav::RAY_RESULT] = resources.Texture(resname::EXTERNAL_REFLECTION_RESULT);
    } else {
        call.srvBuffers[srv::REFLECTION_RECON_HISTORY] = resources.StructuredBuffer(resname::RAY_REFLECTION_HISTORY.Previous());
        call.uavBuffers[StructuredUavIndex(uav::REFLECTION_RECON_HISTORY)] = resources.StructuredBuffer(resname::RAY_REFLECTION_HISTORY.Current());
    }
    if (!AreReconstructionBindingsValid(gpu, call, m_spatial, surfaceSlot, previousSlot)) {
        reject();
        return;
    }
    // Distinct previous/current history resources prevent inter-pixel reprojection races; spatial reads only after backend UAV ordering.
    // Update supplies an immutable submission snapshot: stage1 cannot mutate stage0's in-flight constants.
    gpu.Update(state.constants, &constants, sizeof(constants));
    call.dispatchX = (in.layout.width + 7) / 8;
    call.dispatchY = (in.layout.height + 7) / 8;
    if (!in.core.Commands().TryDispatch(call, gpu)) {
        reject();
        return;
    }
    if (!m_spatial) {
        state.temporalSucceeded = true;
    }
    else {
        outcome = ExternalReflectionOutcome::RESULT;
        state.surfaceReadIndex ^= 1u;
        state.historyValid = true;
        state.lastFrameStamp = in.passInputs.frameStamp;
        state.previousJitterX = constants.currentJitterX;
        state.previousJitterY = constants.currentJitterY;
        state.committedCamera = constants;
    }
}

FBZZ_DEFINE_PASS_WITH(RayReflectionReconstructionPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
