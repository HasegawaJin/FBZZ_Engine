/// @file    TerrainSelectionMask.cpp
/// @brief   選択中の地形を、選択アウトライン用のマスクへ描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {

void TerrainSelectionMaskSystem(RenderPassContext& ctx)
{
    if (!ctx.selectionOutlineEnabled) {
        return;
    }
    auto& h = ctx.handles;
    if (!h.selectionMaskShader.IsValid() || !h.selectionMaskPSO.IsValid()) {
        return;
    }

    if (!ctx.renderInputs) {
        return;
    }
    for (const auto& input : ctx.renderInputs->View().terrains) {
        if (!input.selected || input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        PerObjectCB objData{};
        objData.world             = world;
        objData.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        ctx.resources.Update(h.objectCB, &objData, sizeof(PerObjectCB));
        for (const auto& chunk : input.patches) {
            if (chunk.indexCountLOD[0] == 0) {
                continue;
            }
            renderer::DrawCall dc;
            dc.vertexBuffer       = chunk.vertexBuffer;
            dc.indexBuffer        = chunk.indexBufferLOD[0];
            dc.indexCount         = chunk.indexCountLOD[0];
            dc.shader             = h.selectionMaskShader;
            dc.pipelineState      = h.selectionMaskPSO;
            dc.constantBuffers[cb::CAMERA] = h.frameCB;
            dc.constantBuffers[cb::OBJECT] = h.objectCB;
            ctx.commands.Submit(dc, ctx.resources);
        }
    }
}

} // namespace fbzz::renderer
