/// @file    WaterSelectionMask.cpp
/// @brief   選択された水面を選択マスクへ描く (WaterSelectionMaskSystem)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include "WaterPatchDraw.hpp"
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <algorithm>
namespace fbzz::renderer {
void WaterSelectionMaskSystem(const GeometryDrawParts& parts, const RenderWaterState& water, const SSRSettings& ssr, RenderPassOutputs& out)
{
    const ViewCore& core = parts.visibility.core;
    ResourceManager& resources = core.Resources();
    // 選択の描画は、水面すべてに対して同じ描画データを使う。提出のコールバックの間に差し替えられても壊れないよう、持ち主を手元で握っておく。
    // Selection consumes the same immutable publication for all water inputs, including across Submit callbacks.
    const auto sceneOwner = core.PassInputs().renderInputs;
    if (!core.Owner<OutlineMaskResources>().selectionMaskPso.IsValid()) {
        return;
    }

    if (!sceneOwner) {
        return;
    }
    const auto& handles = GetWaterDrawResources(resources);
    if (!handles.selectionShader.IsValid() || !handles.selectionPSO.IsValid()) {
        return;
    }
    // 水の媒質の資源を取り出す。切り取り領域を持つ水面を描くときに、媒質のアトラスを読んで切り取るため。
    const auto& medium = parts.view.waterMedium;
    const WaterMediumBindings mediumBindings = WaterMediumBindings::Resolve(core, parts.view, water, parts.access);
    const bool mediumBindingsReady = mediumBindings.ready;
    const auto mediumAtlasTexture = mediumBindings.atlasTexture;
    handles.UpdateCamera(parts.visibility, ssr.enabled);
    // 水面ごとに、選択されていて、現在のレイヤーに入っているものだけを描く。無効にされた水域は飛ばす。
    for (uint32_t inputIndex = 0u; inputIndex < sceneOwner->View().water.size(); ++inputIndex) {
        const auto& input = sceneOwner->View().water[inputIndex];
        if (WaterMediumViewState(core, parts.view).IsOwnerDisabled(input.medium.stableOwnerKey)) {
            continue;
        }
        if (!input.selected || input.layer >= 32 || (core.CullingMask() & (1u << input.layer)) == 0) {
            continue;
        }
        // この水面の水域の番号を探す。切り取りを持つのに、媒質の資源がそろっていない水面は、正しく描けないので、描かない。
        const auto body = std::find_if(medium.bodies.begin(), medium.bodies.end(),
            [inputIndex](const auto& candidate) { return candidate.waterInputIndex == inputIndex; });
        const bool clipExclusions = mediumBindingsReady && !input.medium.exclusions.empty()
            && body != medium.bodies.end();
        if (!input.medium.exclusions.empty() && !clipExclusions) {
            continue;
        }
        const uint32_t bodyIndex = clipExclusions
            ? static_cast<uint32_t>(body - medium.bodies.begin()) : 0u;
        // 水面のパッチごとの描画を受け取り、選択マスク用の定数に直して提出する。泡の設定は 0 にして、マスクに泡を出さない。
        VisitWaterPatchDraws(input, parts.visibility, out, {}, [&](auto vertexBuffer, const WaterRasterIndices& indices, const WaterCB& cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw&) {
            auto selectionCB = cb;
            selectionCB.crestFoamParams.z = 0.0f;
            selectionCB.farOceanParams.w = clipExclusions ? static_cast<float>(bodyIndex + 1u) : 0.0f;
            resources.Update(handles.waterCB, &selectionCB, sizeof(selectionCB));
            // 描画コールを組み立てる。切り取りがあるときだけ、媒質の表とアトラスも結び付ける。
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
                dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = medium.table;
                dc.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
            }
            dc.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
            dc.textures[srv::VELOCITY_FIELD] = input.velocityField;
            core.Commands().Submit(dc, resources);
        });
    }
}
}
