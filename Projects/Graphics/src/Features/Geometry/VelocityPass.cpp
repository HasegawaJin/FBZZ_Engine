/// @file    VelocityPass.cpp
/// @brief   不透明ジオメトリのモーションベクターを専用 RT へ描く
/// @author  Hasegawa Jin
/// @date    2026-08-25
/// @note Forward / Deferred で共通の専用 RT を使い、物体とカメラの移動を同じ UV 差分で渡す。

#include <Graphics/Features/Geometry/VelocityResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "RenderScenePassHelpers.hpp"
#include "GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>

#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#include <cstddef>
#include <cstdint>

namespace fbzz::renderer {

namespace {

/// @note Velocity.hlsl / VelocitySkinned.hlsl の b1。ObjectConstants と同じ大きさで、
/// @note 2 枠目の意味だけが worldInvTranspose から prevWorld へ変わる。
/// @note b1 の末尾に前パスの値を残さないよう、PerObjectCB と同じサイズで更新する。
struct VelocityObjectCB {
    math::Matrix4 world;  ///< 今フレームのワールド行列。
    math::Matrix4 prevWorld;  ///< 前フレームのワールド行列。
    math::Vector4 objectParams;  ///< オブジェクトごとの追加パラメーター。
};
static_assert(sizeof(VelocityObjectCB) == sizeof(PerObjectCB),
              "VelocityObjectCB must fit the ObjectConstants (b1) slot");

bool SameMatrix(const math::Matrix4& a, const math::Matrix4& b)
{
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            if (a.m[row][col] != b.m[row][col]) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

void ExecuteVelocityPass(RenderPassContext& ctx)
{
    auto& renderer  = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    ctx.Res().Blackboard(bbkey::VELOCITY_WRITTEN) = false;
    if (!resources.Get(ctx.Res().Target(resname::VELOCITY)) || !resources.Get(h.velocityShader)) {
        return;
    }

    renderer.SetRenderTarget(ctx.Res().Target(resname::VELOCITY), resources);
    // B チャンネルが 0 の画素は「Velocity パスが触っていない」= 空・未描画。
    // TAA / MotionBlur はそこだけ従来の深度再投影へ落ちる。
    renderer.Clear(math::Vector4{ 0.0f, 0.0f, 0.0f, 0.0f });
    ctx.Res().Blackboard(bbkey::VELOCITY_WRITTEN) = true;

    // 被覆は本描画と同じジッター。速度の UV 差分は各 shader がジッターを除いて書く。
    const PerFrameCB frameData = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(h.frameCB, &frameData, sizeof(PerFrameCB));

    const auto opaquePSO =
        GetOrCreateMaterialPSO(resources, renderer::BlendMode::OPAQUE_BLEND, false);
    const auto sceneDepth = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));

    // 本描画パスと同じ物体をもう一度判定するので、カリング統計はパスを抜けるときに打ち消す。
    const CullStatsRollback rollback(ctx);

    // 速度を描くのは «動いた物体» だけなので、束ねられるのは同じメッシュが揃って動いて
    // いるとき (回る歯車・同じ動きの群れ) に限られる。
    /// @see Docs/design/gpu-instancing.md
    InstanceBatcher batcher(ctx, h.velocityShader,
                            ctx.settings.gpuInstancing
                                ? h.velocityInstancedShader
                                : renderer::ResourceHandle<renderer::ShaderTag>{},
                            false);

