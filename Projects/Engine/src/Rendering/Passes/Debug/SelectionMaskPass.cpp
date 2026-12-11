/// @file    SelectionMaskPass.cpp
/// @brief   選択対象を画面空間のマスクに描く。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include "SelectionPasses.hpp"
#include "../RenderViewExtensions.hpp"
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include "../Geometry/SceneGeometryPasses.hpp"
#include <Graphics/Features/Geometry/RenderSceneDraw.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <vector>

namespace fbzz::scene {

namespace {

renderer::DrawCall MakeParticleMaskDraw(const ParticleEmitter& emitter, const SelectionMaskPass::Inputs& in)
{
    renderer::DrawCall draw;
    draw.pipelineState = in.core.Owner<renderer::OutlineMaskResources>().selectionMaskPso;
    draw.constantBuffers[renderer::cb::CAMERA] = in.core.Owner<renderer::CommonRenderResources>().frameCB;
    draw.constantBuffers[renderer::kParticleConstantSlot] = emitter.runtime.renderCB;
    draw.textures[renderer::srv::ALBEDO] = emitter.runtime.texture;
    return draw;
}

/// @brief 選択された ParticleEmitter の現在形状を、テクスチャ Alpha 込みで Selection Mask へ描く。
/// @note GameObject の Bounds 矩形では炎・煙の透明部分まで囲まれ、シルエット輪郭にならない。
void DrawCpuParticleMask(const GameObject& go, const ParticleEmitter& emitter, const SelectionMaskPass::Inputs& in)
{
    const auto& outline = in.core.Owner<renderer::OutlineMaskResources>();
    const auto& particles = in.core.Owner<renderer::ParticleResources>();
    if (!emitter.settings.enabled || emitter.runtime.particles.empty()) {
        return;
    }

    if (!outline.selectionMaskParticleShader.IsValid() || !particles.particleIB.IsValid()) {
        return;
    }

    // 選択マスクは抽出前の粒子を読むため、ローカル空間の粒子だけワールドへ変換する。
    const bool localSpace = emitter.settings.simulationSpace == ParticleSimulationSpace::Local;
    const auto& transform = go.transform;
    const renderer::ParticleBillboardTransform localToWorld{
        transform.worldPosition, transform.worldRotation, transform.worldScale,
    };
    std::vector<renderer::ParticleVertex> vertices;
    const int quadCount = renderer::BuildParticleBillboards(emitter.runtime.particles, emitter.settings.trail,
        emitter.settings.trail.trailColorTint, vertices, localSpace ? &localToWorld : nullptr);
    if (quadCount == 0) {
        return;
    }

    // 同じフレームの別パスやエミッターには、同じプールから別々のバッファを貸し出す。
    const auto vertexBuffer = in.core.Resources().Lifetime().AcquireOwnedSystem<renderer::ParticleResources>().particleVertexPool.Acquire(
        in.core.Resources(), vertices.size(), static_cast<std::uint32_t>(sizeof(renderer::ParticleVertex)));
    if (!vertexBuffer.IsValid()) {
        return;
    }
    in.core.Resources().Update(vertexBuffer, vertices.data(),
                         static_cast<std::uint32_t>(vertices.size() * sizeof(renderer::ParticleVertex)));
    auto draw = MakeParticleMaskDraw(emitter, in);
    draw.vertexBuffer = vertexBuffer;
    draw.indexBuffer = particles.particleIB;
    draw.indexCount = static_cast<std::uint32_t>(quadCount * 6);
    draw.shader = outline.selectionMaskParticleShader;
    in.core.Commands().Submit(draw, in.core.Resources());
}

/// @note GPU 粒子は CPU 配列を持たないため StructuredBuffer を読む。
void DrawGpuParticleMask(const ParticleEmitter& emitter, const SelectionMaskPass::Inputs& in)
{
    const auto& outline = in.core.Owner<renderer::OutlineMaskResources>();
    if (!CanUseGpuSimulation(emitter.settings, &emitter.runtime.material) || !emitter.runtime.gpuParticleBuffer.IsValid()) {
        return;
    }

    if (!outline.selectionMaskParticleGpuShader.IsValid()) {
        return;
    }

    const int maximumParticles = (std::max)(emitter.settings.maxParticles, 0);
    if (maximumParticles == 0) {
        return;
    }
    auto draw = MakeParticleMaskDraw(emitter, in);
    draw.shader = outline.selectionMaskParticleGpuShader;
    draw.vertexCount = static_cast<std::uint32_t>(maximumParticles) * 6u;
    draw.vsBuffers[renderer::VertexBufferIndex(renderer::vsSlot::BUFFER0)] = emitter.runtime.gpuParticleBuffer;
    draw.vsBuffers[renderer::VertexBufferIndex(renderer::vsSlot::BUFFER1)] = emitter.runtime.gpuSortBuffer;
    in.core.Commands().Submit(draw, in.core.Resources());
}

void DrawSelectedParticleMasks(const GameObject& go, const ParticleEmitter& emitter, const SelectionMaskPass::Inputs& in)
{
    if (!emitter.settings.meshParticlePath.empty()) {
        return;
    }
    const bool maskResourcesReady = emitter.runtime.texture.IsValid() && emitter.runtime.renderCB.IsValid()
        && in.core.Owner<renderer::OutlineMaskResources>().selectionMaskPso.IsValid();
    if (!maskResourcesReady) {
        return;
    }
    DrawCpuParticleMask(go, emitter, in);
    DrawGpuParticleMask(emitter, in);
}

void DrawMeshMask(const renderer::RenderObject& object, const renderer::RenderInputs& input, const SelectionMaskPass::Inputs& in)
{
    if (!object.lodVisible || !fbzz::Layer::Contains(in.core.CullingMask(), object.layer)) {
        return;
    }
    const auto& outline = in.core.Owner<renderer::OutlineMaskResources>();
    const auto shader = object.skinned ? outline.selectionMaskSkinnedShader : outline.selectionMaskShader;
    if (!shader.IsValid()) {
        return;
    }

    // 同じ物体のサブメッシュは、シェーダーとオブジェクト・骨パレットの束縛を共有する。
    auto constants = renderer::ObjectConstants(object);
    constants.objectParams.x = 0.0f;
    in.core.Resources().Update(in.core.Owner<renderer::CommonRenderResources>().objectCB, &constants, sizeof(constants));
    renderer::DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = outline.selectionMaskPso;
    draw.constantBuffers[renderer::cb::CAMERA] = in.core.Owner<renderer::CommonRenderResources>().frameCB;
    draw.constantBuffers[renderer::cb::OBJECT] = in.core.Owner<renderer::CommonRenderResources>().objectCB;
    if (object.skinned && object.gpuBones.current.IsValid()) {
        draw.vsBuffers[renderer::VertexBufferIndex(renderer::vsSlot::BUFFER0)] = object.gpuBones.current;
    } else if (object.skinned) {
        draw.constantBuffers[renderer::cb::SKINNING] = object.skinningPalette;
    }

    for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
        const auto& item = input.items[index];
        if (!item.Geometry().vertexBuffer.IsValid() || !item.Geometry().indexBuffer.IsValid()) {
            continue;
        }
        if (object.skinned && !item.slotVisible) {
            continue;
        }
        draw.vertexBuffer = object.skinned ? item.Geometry().skinningVertexBuffer : item.Geometry().vertexBuffer;
        draw.indexBuffer = item.Geometry().indexBuffer;
        draw.indexCount = item.Geometry().indexCount;
        draw.vertexCount = item.Geometry().vertexCount;
        in.core.Commands().Submit(draw, in.core.Resources());
    }
}

void DrawSelectedMeshMasks(const renderer::RenderInputs& input, const SelectionMaskPass::Inputs& in)
{
    const auto objects = input.Objects();
    if (const auto selection = input.PublishedMeshSelection()) {
        for (uint32_t ordinal : *selection) {
            if (ordinal < objects.size()) {
                DrawMeshMask(objects[ordinal], input, in);
            }
        }
        return;
    }

    for (size_t ordinal = 0; ordinal < objects.size(); ++ordinal) {
        if (input.IsObjectSelected(ordinal)) {
            DrawMeshMask(objects[ordinal], input, in);
        }
    }
}

void DrawSceneObjectMask(GameObject& go, const SelectionMaskPass::Inputs& in)
{
    if (!go.activeInHierarchy() || !fbzz::Layer::Contains(in.core.CullingMask(), go.layer)) {
        return;
    }

    renderer::PerObjectCB objectData{};
    objectData.world = go.transform.GetWorldMatrix();
    objectData.worldInvTranspose = math::Matrix4::InverseTransposeAffine(objectData.world);
    in.core.Resources().Update(in.core.Owner<renderer::CommonRenderResources>().objectCB, &objectData, sizeof(objectData));

    if (const auto* particle = go.GetComponent<ParticleEmitter>()) {
        DrawSelectedParticleMasks(go, *particle, in);
    }
}

void DrawSelectedSceneMasks(const SelectionMaskPass::Inputs& in)
{
    const auto& selected = in.selection.selectedObjects;
    if (selected.empty()) {
        return;
    }

    // 選択 ID の整列に要する比較数の目安がシーン走査を上回る場合は、走査と選択集合の照合を使う。
    const auto sortDepth = std::bit_width(selected.size());
    if (selected.size() > in.view.scene.GameObjectCount() / sortDepth) {
        const RenderSelectionLookup selection(selected);
        for (auto& go : in.view.scene.GameObjects()) {
            if (selection.Contains(go.GetID())) {
                DrawSceneObjectMask(go, in);
            }
        }
        return;
    }

    // 少数の選択では選択 ID だけを並べ、Scene の順序と一つの ID につき一回の描画を保つ。
    std::vector<EntityID> selectedIds;
    selectedIds.reserve(selected.size());
    for (const auto id : selected) {
        selectedIds.push_back({id.index, id.generation});
    }
    in.view.scene.SortEntitiesBySceneOrder(selectedIds);
    const auto end = std::unique(selectedIds.begin(), selectedIds.end());
    for (auto id = selectedIds.begin(); id != end; ++id) {
        if (auto* go = in.view.scene.GetGameObject(*id)) {
            DrawSceneObjectMask(*go, in);
        }
    }
}

}

