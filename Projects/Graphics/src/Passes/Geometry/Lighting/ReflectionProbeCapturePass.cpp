/// @file    ReflectionProbeCapturePass.cpp
/// @brief   ReflectionProbe の空のみ／周辺メッシュ込み動的キャプチャと IBL 畳み込み。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @note プローブごとに 6 面を毎フレーム描くとゲーム本体の描画より高価になり得るため、更新間隔と
/// @note 明示リクエストで間引く。昼夜変化だけを追う用途には DynamicSky、室内・配置物の反射には
/// @note DynamicScene を使う。
#include "CubemapCapture.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Passes/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Graphics/Scene/RenderProbeInput.hpp>
#include <Graphics/Scene/ReflectionProbeResources.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <vector>
namespace fbzz::renderer {
namespace {
constexpr float CAPTURE_NEAR = 0.1f;
constexpr float CAPTURE_FAR = 500.0f;

void RenderSceneFace(RenderPassContext& ctx, const RenderReflectionProbeInput& probeObject,
                     const PerFrameCB& frame, const CubemapFaceBasis& faceBasis)
{
    // DynamicScene は MeshRenderer の不透明・半透明マテリアルを既存 MaterialComponent 経路で
    // 描く。キャプチャ自身は反射へ混入させない。スキンドメッシュ・粒子・UI は時間依存でコストも
    // 大きいため対象外とし、必要なら更新間隔を短くした専用プローブを配置する。
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    const auto& position = frame.cameraPos;
    resources.Update(h.frameCB, &frame, sizeof(frame));

    const auto& input = SceneInput(ctx);
    struct CaptureItem {
        const RenderObject* object;
        const RenderMeshItem* mesh;
        float depth;
    };
    std::vector<CaptureItem> items;
    for (const auto& object : input.Objects()) {
        if (object.skinned || !object.colorEligible || !MatchesView(ctx, object) ||
            (object.sourceIndex == probeObject.sourceIndex && object.sourceGeneration == probeObject.sourceGeneration)) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!item.visible || !item.slotVisible || !HasColorGeometry(item)
                || !item.material.valid || !item.material.shader.IsValid()) {
                continue;
            }
            const auto offset = item.boundsCenter - position;
            const auto& forward = faceBasis.forward;
            items.push_back({ &object, &item, offset.x * forward.x + offset.y * forward.y + offset.z * forward.z });
        }
    }
    // 捕捉面の視線で透明物を奥から並べる。主カメラの並びや Scene の登録順は使わない。
    std::stable_sort(items.begin(), items.end(), [](const CaptureItem& a, const CaptureItem& b) {
        const bool aTransparent = a.mesh->material.capabilities.blend != BlendMode::OPAQUE_BLEND;
        const bool bTransparent = b.mesh->material.capabilities.blend != BlendMode::OPAQUE_BLEND;
        if (aTransparent != bTransparent) {
            return !aTransparent;
        }
        if (a.mesh->material.renderQueue != b.mesh->material.renderQueue) {
            return a.mesh->material.renderQueue < b.mesh->material.renderQueue;
        }
        if (a.depth != b.depth) {
            return aTransparent ? a.depth > b.depth : a.depth < b.depth;
        }
        if (a.object->sourceIndex != b.object->sourceIndex) {
            return a.object->sourceIndex < b.object->sourceIndex;
        }
        if (a.object->sourceGeneration != b.object->sourceGeneration) {
            return a.object->sourceGeneration < b.object->sourceGeneration;
        }
        return a.mesh->materialSlot < b.mesh->materialSlot;
    });
    bool instancesDrawn=false;
    const auto captureInstances=[&] {
        Camera camera;
        camera.m_position = position;
        camera.m_fovY = CUBEMAP_FACE_FOV_DEGREES;
        camera.m_aspect = 1.0f;
        camera.m_near = CAPTURE_NEAR;
        camera.m_far = CAPTURE_FAR;
        camera.m_rotation = math::Quaternion::LookRotation(faceBasis.forward, faceBasis.up);
        ExecuteInstanceCapture(ctx,camera,probeObject.resolution,probeObject.sourceIndex,probeObject.sourceGeneration);
        resources.Update(h.frameCB,&frame,sizeof(frame));
        instancesDrawn=true;
    };
    for (const auto& entry : items) {
        if (!instancesDrawn && entry.mesh->material.capabilities.blend!=BlendMode::OPAQUE_BLEND) {
            captureInstances();
        }
        const auto& object = *entry.object;
        const auto& item = *entry.mesh;
        const auto& material = item.material;
        auto constants = ObjectConstants(object);
        constants.objectParams = {};
        resources.Update(h.objectCB, &constants, sizeof(constants));
        renderer::DrawCall draw{};
        draw.vertexBuffer = item.vertexBuffer;
        draw.indexBuffer = item.indexBuffer;
        draw.indexCount = item.indexCount;
        draw.vertexCount = item.vertexCount;
        draw.shader = material.shader;
        draw.pipelineState = GetOrCreateMaterialPSO(resources, material.capabilities.blend,
            material.doubleSided, material.depthBias, material.depthBiasSlope, false);
        draw.constantBuffers[cb::CAMERA] = h.frameCB;
        draw.constantBuffers[cb::OBJECT] = h.objectCB;
        draw.constantBuffers[cb::MATERIAL] = material.paramsBuffer;
        draw.constantBuffers[cb::LIGHT] = h.lightCB;
        for (size_t i = 0; i < material.textures.size(); ++i) {
            draw.textures[i] = material.textures[i];
        }
        BindProbeCaptureLightingResources(draw, ctx);
        ctx.renderer.Submit(draw, resources);
    }
    if (!instancesDrawn) {
        captureInstances();
    }
}

}
bool PrepareProbeCaptureShadowConstants(RenderPassContext& ctx)
{
    const auto& h = ctx.handles;
    auto& resources = ctx.resources;
    const auto* shadowBuffer = resources.Get(h.reflectionProbeCaptureShadowCB);
    if (!shadowBuffer || shadowBuffer->GetSize() < sizeof(ShadowConstantsCB)) {
        return false;
    }
    const auto* punctualBuffer = resources.Get(h.reflectionProbeCapturePunctualCB);
    if (!punctualBuffer || punctualBuffer->GetSize() < sizeof(PunctualShadowConstantsCB)) {
        return false;
    }

    // ワールド空間の雲影と光源の形状を保持し、メインビューのアトラスを参照する設定を外す。
    auto shadow = MakeShadowConstants(ctx);
    shadow.shadowStrength = 0.0f;
    shadow.cascadeDebugView = 0;
    auto punctual = MakePunctualShadowConstants(ctx);
    punctual.punctualShadowCount = 0;
    punctual.lightCookieCount = 0;
    for (auto& slots : punctual.legacyPunctualSlots) {
        slots.x = -1.0f;
        slots.y = -1.0f;
    }
    for (int i = 0; i < punctual.legacyShapedLightCount; ++i) {
        punctual.legacyShapedLight[i * kLegacyShapedLightStride + 5].z = -1.0f;
    }

    resources.Update(h.reflectionProbeCaptureShadowCB, &shadow, sizeof(shadow));
    resources.Update(h.reflectionProbeCapturePunctualCB, &punctual, sizeof(punctual));
    return true;
}