    const auto& input = SceneInput(ctx);
    for (const auto& object : input.Objects()) {
        if (object.skinned || !MatchesView(ctx, object) || !IsRenderObjectVisible(ctx, object)) {
            continue;
        }
        if (SameMatrix(object.world, object.previousWorld)) {
            continue;
        }
        PerObjectCB constants{};
        constants.world = object.world;
        constants.worldInvTranspose = object.previousWorld;
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!item.visible || !item.slotVisible || !item.Geometry().vertexBuffer.IsValid() || !item.Geometry().indexBuffer.IsValid()
                || !IsOpaqueBlend(item.material.capabilities.blend)) {
                continue;
            }
            renderer::DrawCall dc;
            dc.vertexBuffer = item.Geometry().vertexBuffer;
            dc.indexBuffer = item.Geometry().indexBuffer;
            dc.indexCount = item.Geometry().indexCount;
            dc.vertexCount = item.Geometry().vertexCount;
            dc.shader = h.velocityShader;
            dc.pipelineState = opaquePSO;
            dc.layer = renderer::RenderLayer::OPAQUE_LAYER;
            dc.constantBuffers[cb::CAMERA] = h.frameCB;
            dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
            dc.textures[srv::DEPTH] = sceneDepth;
            if (item.material.alphaCutoff > 0.0f) {
                // 切り抜きの穴は背景の速度を保つ。材質更新と直接描画を遅延バッチの外で順序付ける。
                /// @see Assets/Shaders/Motion/VelocityAlpha.hlsl 本描画と同じ albedo・UV・alphaCutoff。
                batcher.Flush();
                auto& velocity = resources.Lifetime().AcquireOwnedSystem<VelocityResources>();
                if (!resources.Get(velocity.velocityAlphaShader)) {
                    velocity.velocityAlphaShader = resources.Shaders().Load("Assets/Shaders/Motion/VelocityAlpha.hlsl");
                }
                if (!resources.Get(velocity.velocityMaterialCB)) {
                    velocity.velocityMaterialCB = resources.Buffers().CreateConstant(item.material.gbufferParams.size());
                }
                if (!resources.Get(velocity.velocityAlphaShader) || !resources.Get(velocity.velocityMaterialCB)) {
                    continue;
                }
                dc.shader = velocity.velocityAlphaShader;
                dc.pipelineState = GetOrCreateMaterialPSO(resources, renderer::BlendMode::OPAQUE_BLEND,
                    item.material.doubleSided, item.material.depthBias, item.material.depthBiasSlope);
                resources.Update(velocity.velocityMaterialCB, item.material.gbufferParams.data(), item.material.gbufferParams.size());
                resources.Update(h.objectCB, &constants, sizeof(constants));
                dc.constantBuffers[cb::OBJECT] = h.objectCB;
                dc.constantBuffers[cb::MATERIAL] = velocity.velocityMaterialCB;
                dc.textures[srv::ALBEDO] = item.material.textures[srv::ALBEDO];
                SubmitCounted(ctx, dc);
                batcher.InvalidateObjectConstants();
                continue;
            }
            batcher.Add(dc, constants);
        }
    }
    // 繊維・スキンドへ進む前に吐き出す。b1 の意味 (2 枠目) が変わるので跨がせない。
    batcher.Flush();

    // スキンドメッシュ
    // world が静止していても風だけで繊維が動く。土台の SameMatrix 判定とは独立して提出する。
    ExecuteInstanceVelocity(ctx);
    ExecuteFiberVelocityPass(ctx);
    resources.Update(h.frameCB, &frameData, sizeof(frameData));

    if (!h.velocitySkinnedShader.IsValid()) {
        return;
    }

    for (const auto& object : input.Objects()) {
        if (!object.skinned || !MatchesView(ctx, object) || !object.previousSkinningValid ||
            !IsRenderObjectVisible(ctx, object)) {
            continue;
        }
        const bool gpuHistory = object.gpuBones.current.IsValid() && object.gpuBones.previous.IsValid();
        const VelocityObjectCB constants{ object.world, object.previousWorld,
            {static_cast<float>(object.gpuBones.previousOffset), 0.0f, gpuHistory ? 1.0f : 0.0f,
             static_cast<float>(object.gpuBones.currentOffset)} };
        resources.Update(h.objectCB, &constants, sizeof(constants));
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!item.visible || !item.slotVisible || !item.Geometry().vertexBuffer.IsValid() || !item.Geometry().indexBuffer.IsValid() ||
                !IsOpaqueBlend(item.material.capabilities.blend)) {
                continue;
            }
            renderer::DrawCall dc;
            // 前フレームの頂点位置は計算済み VB に無いため、現在・過去のパレットを VS で評価する。
            dc.vertexBuffer = item.Geometry().skinningVertexBuffer;
            dc.indexBuffer = item.Geometry().indexBuffer;
            dc.indexCount = item.Geometry().indexCount;
            dc.vertexCount = item.Geometry().vertexCount;
            dc.shader = h.velocitySkinnedShader;
            dc.pipelineState = opaquePSO;
            dc.layer = renderer::RenderLayer::OPAQUE_LAYER;
            dc.constantBuffers[cb::CAMERA] = h.frameCB;
            dc.constantBuffers[cb::OBJECT] = h.objectCB;
            if (gpuHistory) {
                dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = object.gpuBones.current;
                dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = object.gpuBones.previous;
            }
            dc.constantBuffers[cb::PREV_SKINNING] = object.previousSkinningPalette;
            dc.constantBuffers[cb::SKINNING] = object.skinningPalette;
            if (gpuHistory) {
                dc.constantBuffers[cb::PREV_SKINNING] = {};
                dc.constantBuffers[cb::SKINNING] = {};
            }
            dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
            dc.textures[srv::DEPTH] = sceneDepth;
            SubmitCounted(ctx, dc);
        }
    }
}


void VelocityPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(resname::HDR).Write(resname::VELOCITY).WriteBlackboard(bbkey::VELOCITY_WRITTEN);
}

void VelocityPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    const auto& h = ctx.handles;
    const auto target = ctx.resourceRegistry.Target(resname::VELOCITY);
    if (!target.IsValid() || !h.velocityShader.IsValid()) {
        return;
    }
    // 通常・束ね描き・スキンドは同じ不透明 PSO 記述を使う。
    const auto opaquePSO = GetOrCreateMaterialPSO(ctx.resources, renderer::BlendMode::OPAQUE_BLEND, false);
    RequestDrawPipeline(sink, h.velocityShader, opaquePSO, target);
    if (ctx.settings.gpuInstancing) {
        RequestDrawPipeline(sink, h.velocityInstancedShader, opaquePSO, target);
    }
    RequestDrawPipeline(sink, h.velocitySkinnedShader, opaquePSO, target);
    RequestInstanceVelocityPipelines(sink, ctx);
    RequestFiberVelocityPipelines(sink, ctx);
    if (!ctx.renderInputs) {
        return;
    }

    // 切り抜き材質は専用のシェーダーと、材質ごとの PSO 記述で描く。
    auto& velocity = ctx.resources.Lifetime().AcquireOwnedSystem<VelocityResources>();
    const auto& input = *ctx.renderInputs;
    for (const auto& object : input.Objects()) {
        if (object.skinned || !MatchesView(ctx, object)) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& material = input.items[i].material;
            if (!IsOpaqueBlend(material.capabilities.blend) || material.alphaCutoff <= 0.0f) {
                continue;
            }
            if (!ctx.resources.Get(velocity.velocityAlphaShader)) {
                velocity.velocityAlphaShader = ctx.resources.Shaders().Load("Assets/Shaders/Motion/VelocityAlpha.hlsl");
            }
            const auto alphaPSO = GetOrCreateMaterialPSO(ctx.resources, renderer::BlendMode::OPAQUE_BLEND,
                material.doubleSided, material.depthBias, material.depthBiasSlope);
            RequestDrawPipeline(sink, velocity.velocityAlphaShader, alphaPSO, target);
        }
    }
}

void VelocityPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteVelocityPass(ctx);
}
} // namespace fbzz::renderer