bool SelectionMaskPass::IsEnabled(const Plan& plan) const
{
    // 選択の輪郭を描くビューだけ走る。
    return plan.selection.selectionOutlineEnabled;
}

void SelectionMaskPass::Setup(renderer::PassBuilder& builder, const Plan& plan) const
{
    builder.Read(renderer::resname::HDR).Write(renderer::resname::SELECTION_MASK);
    if (plan.water.waterMediumPlanned) {
        builder.Read(renderer::resname::WATER_MEDIUM_ATLAS)
               .ReadBlackboardIfWritten(renderer::bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void SelectionMaskPass::Run(renderer::PassResources& res, const Inputs& in, renderer::RenderPassOutputs& out)
{
    const renderer::ViewCore& core = in.core;
    auto& r = core.Commands();
    r.SetRenderTarget(res.Target(renderer::resname::SELECTION_MASK), core.Resources());
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    const auto& renderInputs = core.PassInputs().renderInputs;
    assert(renderInputs && "RenderInputs must be extracted after skinning and before drawing");
    DrawSelectedMeshMasks(*renderInputs, in);
    DrawSelectedSceneMasks(in);

    const renderer::GeometryDrawParts parts{core, in.resources, in.environment, in.access, in.screenSpace};
    renderer::ExecuteInstanceSelection(parts, out);
    renderer::ExecuteFiberSelectionMask(parts, out);
    renderer::TerrainSelectionMaskSystem(core, in.selectionState);
    renderer::WaterSelectionMaskSystem(parts, in.water, in.ssr, out);
    render_view_detail::AppendUISelectionMaskIfEnabled(in.view, core, in.layout, in.selectionState, in.selection);

    r.SetRenderTarget(res.Target(renderer::resname::HDR), core.Resources());
}
}