bool CaptureReflectionProbe(RenderPassContext& ctx, const RenderReflectionProbeInput& input, RenderReflectionProbeResult& output)
{
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    if (input.captureScene && !PrepareProbeCaptureShadowConstants(ctx)) {
        return false;
    }
    resources.Update(h.lightCB, &ctx.lightData, sizeof(ctx.lightData));
    PostProcCB post{}; post.exposure = 1; post.time = ctx.time;
    resources.Update(h.postprocCB, &post, sizeof(post));
    resources.Update(h.atmosphereCB, &input.atmosphere, sizeof(input.atmosphere));
    const auto projection = math::Matrix4::Perspective(
        math::ToRad(CUBEMAP_FACE_FOV_DEGREES), 1.0f, CAPTURE_NEAR, CAPTURE_FAR);
    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        const auto frame = MakeCubemapFaceFrame(input.position, face, projection, CAPTURE_NEAR, CAPTURE_FAR);
        DrawSkyCubemapFace(ctx, input.target, face, frame);
        if (input.captureScene) {
            RenderSceneFace(ctx, input, frame, CUBEMAP_FACE_BASES[face]);
        }
    }
    ctx.renderer.SetRenderTarget({}, resources);
    std::unique_ptr<ITexture> irradiance, prefilter;
    if (!ctx.renderer.BakeSkyLight(input.target, resources, 32, input.resolution, 5, 128, irradiance, prefilter)
        || !irradiance || !prefilter) {
        return false;
    }
    OwnedResource<TextureTag> diffuse(resources.RegisterTexture(std::move(irradiance)));
    OwnedResource<TextureTag> specular(resources.RegisterTexture(std::move(prefilter)));
    if (!resources.Get(diffuse.Get()) || !resources.Get(specular.Get())) {
        return false;
    }
    output = {diffuse.Release(), specular.Release(), 5, true};
    return true;
}

bool ReflectionProbeResources::Update(RenderPassContext& context, RenderReflectionProbeInput input)
{
    // 解像度や所有者が変わったら候補を仮確保し、失敗時はこのスコープで返す。
    OwnedResource<RenderTargetTag> replacement;
    input.target = runtimeCubeRT.Get();
    if (runtimeResolution != input.resolution || !context.resources.Get(input.target)) {
        replacement.Reset(context.resources.CreateCubemapRenderTarget(input.resolution, 1));
        input.target = replacement.Get();
    }
    if (!input.target.IsValid()) {
        return false;
    }

    RenderReflectionProbeResult result;
    if (!CaptureReflectionProbe(context, input, result)) {
        return false;
    }

    // すべて揃った後に旧テクスチャを各作成元に返し、同じ取得結果の世代を公開する。
    if (replacement.IsValid()) {
        runtimeCubeRT = std::move(replacement);
    }
    runtimeResolution = input.resolution;
    runtimeIrradiance.Reset(result.irradiance);
    runtimePrefilter.Reset(result.prefilter);
    runtimePrefilterMipCount = result.prefilterMipCount;
    runtimePublicationOwner = &context.resources;
    runtimePublicationEpoch = context.resources.GetResetVersion();
    runtimePublishedIrradiance = result.irradiance;
    runtimePublishedPrefilter = result.prefilter;
    runtimeImmutablePublished = result.immutablePublished;
    return true;
}
}
