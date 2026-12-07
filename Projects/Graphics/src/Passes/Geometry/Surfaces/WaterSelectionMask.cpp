/// @file    WaterSelectionMask.cpp
/// @brief   選択された水面を選択マスクへ描く (WaterSelectionMaskSystem)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include "WaterPatchDraw.hpp"
#include <Graphics/Passes/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
#include <algorithm>
namespace fbzz::renderer {
void WaterSelectionMaskSystem(RenderPassContext& ctx)
{
    // Selection consumes the same immutable publication for all water inputs, including across Submit callbacks.
    const auto sceneOwner = ctx.renderInputs;
    if (!ctx.selectionOutlineEnabled) {
        return;
    }
    auto& h = ctx.handles;
    if (!h.selectionMaskPSO.IsValid()) {
        return;
    }

    if (!sceneOwner) {
        return;
    }
    const auto& handles = GetWaterDrawResources(ctx.resources);
    if (!handles.selectionShader.IsValid() || !handles.selectionPSO.IsValid()) {
        return;
    }
    const WaterMediumBindings mediumBindings = WaterMediumBindings::Resolve(ctx);
    const bool mediumBindingsReady = mediumBindings.ready;
    const auto mediumAtlasTexture = mediumBindings.atlasTexture;
    handles.UpdateCamera(ctx);
    for (uint32_t inputIndex = 0u; inputIndex < sceneOwner->View().water.size(); ++inputIndex) {
        const auto& input = sceneOwner->View().water[inputIndex];
        if (WaterMediumViewState(ctx).IsOwnerDisabled(input.medium.stableOwnerKey)) {
            continue;
        }
        if (!input.selected || input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        const auto body = std::find_if(h.waterMediumBodies.begin(), h.waterMediumBodies.end(),
            [inputIndex](const auto& candidate) { return candidate.waterInputIndex == inputIndex; });
        const bool clipExclusions = mediumBindingsReady && !input.medium.exclusions.empty()
            && body != h.waterMediumBodies.end();
        if (!input.medium.exclusions.empty() && !clipExclusions) {
            continue;
        }
        const uint32_t bodyIndex = clipExclusions
            ? static_cast<uint32_t>(body - h.waterMediumBodies.begin()) : 0u;
        VisitWaterPatchDraws(input, ctx, false, true, [&](auto vertexBuffer, const WaterRasterIndices& indices, const WaterCB& cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw&) {
            auto selectionCB = cb;
            selectionCB.crestFoamParams.z = 0.0f;
            selectionCB.farOceanParams.w = clipExclusions ? static_cast<float>(bodyIndex + 1u) : 0.0f;
            ctx.resources.Update(handles.waterCB, &selectionCB, sizeof(selectionCB));
            renderer::DrawCall dc;
            dc.vertexBuffer       = vertexBuffer;
            indices.Apply(dc);
            dc.instanceBuffer     = instanceBuffer;
            dc.instanceCount      = instanceCount;
            dc.shader             = handles.selectionShader;
            dc.pipelineState      = handles.selectionPSO;
            dc.constantBuffers[cb::CAMERA] = handles.cameraCB;
            dc.constantBuffers[cb::WATER] = handles.waterCB;
            if (clipExclusions) {
                dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = h.waterMediumTable;
                dc.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
            }
            dc.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
            dc.textures[srv::VELOCITY_FIELD] = input.velocityField;
            ctx.renderer.Submit(dc, ctx.resources);
        });
    }
}
}
