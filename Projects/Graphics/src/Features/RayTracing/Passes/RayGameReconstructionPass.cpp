/// @file    RayGameReconstructionPass.cpp
/// @brief   Game 再構成の表面・輸送・ping-pong 履歴依存を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/Passes/RayGameReconstructionPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>

namespace fbzz::renderer {

void RayGameReconstructionPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    using Purpose = RenderResourceAccessPurpose;
    builder.Read(resname::RAY_GAME_TRANSPORT, Purpose::SHADER_READ);
    builder.Read(resname::RAY_GAME_SURFACE, Purpose::SHADER_READ);
    if (m_spatial) {
        builder.Read(resname::RAY_GAME_HISTORY_NEXT, Purpose::SHADER_READ);
        builder.Write(resname::RAY_PATH_RESULT, Purpose::UAV);
    } else {
        builder.Read(resname::RAY_GAME_HISTORY_PREVIOUS, Purpose::SHADER_READ);
        builder.Write(resname::RAY_GAME_HISTORY_NEXT, Purpose::UAV);
    }
}

void RayGameReconstructionPass::Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&)
{
    auto& game = m_state.game;
    if (!m_state.dispatchSucceeded || !context.resources.Get(m_shader)
        || !context.resources.Get(game.reconstructionConstants)) {
        return;
    }
    if (m_spatial && !game.temporalSucceeded) {
        return;
    }
    auto constants = game.reconstructionData;
    constants.stage = m_spatial ? 1u : 0u;
    ComputeCall call;
    call.shader = m_shader;
    call.constantBuffers[cb::RAY_RECONSTRUCTION] = game.reconstructionConstants;
    if (m_spatial) {
        call.srvBuffers[srv::RAY_SPATIAL_HISTORY] = resources.StructuredBuffer(resname::RAY_GAME_HISTORY_NEXT);
        call.srvBuffers[srv::RAY_SPATIAL_FRAME] = resources.StructuredBuffer(resname::RAY_GAME_TRANSPORT);
        call.srvBuffers[srv::RAY_SPATIAL_SURFACE] = resources.StructuredBuffer(resname::RAY_GAME_SURFACE);
        call.uavOutputs[uav::RAY_RESULT] = resources.Texture(resname::RAY_PATH_RESULT);
    } else {
        call.srvBuffers[srv::RAY_RECON_FRAME] = resources.StructuredBuffer(resname::RAY_GAME_TRANSPORT);
        call.srvBuffers[srv::RAY_RECON_SURFACE] = resources.StructuredBuffer(resname::RAY_GAME_SURFACE);
        call.srvBuffers[srv::RAY_RECON_HISTORY] = resources.StructuredBuffer(resname::RAY_GAME_HISTORY_PREVIOUS);
        call.uavBuffers[StructuredUavIndex(uav::RAY_RECON_HISTORY)] = resources.StructuredBuffer(resname::RAY_GAME_HISTORY_NEXT);
    }
    for (const uint32_t slot : {m_spatial ? srv::RAY_SPATIAL_HISTORY : srv::RAY_RECON_FRAME,
                               m_spatial ? srv::RAY_SPATIAL_FRAME : srv::RAY_RECON_SURFACE,
                               m_spatial ? srv::RAY_SPATIAL_SURFACE : srv::RAY_RECON_HISTORY}) {
        if (!context.resources.Get(call.srvBuffers[slot])) {
            return;
        }
    }
    if (m_spatial ? !context.resources.Get(call.uavOutputs[uav::RAY_RESULT]) : !context.resources.Get(call.uavBuffers[StructuredUavIndex(uav::RAY_RECON_HISTORY)])) {
        return;
    }
    context.resources.Update(game.reconstructionConstants, &constants, sizeof(constants));
    call.dispatchX = (context.width + 7) / 8;
    call.dispatchY = (context.height + 7) / 8;
    context.commands.Dispatch(call, context.resources);
    if (!m_spatial) {
        game.temporalSucceeded = true;
    }
    if (m_spatial) {
        game.historyReadIndex ^= 1u;
        game.historyValid = true;
        game.reconstructed = true;
        game.previousCamera = context.camera;
        game.lastFrameStamp = context.frameStamp;
    }
}

} // namespace fbzz::renderer
