/// @file    StencilShadowVolume.cpp
/// @brief   静的頂点形式の遮蔽物から、点光源の Z-fail ステンシルを作る。
/// @author  Hasegawa Jin
/// @date    2026-11-29
#include "StencilShadowVolume.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Passes/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <limits>

namespace fbzz::renderer {
namespace {
constexpr uint32_t TRIANGLE_VERTICES = 3;
constexpr uint32_t PRISM_VERTICES = 24;

struct VolumeConstants {
    math::Matrix4 world; ///< 遮蔽物のローカル頂点からワールド座標への変換。
    math::Vector4 light; ///< xyz は点光源のワールド位置、w は照射半径 [m]。
    uint32_t stride; ///< 頂点バッファ内の 1 頂点の間隔 [byte]。
    uint32_t positionOffset; ///< 頂点先頭から位置までの距離 [byte]。
    uint32_t vertexCount; ///< このサブメッシュが読み取り可能な頂点数。
    uint32_t padding = 0; ///< 定数バッファの 16 バイト境界。
};
static_assert(sizeof(VolumeConstants) <= sizeof(PerObjectCB));

bool PrepareVolumeResources(ResourceManager& resources, ShadowResources& shadow)
{
    if (!resources.Get(shadow.stencilVolumeShader)) {
        shadow.stencilVolumeShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/StencilVolume.hlsl");
    }
    if (!resources.Get(shadow.stencilCountPso)) {
        shadow.stencilCountPso = resources.Pipelines().Create({
            .rasterizer = RasterizerMode::SOLID_NOCULL, .depth = DepthMode::DEPTH_READ,
            .stencil = StencilMode::COUNT_DEPTH_FAIL});
    }
    if (!resources.Get(shadow.stencilShadePso)) {
        shadow.stencilShadePso = resources.Pipelines().Create({
            .rasterizer = RasterizerMode::SOLID_NOCULL, .depth = DepthMode::DEPTH_OFF,
            .stencil = StencilMode::SHADE_NONZERO});
    }
    return resources.Get(shadow.stencilVolumeShader) && resources.Get(shadow.stencilCountPso)
        && resources.Get(shadow.stencilShadePso);
}

bool DrawCaster(RenderPassContext& context, const RenderObject& object, const RenderMeshItem& item,
    const ShadowResources& shadow)
{
    if (!item.visible || !item.slotVisible || item.material.capabilities.blend != BlendMode::OPAQUE_BLEND
        || item.material.partialCoverage) {
        return false;
    }
    const uint32_t triangles = item.Geometry().indexCount / TRIANGLE_VERTICES;
    if (triangles == 0 || triangles > (std::numeric_limits<uint32_t>::max)() / PRISM_VERTICES) {
        return false;
    }
    const auto* vertices = context.resources.Get(item.Geometry().vertexBuffer);
    const auto* indices = context.resources.Get(item.Geometry().indexBuffer);
    if (!vertices || !indices || vertices->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX
        || indices->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }

    // GPU へ元の三角形と現在姿勢を渡す。カメラの外にある物体も画面内へ影を落とす。
    const math::Vector4 light{context.Lighting().stencilLight.x, context.Lighting().stencilLight.y, context.Lighting().stencilLight.z, context.Lighting().stencilLightRange};
    const VolumeConstants constants{object.world, light, vertices->GetStride(),
        item.Geometry().vertexPositionOffset, item.Geometry().vertexCount};
    context.resources.Update(context.handles.objectCB, &constants, sizeof(constants));
    DrawCall draw;
    draw.shader = shadow.stencilVolumeShader;
    draw.pipelineState = shadow.stencilCountPso;
    draw.constantBuffers[cb::CAMERA] = context.handles.frameCB;
    draw.constantBuffers[cb::OBJECT] = context.handles.objectCB;
    draw.vsRawBuffers = {item.Geometry().vertexBuffer, item.Geometry().indexBuffer};
    draw.vertexCount = triangles * PRISM_VERTICES;
    context.renderer.Submit(draw, context.resources);
    return true;
}
}

void RequestStencilShadowVolumePipelines(PipelineRequestSink& sink, const RenderPassContext& context,
                                         ResourceHandle<ShaderTag> lightingShader)
{
    if (context.Lighting().stencilLight.w <= 0.0f || !context.renderInputs) {
        return;
    }
    const auto hdr = context.resourceRegistry.Target(resname::HDR);
    const auto* target = context.resources.Get(hdr);
    if (!target || !target->HasStencil()) {
        return;
    }
    auto& shadow = context.resources.Lifetime().AcquireOwnedSystem<ShadowResources>();
    if (!PrepareVolumeResources(context.resources, shadow)) {
        return;
    }
    PipelineRequest count;
    count.shader = shadow.stencilVolumeShader;
    count.pipelineState = shadow.stencilCountPso;
    count.target = hdr;
    sink.Add(count);
    PipelineRequest shade;
    shade.shader = lightingShader;
    shade.pipelineState = shadow.stencilShadePso;
    shade.target = hdr;
    sink.Add(shade);
}

bool DrawStencilShadowVolumes(RenderPassContext& context)
{
    const auto* target = context.resources.Get(context.Res().Target(resname::HDR));
    if (!context.renderInputs || !target || !target->HasStencil()) {
        return false;
    }
    auto& shadow = context.resources.Lifetime().AcquireOwnedSystem<ShadowResources>();
    if (!PrepareVolumeResources(context.resources, shadow)) {
        return false;
    }

    // 照射球と描画レイヤーで絞る。スキニングやインスタンス専用の頂点形式は対象外。
    const math::Vector3 light{context.Lighting().stencilLight.x, context.Lighting().stencilLight.y, context.Lighting().stencilLight.z};
    bool submitted = false;
    const auto objects = context.renderInputs->Objects();
    for (const auto& item : context.renderInputs->items) {
        if (item.Geometry().objectIndex >= objects.size()) {
            continue;
        }
        const auto& object = objects[item.Geometry().objectIndex];
        if (!object.castShadows || !object.colorEligible || object.skinned || !MatchesView(context, object)) {
            continue;
        }
        const float reach = context.Lighting().stencilLightRange + item.Geometry().boundsRadius;
        if (item.Geometry().boundsRadius > 0.0f && (item.Geometry().boundsCenter - light).LengthSq() > reach * reach) {
            continue;
        }
        if (DrawCaster(context, object, item, shadow)) {
            submitted = true;
        }
    }
    return submitted;
}
}
