/// @file    TerrainSelectionMask.cpp
/// @brief   選択中の地形を、選択アウトライン用のマスクへ描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

void TerrainSelectionMaskSystem(const ViewCore& core, const RenderSelectionState& selection)
{
    // 選択された地形を、選択マスク (エディターで選んだ物の輪郭を描くためのマスク画像) へ描く。選択の輪郭が有効なときだけ実行される。
    if (!selection.selectionOutlineEnabled) {
        return;
    }
    const auto& common = core.Owner<CommonRenderResources>();
    const auto& outline = core.Owner<OutlineMaskResources>();
    if (!outline.selectionMaskShader.IsValid() || !outline.selectionMaskPso.IsValid()) {
        return;
    }

    if (!core.PassInputs().renderInputs) {
        return;
    }
    // 選択されていて、現在のビューのレイヤーに入っている地形だけを描く。
    for (const auto& input : core.PassInputs().renderInputs->View().terrains) {
        if (!input.selected || input.layer >= 32 || (core.CullingMask() & (1u << input.layer)) == 0) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        // 地形のワールド行列と、法線用の逆転置行列を、オブジェクト定数として書き込む。
        PerObjectCB objData{};
        objData.world             = world;
        objData.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        core.Resources().Update(common.objectCB, &objData, sizeof(PerObjectCB));
        // 地形の区画ごとに、最も細かい LOD (LOD0) で描く。インデックスの無い区画は飛ばす。
        for (const auto& chunk : input.patches) {
            if (chunk.indexCountLOD[0] == 0) {
                continue;
            }
            renderer::DrawCall dc;
            dc.vertexBuffer       = chunk.vertexBuffer;
            dc.indexBuffer        = chunk.indexBufferLOD[0];
            dc.indexCount         = chunk.indexCountLOD[0];
            dc.shader             = outline.selectionMaskShader;
            dc.pipelineState      = outline.selectionMaskPso;
            dc.constantBuffers[cb::CAMERA] = common.frameCB;
            dc.constantBuffers[cb::OBJECT] = common.objectCB;
            core.Commands().Submit(dc, core.Resources());
        }
    }
}

} // namespace fbzz::renderer
