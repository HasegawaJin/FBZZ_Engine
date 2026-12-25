/// @file    DeferredEmissionTests.cpp
/// @brief   標準 GBuffer と DeferredLighting の発光を実 GPU の HDR 読み戻しで検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/PassRunFixture.hpp"
#include "Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp"
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/Constants/LightConstantsCB.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/DeferredOpaqueDepthPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/ForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Core/Logger/ILogSink.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::tests {
namespace {

class DeferredEmissionTest : public testkit::Fixture, private core::ILogSink {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        core::Logger::AddSink(this);
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"Deferred emission test", WS_POPUP,
            0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
    }

    void TearDown() override
    {
        core::Logger::RemoveSink(this);
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }

    bool m_allowHdrCubeClearMetadataWarning = false;
    HWND m_window = nullptr;
    HRESULT m_comResult = E_FAIL;
private:
    void OnLog(const core::LogEntry& entry) override
    {
        // 既存の HDR キューブは黒の最適化クリア値と異なる (4,4,4,1) でクリアするため、この範囲の性能警告だけを許容する。
        if (m_allowHdrCubeClearMetadataWarning && entry.message.starts_with("  [WARNING] (id=820) ")) {
            return;
        }
        if (entry.message.starts_with("  [WARNING]") || entry.message.starts_with("  [ERROR]")
            || entry.message.starts_with("  [CORRUPTION]")) ADD_FAILURE() << entry.message;
    }
};

/// @note Constants.hlsli の MaterialConstants (b2)。GBuffer の材質入力は 96 バイト。
struct GBufferMaterialCB {
    math::Vector4 albedo{0, 0, 0, 1};
    float metallic = 0;
    float roughness = 0.5f;
    float normalStrength = 1;
    float occlusionStrength = 1;
    math::Vector3 emissiveColor{2, 0.125f, 0.5625f};
    float emissiveScale = 4;
    math::Vector2 uvTiling{1, 1};
    math::Vector2 uvOffset{};
    float alphaCutoff = 0.5f;
    float padding0[3]{};
    uint32_t textureMask = 0;
    float padding1[3]{};
};
static_assert(sizeof(GBufferMaterialCB) == 96);

/// @brief 点光源だけを動かすと影が受光面の反対側へ移り、影の内側にも発光が残る。
TEST_F(DeferredEmissionTest, StencilVolumeMovesAcrossReceiverWhenPointLightMoves)
{
    namespace r = renderer;
    constexpr uint32_t EXTENT = 64;
    auto bundle = r::CreateRenderer(r::RendererBackend::DX12, m_window, EXTENT, EXTENT);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    ASSERT_TRUE(device.GetCapabilities().bindless);
    device.SetRenderWhenOccluded(true);
    r::ResourceManager resources(device);

    // 深度と三つの GBuffer 面を用意し、実際の DepthCopy と DeferredLighting を通す。
    const auto root = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
    r::RenderViewResources viewRes;
    common.depthCopyShader = resources.Shaders().Load((root / "Pipeline/Deferred/DepthCopy.hlsl").generic_string());
    resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().deferredLightingShader = resources.Shaders().Load((root / "Pipeline/Deferred/DeferredLighting.hlsl").generic_string());
    resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().stencilVolumeShader = resources.Shaders().Load((root / "Pipeline/Shadow/StencilVolume.hlsl").generic_string());
    const auto geometryShader = resources.Shaders().Load((root / "Pipeline/Deferred/GBuffer.hlsl").generic_string());
    common.defaultPSO = resources.Pipelines().Create({.rasterizer = r::RasterizerMode::SOLID_NOCULL});
    resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>().postprocPSO = resources.Pipelines().Create({.rasterizer = r::RasterizerMode::SOLID_NOCULL, .depth = r::DepthMode::DEPTH_OFF});
    auto hdrDesc = r::CameraDepthTargetDesc(1);
    hdrDesc.withStencil = true;
    const auto hdr = resources.RenderTargets().Create(EXTENT, EXTENT, hdrDesc);
    const auto gbuffer = resources.RenderTargets().Create(EXTENT, EXTENT, r::CameraDepthTargetDesc(r::GBUFFER_COLOR_COUNT));
    const r::Vertex panel[] = {
        {{-1,-1,4}, {0,0,-1}, {1,0,0}, {0,1}}, {{-1,1,4}, {0,0,-1}, {1,0,0}, {0,0}},
        {{1,1,4}, {0,0,-1}, {1,0,0}, {1,0}}, {{1,-1,4}, {0,0,-1}, {1,0,0}, {1,1}}};
    const uint32_t indices[]{0,1,2,0,2,3};
    const math::Vector3 plate[]{{-.13f,-.4f,2}, {-.13f,.4f,2}, {.13f,.4f,2}, {.13f,-.4f,2}};
    const auto receiver = resources.Buffers().CreateVertex(panel, sizeof(panel), sizeof(r::Vertex));
    const auto occluder = resources.Buffers().CreateVertex(plate, sizeof(plate), sizeof(math::Vector3));
    const auto indexBuffer = resources.Buffers().CreateIndex(indices, static_cast<uint32_t>(std::size(indices)));
    ASSERT_TRUE(hdr && gbuffer && geometryShader && receiver && occluder && indexBuffer);

    r::Camera camera;
    camera.m_position = {};
    camera.LookAt({0,0,1});
    camera.m_projection = r::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 2;
    camera.m_aspect = 1;
    camera.m_far = 12;
    r::PerFrameCB frame{};
    frame.view = camera.GetViewMatrix();
    frame.projection = camera.GetGpuProjectionMatrix();
    frame.viewProjection = frame.projection * frame.view;
    frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
    frame.nearZ = camera.m_near;
    frame.farZ = camera.m_far;
    frame.isOrthographic = 1;
    r::PerObjectCB object{};
    object.world = object.worldInvTranspose = math::Matrix4::Identity();
    GBufferMaterialCB material;
    material.albedo = {.7f,.7f,.7f,1};
    material.emissiveColor = {.05f,.05f,.05f};
    material.emissiveScale = 1;
    r::LightConstantsCB lights{};
    lights.lightIntensity = 0;
    lights.pointLightCount = 1;
    r::PunctualShadowConstantsCB slots{};
    slots.legacyPunctualSlots[0] = {static_cast<float>(r::STENCIL_SHADOW_INDEX), -1, 0, 0};
    common.frameCB = resources.Buffers().CreateConstant(sizeof(frame));
    common.objectCB = resources.Buffers().CreateConstant(sizeof(object));
    common.lightCB = resources.Buffers().CreateConstant(sizeof(lights));
    resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB = resources.Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    viewRes.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
    resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB = resources.Buffers().CreateConstant(sizeof(slots));
    resources.Lifetime().AcquireOwnedSystem<r::PostProcessResources>().postprocCB = resources.Buffers().CreateConstant(sizeof(r::PostProcCB));
    const auto surface = resources.Buffers().CreateConstant(sizeof(material));
    auto scene = std::make_shared<r::RenderInputs>();
    scene->geometry.EditObjects().emplace_back().colorEligible = true;
    auto& item = scene->items.emplace_back();
    item.EditGeometry().vertexBuffer = occluder;
    item.EditGeometry().indexBuffer = indexBuffer;
    item.EditGeometry().vertexCount = 4;
    item.EditGeometry().indexCount = 6;
    r::RenderSettings settings;
    r::RenderViewInputs context{{}, {device, resources, camera, settings, hdr, ~0u}};
    context.viewResources = &viewRes;
    context.renderInputs = scene;
    context.width = context.height = EXTENT;
    context.Lighting().stencilLightRange = 10;
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::GBUFFER, gbuffer);

    // 左右に同じ距離だけ動かし、同じフレームの明部と影部を HDR の画素値で比較する。
    float clearAtShadow = 0.0f;
    float clearAtLit = 0.0f;
    for (const auto positionAndStrength : {math::Vector2{-.5f,0}, {-.5f,1}, {.5f,0}, {.5f,1}}) {
        const float lightX = positionAndStrength.x;
        context.Lighting().stencilLight = {lightX,0,0,positionAndStrength.y};
        lights.pointLights[0] = {{lightX,0,0},10,{1,1,1},18};
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        resources.Update(common.frameCB, &frame, sizeof(frame));
        resources.Update(common.objectCB, &object, sizeof(object));
        resources.Update(resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB, &slots, sizeof(slots));
        resources.Update(common.lightCB, &lights, sizeof(lights));
        const r::ShadowConstantsCB shadow{};
        const r::AdvancedGraphicsCB advanced{};
        resources.Update(resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB, &shadow, sizeof(shadow));
        resources.Update(viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
        resources.Update(surface, &material, sizeof(material));
        device.SetRenderTarget(gbuffer, resources);
        device.Clear({});
        r::DrawCall draw;
        draw.shader = geometryShader;
        draw.pipelineState = common.defaultPSO;
        draw.vertexBuffer = receiver;
        draw.indexBuffer = indexBuffer;
        draw.indexCount = 6;
        draw.vertexCount = 4;
        draw.constantBuffers[r::cb::CAMERA] = common.frameCB;
        draw.constantBuffers[r::cb::OBJECT] = common.objectCB;
        draw.constantBuffers[r::cb::MATERIAL] = surface;
        draw.constantBuffers[r::cb::ADVANCED_GRAPHICS] = viewRes.advancedGraphicsCB;
        device.Submit(draw, resources);
        r::ExecuteDeferredDepthCopyPass(r::ViewCore{context}, r::ReadPart<r::CommonRenderResources>(context));
        r::RenderPassOutputs outputs;
        r::DeferredLightingPass lightingPass;
        renderer_test::ExecutePassOutsideGraph(lightingPass, context, outputs);
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        uint32_t width = 0, height = 0;
        std::vector<float> pixels;
        ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height));
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        const uint32_t shadowX = lightX < 0 ? 48u : 16u;
        const float shaded = pixels[(32u * EXTENT + shadowX) * 4u];
        const float lit = pixels[(32u * EXTENT + EXTENT - shadowX) * 4u];
        if (positionAndStrength.y == 0) {
            clearAtShadow = shaded;
            clearAtLit = lit;
            continue;
        }
        EXPECT_GT(shaded, .04f);
        EXPECT_GT(clearAtShadow, shaded + .08f);
        EXPECT_NEAR(lit, clearAtLit, .005f);
    }
    resources.Lifetime().Reset();
}

/// @brief 照明より先に描いた Forward の不透明物の画素を、照明が上書きしない。
TEST_F(DeferredEmissionTest, LightingKeepsForwardOpaqueDrawnBeforeIt)
{
    namespace r = renderer;
    constexpr uint32_t EXTENT = 32;
    auto bundle = r::CreateRenderer(r::RendererBackend::DX12, m_window, EXTENT, EXTENT);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    ASSERT_TRUE(device.GetCapabilities().bindless);
    device.SetRenderWhenOccluded(true);
    r::ResourceManager resources(device);

    // 奥の GBuffer の板 (発光だけで明るさが決まる) と、手前の左半分を覆う Forward の板を用意する。
    const auto root = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
    r::RenderViewResources viewRes;
    common.depthCopyShader = resources.Shaders().Load((root / "Pipeline/Deferred/DepthCopy.hlsl").generic_string());
    resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().deferredLightingShader = resources.Shaders().Load((root / "Pipeline/Deferred/DeferredLighting.hlsl").generic_string());
    const auto geometryShader = resources.Shaders().Load((root / "Pipeline/Deferred/GBuffer.hlsl").generic_string());
    const auto forwardShader = resources.Shaders().Load((root / "Material/Surface/Unlit.hlsl").generic_string());
    common.defaultPSO = resources.Pipelines().Create({.rasterizer = r::RasterizerMode::SOLID_NOCULL});
    common.postprocPSO = resources.Pipelines().Create({.rasterizer = r::RasterizerMode::SOLID_NOCULL, .depth = r::DepthMode::DEPTH_OFF});
    const auto hdr = resources.RenderTargets().Create(EXTENT, EXTENT, r::CameraDepthTargetDesc(1));
    const auto gbuffer = resources.RenderTargets().Create(EXTENT, EXTENT, r::CameraDepthTargetDesc(r::GBUFFER_COLOR_COUNT));
    const auto opaqueDepth = resources.RenderTargets().Create(EXTENT, EXTENT, r::CameraDepthTargetDesc(0));
    const auto quad = [&](float left, float right, float depth) {
        const r::Vertex vertices[] = {
            {{left,-1,depth}, {0,0,-1}, {1,0,0}, {0,1}}, {{left,1,depth}, {0,0,-1}, {1,0,0}, {0,0}},
            {{right,1,depth}, {0,0,-1}, {1,0,0}, {1,0}}, {{right,-1,depth}, {0,0,-1}, {1,0,0}, {1,1}}};
        return resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
    };
    const auto background = quad(-1, 1, 4);
    const auto foreground = quad(-1, 0, 2);
    const uint32_t indices[]{0,1,2,0,2,3};
    const auto indexBuffer = resources.Buffers().CreateIndex(indices, static_cast<uint32_t>(std::size(indices)));
    struct alignas(16) UnlitConstants {
        math::Vector4 albedo;
        uint32_t textureMask = 0, albedoIndex = 0, receiveLighting = 0, padding = 0;
    };
    common.frameCB = resources.Buffers().CreateConstant(sizeof(r::PerFrameCB));
    common.objectCB = resources.Buffers().CreateConstant(sizeof(r::PerObjectCB));
    common.lightCB = resources.Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    renderer_test::AcquireEmptyOwner<r::ShadowResources>(resources).shadowCB = resources.Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    resources.Lifetime().AcquireOwnedSystem<r::PostProcessResources>().postprocCB = resources.Buffers().CreateConstant(sizeof(r::PostProcCB));
    viewRes.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
    const auto surfaceCB = resources.Buffers().CreateConstant(sizeof(GBufferMaterialCB));
    const auto forwardCB = resources.Buffers().CreateConstant(sizeof(UnlitConstants));
    ASSERT_TRUE(geometryShader && forwardShader && hdr && gbuffer && opaqueDepth && background && foreground
        && indexBuffer && surfaceCB && forwardCB);

    r::Camera camera;
    camera.m_position = {};
    camera.LookAt({0,0,1});
    camera.m_projection = r::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 2;
    camera.m_aspect = 1;
    camera.m_far = 12;
    r::PerFrameCB frame{};
    frame.view = camera.GetViewMatrix();
    frame.projection = camera.GetGpuProjectionMatrix();
    frame.viewProjection = frame.projection * frame.view;
    frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
    frame.nearZ = camera.m_near;
    frame.farZ = camera.m_far;
    frame.isOrthographic = 1;
    r::PerObjectCB object{};
    object.world = object.worldInvTranspose = math::Matrix4::Identity();
    GBufferMaterialCB surface;
    surface.albedo = {0,0,0,1};
    surface.emissiveColor = {1,0,0};
    surface.emissiveScale = 1;
    r::LightConstantsCB lights{};
    lights.lightIntensity = 0;
    const r::ShadowConstantsCB shadow{};
    const r::AdvancedGraphicsCB advanced{};
    const UnlitConstants forward{{0, 0, 1, 1}};
    r::RenderSettings settings;
    r::RenderViewInputs context{{}, {device, resources, camera, settings, hdr, ~0u}};
    context.viewResources = &viewRes;
    context.width = context.height = EXTENT;
    context.isDeferred = true;
    context.gbufferDepthReady = true;
    context.resourceRegistry.BindTarget(r::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(r::resname::GBUFFER, gbuffer);
    context.resourceRegistry.BindTarget(r::resname::OPAQUE_DEPTH, opaqueDepth);

    const auto drawQuad = [&](r::ResourceHandle<r::ShaderTag> shader, r::ResourceHandle<r::BufferTag> vertices,
        r::ResourceHandle<r::ConstantBufferTag> material) {
        r::DrawCall draw;
        draw.shader = shader;
        draw.pipelineState = common.defaultPSO;
        draw.vertexBuffer = vertices;
        draw.indexBuffer = indexBuffer;
        draw.indexCount = 6;
        draw.vertexCount = 4;
        draw.constantBuffers[r::cb::CAMERA] = common.frameCB;
        draw.constantBuffers[r::cb::OBJECT] = common.objectCB;
        draw.constantBuffers[r::cb::LIGHT] = common.lightCB;
        draw.constantBuffers[r::cb::MATERIAL] = material;
        draw.constantBuffers[r::cb::ADVANCED_GRAPHICS] = viewRes.advancedGraphicsCB;
        device.Submit(draw, resources);
    };

    for (const bool forwardOpaqueFirst : {false, true}) {
        SCOPED_TRACE("forwardOpaqueFirst=" + std::to_string(forwardOpaqueFirst));
        context.forwardOpaqueFirst = forwardOpaqueFirst;
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        resources.Update(common.frameCB, &frame, sizeof(frame));
        resources.Update(common.objectCB, &object, sizeof(object));
        resources.Update(common.lightCB, &lights, sizeof(lights));
        resources.Update(resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB, &shadow, sizeof(shadow));
        resources.Update(viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
        resources.Update(surfaceCB, &surface, sizeof(surface));
        resources.Update(forwardCB, &forward, sizeof(forward));
        device.SetRenderTarget(gbuffer, resources);
        device.Clear({});
        drawQuad(geometryShader, background, surfaceCB);
        r::ExecuteDeferredDepthCopyPass(r::ViewCore{context}, r::ReadPart<r::CommonRenderResources>(context));
        drawQuad(forwardShader, foreground, forwardCB);
        r::RenderPassOutputs outputs;
        r::DeferredOpaqueDepthPass depthPass;
        renderer_test::ExecutePassOutsideGraph(depthPass, context, outputs);
        r::DeferredLightingPass lightingPass;
        renderer_test::ExecutePassOutsideGraph(lightingPass, context, outputs);
        device.SetRenderTarget({}, resources);
        device.EndFrame();

        uint32_t width = 0, height = 0;
        std::vector<float> pixels;
        ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height));
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        const float* covered = &pixels[(EXTENT / 2 * EXTENT + EXTENT / 4) * 4u];
        const float* open = &pixels[(EXTENT / 2 * EXTENT + EXTENT * 3 / 4) * 4u];
        // 覆われていない右半分は、どちらの構成でも照明の結果になる。
        EXPECT_GT(open[0], 0.5f);
        EXPECT_NEAR(open[2], 0.0f, 0.01f);
        // 左半分は、先に描く構成なら青い板が残り、そうでなければ奥の板の照明で上書きされる。
        EXPECT_NEAR(covered[2], forwardOpaqueFirst ? 1.0f : 0.0f, 0.01f);
        EXPECT_NEAR(covered[0], forwardOpaqueFirst ? 0.0f : open[0], 0.01f);
    }
    resources.Lifetime().Reset();
}

/// @brief Forward 専用の背景を半透明の前景より先に合成する。
TEST_F(DeferredEmissionTest, ForwardOnlyBackgroundIsCompositedBeforeTransparentForeground)
{
    constexpr uint32_t extent = 32;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, extent, extent);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "Material/Surface/Unlit.hlsl").generic_string());
        const auto hdr = resources.RenderTargets().Create(extent, extent, renderer::CameraDepthTargetDesc(1));
        std::array<renderer::Vertex, 3> vertices{};
        const std::array<math::Vector3, 3> positions{{{-4, -4, 0}, {-4, 12, 0}, {12, -4, 0}}};
        for (size_t i = 0; i < vertices.size(); ++i) {
            vertices[i].position = positions[i];
            vertices[i].normal = {0, 0, -1};
        }
        const uint32_t indices[]{0, 1, 2};
        const auto vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::Vertex));
        const auto indexBuffer = resources.Buffers().CreateIndex(indices, 3);
        struct alignas(16) UnlitConstants {
            math::Vector4 albedo;
            uint32_t textureMask = 0, albedoIndex = 0, receiveLighting = 0, padding = 0;
        };
        static_assert(sizeof(UnlitConstants) == 32);
        const auto opaqueCB = resources.Buffers().CreateConstant(sizeof(UnlitConstants));
        const auto transparentCB = resources.Buffers().CreateConstant(sizeof(UnlitConstants));
        const auto farTransparentCB = resources.Buffers().CreateConstant(sizeof(UnlitConstants));
        auto& common = renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        renderer::RenderViewResources viewRes;
        common.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        common.objectCB = resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
        common.lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB = resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
        viewRes.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        ASSERT_TRUE(shader && hdr && vertexBuffer && indexBuffer && opaqueCB && transparentCB && farTransparentCB
            && common.frameCB && common.objectCB && common.lightCB && resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB && viewRes.advancedGraphicsCB);
        renderer::Camera camera;
        camera.m_position = {};
        camera.LookAt({0, 0, 1});
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 20;
        renderer::PerFrameCB frame{};
        frame.view = camera.GetViewMatrix();
        frame.projection = camera.GetGpuProjectionMatrix();
        frame.viewProjection = frame.projection * frame.view;
        frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
        frame.cameraPos = camera.m_position;
        frame.nearZ = camera.m_near;
        frame.farZ = camera.m_far;
        const renderer::LightConstantsCB light{};
        const renderer::ShadowConstantsCB shadow{};
        const renderer::AdvancedGraphicsCB advanced{};
        const UnlitConstants opaque{{0, 0, 1, 1}};
        const UnlitConstants transparent{{1, 0, 0, 0.5f}};
        const UnlitConstants farTransparent{{0, 1, 0, 0.5f}};
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, hdr, ~0u}};
        context.viewResources = &viewRes;
        renderer::RenderPassOutputs outputs;
        context.width = context.height = extent;
        context.isDeferred = true;
        context.frustumCullingEnabled = false;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
        for (bool deferred : {false, true}) {
        context.isDeferred = deferred;
        for (bool skinnedAlpha : {false, true}) {
        for (bool transparentFirst : {false, true}) {
            for (bool opaqueOccluder : {false, true}) {
                SCOPED_TRACE("deferred=" + std::to_string(deferred) + " skinnedAlpha=" + std::to_string(skinnedAlpha)
                    + " transparentFirst=" + std::to_string(transparentFirst) + " opaqueOccluder=" + std::to_string(opaqueOccluder));
                auto scene = std::make_shared<renderer::RenderInputs>();
                for (uint32_t i = 0; i < 3; ++i) {
                    const uint32_t kind = (i + (transparentFirst ? 1u : 0u)) % 3u;
                    const bool alpha = kind != 0;
                    const float distance = alpha ? (kind == 1 ? 2.0f : 3.0f) : opaqueOccluder ? 1.0f : 4.0f;
                    renderer::RenderObject object;
                    object.firstItem = i;
                    object.itemCount = 1;
                    object.colorEligible = true;
                    object.skinned = alpha && ((kind == 1) == skinnedAlpha);
                    object.world.m[2][3] = distance;
                    object.boundsCenter = object.sortPosition = {0, 0, distance};
                    object.boundsRadius = 16;
                    renderer::RenderMeshItem item;
                    item.EditGeometry().objectIndex = i;
                    item.EditGeometry().vertexBuffer = vertexBuffer;
                    item.EditGeometry().skinningVertexBuffer = vertexBuffer;
                    item.EditGeometry().indexBuffer = indexBuffer;
                    item.EditGeometry().vertexCount = item.EditGeometry().indexCount = 3;
                    item.material.valid = true;
                    item.material.shader = shader;
                    item.material.paramsBuffer = kind == 1 ? transparentCB : kind == 2 ? farTransparentCB : opaqueCB;
                    item.material.doubleSided = true;
                    item.material.capabilities.blend = alpha ? renderer::BlendMode::ALPHA_BLEND : renderer::BlendMode::OPAQUE_BLEND;
                    item.material.capabilities.gbufferEquivalentShader = false;
                    item.material.renderQueue = alpha ? 2990 : 2000;
                    scene->geometry.EditObjects().push_back(object);
                    scene->items.push_back(item);
                }
                context.renderInputs = scene;
                resources.Lifetime().AdvanceFrame();
                device.BeginFrame();
                resources.Update(common.frameCB, &frame, sizeof(frame));
                resources.Update(common.lightCB, &light, sizeof(light));
                resources.Update(resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB, &shadow, sizeof(shadow));
                resources.Update(viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
                resources.Update(opaqueCB, &opaque, sizeof(opaque));
                resources.Update(transparentCB, &transparent, sizeof(transparent));
                resources.Update(farTransparentCB, &farTransparent, sizeof(farTransparent));
                device.SetRenderTarget(hdr, resources);
                device.Clear({0, 0, 0, 0});
                if (deferred) {
                    renderer::DeferredForwardOpaquePass opaquePass;
                    renderer_test::ExecutePassOutsideGraph(opaquePass, context, outputs);
                } else {
                    renderer::ForwardOpaquePass opaquePass;
                    renderer_test::ExecutePassOutsideGraph(opaquePass, context, outputs);
                }
                renderer::ForwardTransparentPass transparentPass;
                renderer_test::ExecutePassOutsideGraph(transparentPass, context, outputs);
                device.SetRenderTarget({}, resources);
                device.EndFrame();
                std::vector<float> pixels;
                uint32_t width = 0, height = 0;
                ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height));
                ASSERT_EQ(width, extent);
                ASSERT_EQ(height, extent);
                const size_t center = (extent / 2 * extent + extent / 2) * 4u;
                // 赤いレイヤー越しに奥の不透明面が見え、手前の不透明面は引き続き赤いレイヤーを遮ること。
                EXPECT_NEAR(pixels[center], opaqueOccluder ? 0.0f : 0.5f, 0.003f);
                EXPECT_NEAR(pixels[center + 1], opaqueOccluder ? 0.0f : 0.25f, 0.003f);
                EXPECT_NEAR(pixels[center + 2], opaqueOccluder ? 1.0f : 0.25f, 0.003f);
            }
        }
        }
        }
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 水面パーティクルの出力ゲインは照明と発光を独立に維持する。
TEST_F(DeferredEmissionTest, WaterParticleOutputGainKeepsLightingAndEmissionIndependent)
{
    constexpr uint32_t extent = 64;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, extent, extent);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        auto& common = renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        renderer::RenderViewResources viewRes;
        auto& particles = resources.Lifetime().AcquireOwnedSystem<renderer::ParticleResources>();
        particles.particleShader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "Material/Effects/Particle.hlsl").generic_string());
        const uint32_t quadIndices[]{0, 1, 2, 2, 1, 3};
        particles.particleIB = resources.Buffers().CreateIndex(quadIndices, 6);
        particles.particlePSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::ADDITIVE, renderer::DepthMode::DEPTH_READ});
        particles.particleAlphaPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::ALPHA_BLEND, renderer::DepthMode::DEPTH_READ});
        common.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        common.lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        renderer_test::AcquireEmptyOwner<renderer::ShadowResources>(resources).shadowCB = resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
        viewRes.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        const auto particleCB = resources.Buffers().CreateConstant(sizeof(renderer::ParticleRenderCB));
        const auto fogCB = resources.Lifetime().AcquireOwnedSystem<renderer::FroxelFogResources>().froxelFogCB;
        const auto hdr = resources.RenderTargets().Create(extent, extent,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, true, true});
        const auto depth = resources.RenderTargets().Create(extent, extent, renderer::CameraDepthTargetDesc(0));
        const uint8_t whiteRgba[]{255, 255, 255, 255};
        const auto white = resources.Textures().Create(whiteRgba, 1, 1);
        ASSERT_TRUE(particles.particleShader && particles.particleIB && particles.particlePSO && particles.particleAlphaPSO
            && common.frameCB && common.lightCB && resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB && viewRes.advancedGraphicsCB
            && particleCB && fogCB && hdr && depth && white);
        renderer::Camera camera;
        camera.m_position = {};
        camera.LookAt({0, 0, 1});
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 20;
        renderer::PerFrameCB frame{};
        frame.view = camera.GetViewMatrix();
        frame.projection = camera.GetGpuProjectionMatrix();
        frame.viewProjection = frame.projection * frame.view;
        frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
        frame.cameraPos = camera.m_position;
        frame.nearZ = camera.m_near;
        frame.farZ = camera.m_far;
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, hdr, ~0u}};
        context.viewResources = &viewRes;
        renderer::RenderPassOutputs outputs;
        context.width = context.height = extent;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
        context.resourceRegistry.BindTarget(renderer::resname::DECAL_DEPTH, depth);
        context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, depth);

        const auto render = [&](float intensity, float gain, bool sixWayMaps,
                                renderer::ParticleBlendMode blend, math::Vector4 emission = {}) {
            auto input = std::make_shared<renderer::RenderInputs>();
            renderer::RenderParticleInput emitter;
            emitter.drawCount = 1;
            emitter.settings.maxParticles = 1;
            emitter.runtime.texture = white;
            emitter.runtime.sixWayNegativeTexture = white;
            emitter.runtime.renderCB = particleCB;
            emitter.runtime.resolvedBlend = blend;
            emitter.constants.effectsFlags = renderer::kParticleFxSixWay
                | (sixWayMaps ? renderer::kParticleFxSixWayMaps : 0u)
                | (blend == renderer::ParticleBlendMode::Additive ? renderer::kParticleFxAdditive : 0u);
            emitter.constants.lightingStrength = 1;
            emitter.constants.emissiveScale = gain;
            emitter.constants.sixWayEmission = emission;
            renderer::Particle particle{};
            particle.position = {0, 0, 3};
            particle.color = {1, 1, 1, 1};
            particle.size = 2;
            emitter.runtime.particles.push_back(particle);
            input->EditView().particles.push_back(std::move(emitter));
            context.renderInputs = input;
            renderer::LightConstantsCB light{};
            light.lightDir = {0, 0, -1};
            light.lightColor = {1, 0.5f, 0.25f};
            light.lightIntensity = intensity;
            light.ambientColor = {};
            const renderer::ShadowConstantsCB shadow{};
            const renderer::AdvancedGraphicsCB advanced{};
            // 粒子は霧の格子の設定も読む。書いていないと描画ごと捨てられるので、霧なしの値を渡す。
            const renderer::FroxelFogCB fog{};
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            resources.Update(common.frameCB, &frame, sizeof(frame));
            resources.Update(common.lightCB, &light, sizeof(light));
            resources.Update(fogCB, &fog, sizeof(fog));
            resources.Update(resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB, &shadow, sizeof(shadow));
            resources.Update(viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
            device.SetRenderTarget(depth, resources);
            device.ClearDepth();
            device.SetRenderTarget(hdr, resources);
            device.Clear({0, 0, 0, 0});
            renderer::ParticlePass concretePass;
            renderer::IRenderPass& particlePass = concretePass;
            renderer::PassBuilder particleBuilder;
            particlePass.Setup(particleBuilder, context);
            renderer::PassResources particleAccess(context.resourceRegistry, particleBuilder.Accesses(), particlePass.Name(), context.outsideGraphBlackboard.get());
            particlePass.Execute(particleAccess, context, outputs);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            if (!device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height)
                || width != extent || height != extent || pixels.size() != extent * extent * 4u) {
                ADD_FAILURE() << "Particle HDR readback failed";
                return math::Vector3{};
            }
            const size_t center = (32u * extent + 32u) * 4u;
            return math::Vector3{pixels[center], pixels[center + 1], pixels[center + 2]};
        };

        // 水面マテリアルは既存の最終出力ゲイン 1 を使う。自己発光を除くには 6 方向の発光をゼロにする。
        /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/niagara-renderers?application_version=4.27 Sprite Renderer の材質と色のバインド。
        for (const auto blend : {renderer::ParticleBlendMode::Additive, renderer::ParticleBlendMode::Alpha}) {
            for (bool maps : {false, true}) {
                SCOPED_TRACE(static_cast<int>(blend));
                SCOPED_TRACE(maps);
                const auto lit = render(1, 1, maps, blend);
                EXPECT_GT(lit.x, 0.1f);
                EXPECT_GT(lit.y, 0.05f);
                EXPECT_GT(lit.z, 0.025f);
                // パーティクルシェーダーが無効な太陽光の強度を無視する問題を検出するため、光の色を非ゼロにする。
                /// @see https://pbr-book.org/4ed/Light_Sources/Distant_Lights Distant Lights の SampleLi は放出放射輝度に倍率を一度適用する。
                EXPECT_VEC3_NEAR(render(0, 1, maps, blend), math::Vector3{}, 0.001f);
                EXPECT_VEC3_NEAR(render(-1, 1, maps, blend), math::Vector3{}, 0.001f);
                EXPECT_VEC3_NEAR(render(1, 0, maps, blend), math::Vector3{}, 0.001f);
                EXPECT_VEC3_NEAR(render(2, 1, maps, blend), lit * 2.0f, 0.004f);
            }
        }
        const math::Vector4 selfEmission{0.25f, 0.125f, 0.0625f, 0};
        const auto emissionOnly = render(0, 1, true, renderer::ParticleBlendMode::Alpha, selfEmission);
        EXPECT_VEC3_NEAR(emissionOnly, (math::Vector3{selfEmission.x, selfEmission.y, selfEmission.z}), 0.002f);
        EXPECT_VEC3_NEAR(render(0, 2, true, renderer::ParticleBlendMode::Alpha, selfEmission),
            emissionOnly * 2.0f, 0.004f);
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 機能の少ない粒子を描く軽い版は、元のシェーダーと同じ絵になる。TAA のマスクは、粒子が覆う所に重なった分だけ付く。
TEST_F(DeferredEmissionTest, ReducedParticleShadersDrawTheSamePicture)
{
    constexpr uint32_t extent = 64;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, extent, extent);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto loadEffect = [&](const char* name) {
            return resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT) / "Material/Effects" / name).generic_string());
        };
        auto& particles = resources.Lifetime().AcquireOwnedSystem<renderer::ParticleResources>();
        particles.particleShader = loadEffect("Particle.hlsl");
        particles.particleReactiveShader = loadEffect("ParticleReactive.hlsl");
        particles.particleReactiveGpuShader = loadEffect("ParticleReactiveGPU.hlsl");
        particles.particleCpuInstanceReactiveShader = loadEffect("ParticleReactiveCpuInstances.hlsl");
        const auto fullShader = particles.particleCpuInstanceShader = loadEffect("ParticleCpuInstances.hlsl");
        const auto plainShader = loadEffect("ParticleCpuInstancesPlain.hlsl");
        const auto litShader = loadEffect("ParticleCpuInstancesLit.hlsl");
        ASSERT_TRUE(particles.particleShader && particles.particleReactiveShader && particles.particleCpuInstanceReactiveShader
            && fullShader && plainShader && litShader);
        auto& common = renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        auto& shadows = renderer_test::AcquireEmptyOwner<renderer::ShadowResources>(resources);
        renderer::RenderViewResources view;
        common.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        common.lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        shadows.shadowCB = resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
        view.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        const auto particleCB = resources.Buffers().CreateConstant(sizeof(renderer::ParticleRenderCB));
        const auto fogCB = resources.Lifetime().AcquireOwnedSystem<renderer::FroxelFogResources>().froxelFogCB;
        const auto hdr = resources.RenderTargets().Create(extent, extent,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, true, true});
        const auto depth = resources.RenderTargets().Create(extent, extent, renderer::CameraDepthTargetDesc(0));
        // 隣り合う画素で色も不透明度も変わる絵。取り出し方や補間が違えば、画素のどこかに差が出る。
        const uint8_t texels[]{255, 96, 32, 255, 24, 200, 255, 160, 128, 32, 220, 96, 240, 230, 64, 208};
        const auto picture = resources.Textures().Create(texels, 2, 2);
        ASSERT_TRUE(common.frameCB && common.lightCB && shadows.shadowCB && view.advancedGraphicsCB && particleCB && fogCB && hdr && depth && picture);
        renderer::Camera camera;
        camera.m_position = {};
        camera.LookAt({0, 0, 1});
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 20;
        const auto frame = renderer::MakeCameraFrameCB(camera, 0, 0);
        renderer::LightConstantsCB light{};
        light.lightDir = {0, 0, -1};
        light.lightColor = {1, 0.5f, 0.25f};
        light.lightIntensity = 1;
        light.pointLightCount = 1;
        light.pointLights[0] = {{0.5f, 0.5f, 2}, 6, {0.25f, 1, 0.5f}, 3};
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, hdr, ~0u}};
        context.viewResources = &view;
        context.width = context.height = extent;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
        context.resourceRegistry.BindTarget(renderer::resname::DECAL_DEPTH, depth);
        context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, depth);

        /// @brief 粒子を描いた画面と、そのとき作ったマスク。どちらも 1 画素 4 値。
        struct Pictures {
            std::vector<float> color; ///< HDR の画面。
            std::vector<float> mask; ///< TAA の反応マスク。
        };
        const auto render = [&](uint32_t flags, renderer::ParticleBlendMode blend, int count) {
            auto input = std::make_shared<renderer::RenderInputs>();
            renderer::RenderParticleInput emitter;
            emitter.drawCount = emitter.settings.maxParticles = count;
            emitter.runtime.texture = picture;
            emitter.runtime.renderCB = particleCB;
            emitter.runtime.resolvedBlend = blend;
            emitter.runtime.material.punctualLighting = (flags & renderer::kParticleFxPunctual) != 0u;
            emitter.constants.effectsFlags = flags
                | (blend == renderer::ParticleBlendMode::Additive ? renderer::kParticleFxAdditive : 0u)
                | (blend == renderer::ParticleBlendMode::Premultiplied ? renderer::kParticleFxPremultiplied : 0u);
            emitter.constants.softParticles = 1;
            emitter.constants.lightingStrength = 0.75f;
            emitter.constants.tintColor = {0.9f, 0.8f, 1, 1};
            renderer::Particle particle{};
            particle.position = {0, 0, 3};
            particle.color = {1, 0.75f, 0.5f, 0.25f};
            particle.size = 2;
            particle.rotation = 0.3f;
            emitter.runtime.particles.assign(static_cast<size_t>(count), particle);
            input->EditView().particles.push_back(std::move(emitter));
            context.renderInputs = input;
            const renderer::ShadowConstantsCB shadow{};
            const renderer::AdvancedGraphicsCB advanced{};
            // 粒子は霧の格子の設定も読む。書いていないと描画ごと捨てられるので、霧なしの値を渡す。
            const renderer::FroxelFogCB fog{};
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            resources.Update(common.frameCB, &frame, sizeof(frame));
            resources.Update(common.lightCB, &light, sizeof(light));
            resources.Update(fogCB, &fog, sizeof(fog));
            resources.Update(shadows.shadowCB, &shadow, sizeof(shadow));
            resources.Update(view.advancedGraphicsCB, &advanced, sizeof(advanced));
            device.SetRenderTarget(depth, resources);
            device.ClearDepth();
            device.SetRenderTarget(hdr, resources);
            device.Clear({0.125f, 0.25f, 0.5f, 1});
            device.SetViewport(0, 0, extent, extent);
            renderer::RenderPassOutputs outputs;
            renderer::ParticlePass particlePass;
            renderer_test::ExecutePassOutsideGraph(particlePass, context, outputs);
            renderer::ParticleReactivePass reactivePass;
            renderer_test::ExecutePassOutsideGraph(reactivePass, context, outputs);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            Pictures pictures;
            uint32_t width = 0, height = 0;
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pictures.color, width, height));
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(view.particleReactiveRT, resources, pictures.mask, width, height));
            EXPECT_EQ(width, extent);
            EXPECT_EQ(height, extent);
            return pictures;
        };

        constexpr size_t CENTER = (32u * extent + 32u) * 4u;
        const uint32_t alphaFromBrightness = 1u << renderer::kParticleAlphaShift;
        for (const auto blend : {renderer::ParticleBlendMode::Additive, renderer::ParticleBlendMode::Alpha, renderer::ParticleBlendMode::Premultiplied}) {
            for (const uint32_t flags : {0u, renderer::kParticleFxSrgbTexture | alphaFromBrightness, renderer::kParticleFxPunctual}) {
                SCOPED_TRACE(static_cast<int>(blend));
                SCOPED_TRACE(flags);
                particles.particleCpuInstancePlainShader = plainShader;
                particles.particleCpuInstanceLitShader = litShader;
                const auto reduced = render(flags, blend, 2);
                particles.particleCpuInstancePlainShader = particles.particleCpuInstanceLitShader = fullShader;
                const auto full = render(flags, blend, 2);
                ASSERT_EQ(full.color.size(), extent * extent * 4u);
                EXPECT_THAT(reduced.color, testing::Pointwise(testing::FloatNear(0.0005f), full.color));
                // 粒子は中央に写り、画面の角は背景のまま残る。
                EXPECT_GT(std::abs(full.color[CENTER] - full.color[0]), 0.02f);
                EXPECT_FLOAT_EQ(full.color[0], 0.125f);
            }
        }
        // 点光源は、軽い版でも粒子を明るくする。
        particles.particleCpuInstancePlainShader = plainShader;
        particles.particleCpuInstanceLitShader = litShader;
        const auto unlit = render(0u, renderer::ParticleBlendMode::Alpha, 1);
        const auto lit = render(renderer::kParticleFxPunctual, renderer::ParticleBlendMode::Alpha, 1);
        EXPECT_GT(lit.color[CENTER + 1], unlit.color[CENTER + 1] + 0.01f);

        // マスクは粒子が重なった枚数だけ濃くなり、粒子の無い所には付かない。
        const auto one = render(0u, renderer::ParticleBlendMode::Alpha, 1);
        const auto four = render(0u, renderer::ParticleBlendMode::Alpha, 4);
        ASSERT_EQ(one.mask.size(), extent * extent * 4u);
        EXPECT_GT(one.mask[CENTER], 0.05f);
        EXPECT_NEAR(four.mask[CENTER], one.mask[CENTER] * 4.0f, 0.002f);
        EXPECT_FLOAT_EQ(four.mask[0], 0.0f);
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 傾いた受光面で PCF の自己影を避け、遮蔽物の影を維持する。
TEST_F(DeferredEmissionTest, SlopedReceiverAvoidsPcfSelfShadowAndPreservesBlockerShadow)
{
    constexpr uint32_t extent = 64;
    constexpr uint32_t shadowExtent = 16;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, extent, extent);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto shaderRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        const auto loadShader = [&](const char* relative) {
            return resources.Shaders().Load((shaderRoot / relative).generic_string());
        };
        const auto shadowShader = loadShader("Pipeline/Shadow/ShadowMap.hlsl");
        const auto geometryShader = loadShader("Pipeline/Deferred/GBuffer.hlsl");
        const auto lightingShader = loadShader("Pipeline/Deferred/DeferredLighting.hlsl");
        const auto shadowTarget = resources.RenderTargets().Create(shadowExtent, shadowExtent, 0);
        const auto gbuffer = resources.RenderTargets().Create(extent, extent,
            renderer::CameraDepthTargetDesc(renderer::GBUFFER_COLOR_COUNT));
        const auto hdr = resources.RenderTargets().Create(extent, extent,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, false});
        const auto geometryState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        const auto lightingState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(shadowShader && geometryShader && lightingShader && shadowTarget && gbuffer && hdr
            && geometryState && lightingState);

        // 実際にラスタライズする面は水平 1 m あたり 1.2 m 上昇する。自己影のケースに遮蔽物はない。
        const math::Vector3 normal = math::Vector3{1.2f, 0, -1}.Normalized();
        const math::Vector3 tangent = math::Vector3{1, 0, 1.2f}.Normalized();
        const renderer::Vertex receiver[] = {
            {{-1, -1, 1.8f}, normal, tangent, {0, 1}},
            {{-1,  1, 1.8f}, normal, tangent, {0, 0}},
            {{ 1, -1, 4.2f}, normal, tangent, {1, 1}},
            {{ 1, -1, 4.2f}, normal, tangent, {1, 1}},
            {{-1,  1, 1.8f}, normal, tangent, {0, 0}},
            {{ 1,  1, 4.2f}, normal, tangent, {1, 0}},
        };
        // 別の不透明な遮蔽物を光源の近くに置き、見える受光面を変えずに影の生成だけを変更する。
        const renderer::Vertex blocker[] = {
            {{-0.7f, -0.7f, 1}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
            {{-0.7f,  0.7f, 1}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
            {{ 0.7f, -0.7f, 1}, {0, 0, -1}, {1, 0, 0}, {1, 1}},
            {{ 0.7f, -0.7f, 1}, {0, 0, -1}, {1, 0, 0}, {1, 1}},
            {{-0.7f,  0.7f, 1}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
            {{ 0.7f,  0.7f, 1}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
        };
        const auto receiverBuffer = resources.Buffers().CreateVertex(receiver, sizeof(receiver), sizeof(renderer::Vertex));
        const auto blockerBuffer = resources.Buffers().CreateVertex(blocker, sizeof(blocker), sizeof(renderer::Vertex));
        ASSERT_TRUE(receiverBuffer && blockerBuffer);

        renderer::Camera camera;
        camera.m_position = {};
        camera.m_projection = renderer::ProjectionMode::Orthographic;
        camera.m_orthoHeight = 2;
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 20;
        const auto frame = renderer::MakeCameraFrameCB(camera, 0, 0);
        auto lightFrame = frame;
        lightFrame.projection = camera.GetProjectionMatrix();
        lightFrame.viewProjection = camera.GetViewProjection();
        renderer::PerObjectCB object{};
        object.world = object.worldInvTranspose = math::Matrix4::Identity();
        GBufferMaterialCB material;
        material.albedo = {0.5f, 0.5f, 0.5f, 1};
        material.roughness = 0.8f;
        material.emissiveScale = 0;
        renderer::LightConstantsCB light{};
        light.lightDir = {0, 0, 1};
        light.lightColor = {1, 1, 1};
        light.lightIntensity = 1;
        // 直接光の可視性だけを分離して検証する。不透明遮蔽物の奥にも環境光は残る。
        light.ambientColor = {};
        renderer::ShadowConstantsCB shadow{};
        shadow.lightViewProjection = lightFrame.viewProjection;
        shadow.shadowMapTexelSize[0] = shadow.shadowMapTexelSize[1] = 1.0f / shadowExtent;
        shadow.shadowBias = 0.005f / (camera.m_far - camera.m_near);
        shadow.cascadeCount = 1;
        renderer::PostProcCB post{};
        renderer::AdvancedGraphicsCB advanced{};
        const auto frameCB = resources.Buffers().CreateConstant(sizeof(frame));
        const auto lightFrameCB = resources.Buffers().CreateConstant(sizeof(lightFrame));
        const auto objectCB = resources.Buffers().CreateConstant(sizeof(object));
        const auto materialCB = resources.Buffers().CreateConstant(sizeof(material));
        const auto lightCB = resources.Buffers().CreateConstant(sizeof(light));
        const auto shadowCB = resources.Buffers().CreateConstant(sizeof(shadow));
        const auto postCB = resources.Buffers().CreateConstant(sizeof(post));
        const auto advancedCB = resources.Buffers().CreateConstant(sizeof(advanced));
        ASSERT_TRUE(frameCB && lightFrameCB && objectCB && materialCB && lightCB && shadowCB && postCB && advancedCB);

        const auto render = [&](int pcfRadius, float strength, bool hasBlocker) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            shadow.shadowPcfRadius = pcfRadius;
            shadow.shadowStrength = strength;
            resources.Update(frameCB, &frame, sizeof(frame));
            resources.Update(lightFrameCB, &lightFrame, sizeof(lightFrame));
            resources.Update(objectCB, &object, sizeof(object));
            resources.Update(materialCB, &material, sizeof(material));
            resources.Update(lightCB, &light, sizeof(light));
            resources.Update(shadowCB, &shadow, sizeof(shadow));
            resources.Update(postCB, &post, sizeof(post));
            resources.Update(advancedCB, &advanced, sizeof(advanced));

            device.SetRenderTarget(shadowTarget, resources);
            device.ClearDepth();
            renderer::DrawCall caster;
            caster.shader = shadowShader;
            caster.pipelineState = geometryState;
            caster.vertexBuffer = receiverBuffer;
            caster.vertexCount = 6;
            caster.constantBuffers[0] = lightFrameCB;
            caster.constantBuffers[1] = objectCB;
            device.Submit(caster, resources);
            if (hasBlocker) {
                caster.vertexBuffer = blockerBuffer;
                device.Submit(caster, resources);
            }

            device.SetRenderTarget(gbuffer, resources);
            device.Clear({0, 0, 0, 0});
            renderer::DrawCall geometry;
            geometry.shader = geometryShader;
            geometry.pipelineState = geometryState;
            geometry.vertexBuffer = receiverBuffer;
            geometry.vertexCount = 6;
            geometry.constantBuffers[0] = frameCB;
            geometry.constantBuffers[1] = objectCB;
            geometry.constantBuffers[2] = materialCB;
            geometry.constantBuffers[8] = advancedCB;
            device.Submit(geometry, resources);

            device.SetRenderTarget(hdr, resources);
            device.Clear({0, 0, 0, 0});
            renderer::DrawCall lighting;
            lighting.shader = lightingShader;
            lighting.pipelineState = lightingState;
            lighting.vertexCount = 3;
            lighting.constantBuffers[0] = frameCB;
            lighting.constantBuffers[3] = lightCB;
            lighting.constantBuffers[4] = shadowCB;
            lighting.constantBuffers[5] = postCB;
            lighting.constantBuffers[8] = advancedCB;
            lighting.textures[3] = resources.RenderTargets().GetColorTexture(gbuffer, 2);
            lighting.textures[5] = resources.RenderTargets().GetColorTexture(gbuffer, 0);
            lighting.textures[6] = resources.RenderTargets().GetColorTexture(gbuffer, 1);
            lighting.textures[7] = resources.RenderTargets().GetDepthTexture(gbuffer);
            // DeferredLighting.hlsl は平行光の深度を TEX_SHADOW_SLOT (t8) にバインドする。
            lighting.textures[8] = resources.RenderTargets().GetDepthTexture(shadowTarget);
            device.Submit(lighting, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height));
            EXPECT_EQ(width, extent);
            EXPECT_EQ(height, extent);
            return pixels;
        };

        for (int radius : {2, 3}) {
            SCOPED_TRACE(radius);
            const auto unshadowed = render(radius, 0, false);
            const auto selfShadow = render(radius, 1, false);
            const auto blocked = render(radius, 1, true);
            ASSERT_EQ(unshadowed.size(), extent * extent * 4u);
            ASSERT_EQ(selfShadow.size(), unshadowed.size());
            ASSERT_EQ(blocked.size(), unshadowed.size());
            // ラスタライズの縁を除外する。照合範囲の全域で、3 回とも同じ平面だけを描く。
            for (uint32_t y = 16; y < 48; ++y) {
                for (uint32_t x = 16; x < 48; ++x) {
                    const size_t offset = (y * extent + x) * 4;
                    for (size_t channel = 0; channel < 3; ++channel) {
                        ASSERT_TRUE(std::isfinite(unshadowed[offset + channel]));
                        ASSERT_GT(unshadowed[offset + channel], 0.05f);
                        EXPECT_TRUE(std::isfinite(selfShadow[offset + channel]));
                        EXPECT_TRUE(std::isfinite(blocked[offset + channel]));
                        EXPECT_NEAR(selfShadow[offset + channel], unshadowed[offset + channel], 0.001f)
                            << "pixel=" << x << ',' << y << " channel=" << channel;
                    }
                }
            }
            // 遮蔽物は中央の全 PCF タップを覆う。濃い影が残ることを検証し、遮蔽を単に無効にする変更を検出する。
            for (uint32_t y = 28; y < 36; ++y) {
                for (uint32_t x = 28; x < 36; ++x) {
                    const size_t offset = (y * extent + x) * 4;
                    for (size_t channel = 0; channel < 3; ++channel)
                        EXPECT_LT(blocked[offset + channel], unshadowed[offset + channel] * 0.1f)
                            << "pixel=" << x << ',' << y << " channel=" << channel;
                }
            }
        }
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief HDR テクスチャと遮蔽の契約を維持する。
TEST_F(DeferredEmissionTest, PreservesHdrTextureAndOcclusionContracts)
{
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    // 非表示ウィンドウの読戻しでは、Present がオクルージョンを返した後も記録を続ける。
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto shaderRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        const auto loadShader = [&](const char* relative) {
            return resources.Shaders().Load((shaderRoot / relative).generic_string());
        };
        const auto geometryShader = loadShader("Pipeline/Deferred/GBuffer.hlsl");
        const auto lightingShader = loadShader("Pipeline/Deferred/DeferredLighting.hlsl");
        ASSERT_TRUE(geometryShader.IsValid());
        ASSERT_TRUE(lightingShader.IsValid());
        // 共有出力を使う全変種と、独自構造体の地形も新しい MRT 契約でコンパイルできること。
        for (const auto* variant : {"Pipeline/Deferred/GBufferInstanced.hlsl",
                "Pipeline/Deferred/GBufferSkinned.hlsl", "Terrain/TerrainGBuffer.hlsl",
                "Fiber/FiberShellGBuffer.hlsl", "Fiber/FiberShellSkinnedGBuffer.hlsl",
                "Fiber/FiberFinGBuffer.hlsl", "Fiber/FiberFinSkinnedGBuffer.hlsl",
                "Fiber/FiberBladeGBuffer.hlsl"}) {
            EXPECT_TRUE(loadShader(variant).IsValid()) << variant;
        }
        const auto gbuffer = resources.RenderTargets().Create(64, 64,
            renderer::CameraDepthTargetDesc(renderer::GBUFFER_COLOR_COUNT));
        const auto hdr = resources.RenderTargets().Create(64, 64,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, false});
        const auto rayResult = resources.RenderTargets().Create(64, 64,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, false});
        const auto environment = resources.RenderTargets().CreateCubemap(1);
        const auto geometryState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        const auto lightingState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(gbuffer.IsValid());
        ASSERT_TRUE(hdr.IsValid());
        ASSERT_TRUE(rayResult.IsValid());
        ASSERT_TRUE(environment.IsValid());
        ASSERT_TRUE(geometryState.IsValid());
        ASSERT_TRUE(lightingState.IsValid());
        const renderer::Vertex vertices[] = {
            {{-0.8f, -0.8f, 0.5f}, {0, 0, 1}, {1, 0, 0}, {0, 1}},
            {{0, 0.8f, 0.5f}, {0, 0, 1}, {1, 0, 0}, {0.5f, 0}},
            {{0.8f, -0.8f, 0.5f}, {0, 0, 1}, {1, 0, 0}, {1, 1}},
        };
        const auto vertexBuffer = resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(renderer::Vertex));
        ASSERT_TRUE(vertexBuffer.IsValid());
        const uint8_t gray[] = {128, 64, 255, 255};
        const uint8_t black[] = {0, 0, 0, 255};
        const auto emissionTexture = resources.Textures().Create(gray, 1, 1);
        const auto blackTexture = resources.Textures().Create(black, 1, 1);
        const uint8_t brdfScale[] = {255, 0, 0, 255};
        const auto brdfTexture = resources.Textures().Create(brdfScale, 1, 1);
        ASSERT_TRUE(emissionTexture.IsValid());
        ASSERT_TRUE(blackTexture.IsValid());
        ASSERT_TRUE(brdfTexture.IsValid());

        renderer::PerFrameCB frame{};
        frame.view = frame.projection = frame.viewProjection = frame.invViewProjection = math::Matrix4::Identity();
        frame.cameraPos = {0, 0, 2};
        frame.nearZ = 0.1f;
        frame.farZ = 10;
        renderer::PerObjectCB object{};
        object.world = object.worldInvTranspose = math::Matrix4::Identity();
        renderer::LightConstantsCB light{};
        light.ambientColor = {};
        light.lightDir = {0, 0, -1};
        light.lightIntensity = 0;
        renderer::ShadowConstantsCB shadow{};
        renderer::PostProcCB post{};
        post.ssaoIntensity = 1;
        renderer::AdvancedGraphicsCB advanced{};
        advanced.contactShadowStrength = 1;
        const auto createConstants = [&](const auto& value) {
            return resources.Buffers().CreateConstant(sizeof(value));
        };
        const auto frameCB = createConstants(frame);
        const auto objectCB = createConstants(object);
        const auto lightCB = createConstants(light);
        const auto shadowCB = createConstants(shadow);
        const auto postCB = createConstants(post);
        const auto advancedCB = createConstants(advanced);
        const auto materialCB = resources.Buffers().CreateConstant(sizeof(GBufferMaterialCB));

        const auto drawAndRead = [&](GBufferMaterialCB material, bool occlude,
                                     math::Vector4 reflected = {}, bool rayEnabled = false) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            device.SetRenderTarget(rayResult, resources);
            device.Clear(reflected);
            m_allowHdrCubeClearMetadataWarning = true;
            for (uint32_t face = 0; face < 6; ++face) {
                device.SetRenderTargetFace(environment, face, 0, resources);
                device.Clear({4, 4, 4, 1});
            }
            post.rayReflectionEnabled = rayEnabled ? 1.0f : 0.0f;
            resources.Update(frameCB, &frame, sizeof(frame));
            resources.Update(lightCB, &light, sizeof(light));
            resources.Update(shadowCB, &shadow, sizeof(shadow));
            resources.Update(postCB, &post, sizeof(post));
            resources.Update(advancedCB, &advanced, sizeof(advanced));
            device.SetRenderTarget(gbuffer, resources);
            device.SetViewport(0, 0, 64, 64);
            device.Clear({0, 0, 0, 0});
            resources.Update(objectCB, &object, sizeof(object));
            resources.Update(materialCB, &material, sizeof(material));
            renderer::DrawCall geometry;
            geometry.shader = geometryShader;
            geometry.pipelineState = geometryState;
            geometry.vertexBuffer = vertexBuffer;
            geometry.vertexCount = 3;
            geometry.constantBuffers[0] = frameCB;
            geometry.constantBuffers[1] = objectCB;
            geometry.constantBuffers[2] = materialCB;
            geometry.constantBuffers[8] = advancedCB;
            geometry.textures[3] = emissionTexture;
            device.Submit(geometry, resources);
            if (occlude) {
                auto closer = object;
                closer.world.m[2][3] = 0.25f;
                material.emissiveScale = 0;
                resources.Update(objectCB, &closer, sizeof(closer));
                resources.Update(materialCB, &material, sizeof(material));
                device.Submit(geometry, resources);
            }
            device.SetRenderTarget(hdr, resources);
            device.Clear({0, 0, 0, 0});
            renderer::DrawCall lighting;
            lighting.shader = lightingShader;
            lighting.pipelineState = lightingState;
            lighting.vertexCount = 3;
            lighting.constantBuffers[0] = frameCB;
            lighting.constantBuffers[3] = lightCB;
            lighting.constantBuffers[4] = shadowCB;
            lighting.constantBuffers[5] = postCB;
            lighting.constantBuffers[8] = advancedCB;
            // 未指定 b12 の末尾にある legacyShapedLightCount もゼロとして読めることを検証する。
            lighting.textures[3] = resources.RenderTargets().GetColorTexture(gbuffer, 2);
            lighting.textures[5] = resources.RenderTargets().GetColorTexture(gbuffer, 0);
            lighting.textures[6] = resources.RenderTargets().GetColorTexture(gbuffer, 1);
            lighting.textures[7] = resources.RenderTargets().GetDepthTexture(gbuffer);
            lighting.textures[9] = blackTexture;
            lighting.textures[16] = resources.RenderTargets().GetCubemapTexture(environment);
            lighting.textures[17] = resources.RenderTargets().GetCubemapTexture(environment);
            lighting.textures[18] = brdfTexture;
            if (rayEnabled) {
                lighting.textures[20] = resources.RenderTargets().GetColorTexture(rayResult, 0);
            }
            lighting.textures[24] = blackTexture;
            device.Submit(lighting, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            if (!device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height)
                    || width != 64 || height != 64 || pixels.size() != 64 * 64 * 4) {
                ADD_FAILURE() << "Deferred HDR readback failed";
                return math::Vector3{};
            }
            const auto offset = (32 * 64 + 32) * 4;
            EXPECT_NEAR(pixels[0], 0, 0.001f);
            return math::Vector3{pixels[offset], pixels[offset + 1], pixels[offset + 2]};
        };
        GBufferMaterialCB material;
        EXPECT_VEC3_NEAR(drawAndRead(material, false), (math::Vector3{8, 0.5f, 2.25f}), 0.01f);
        material.textureMask = 1u << 3;
        // Color.hlsli の既存 gamma 2.2 近似に合わせる。HDR の 1 超えをクランプしない。
        EXPECT_VEC3_NEAR(drawAndRead(material, false), (math::Vector3{1.756158f, 0.02388788f, 2.25f}), 0.01f);
        material.textureMask = 0;
        EXPECT_VEC3_NEAR(drawAndRead(material, true), math::Vector3{}, 0.001f);
        material.albedo.w = 0.25f;
        EXPECT_VEC3_NEAR(drawAndRead(material, false), math::Vector3{}, 0.001f);
        material.albedo.w = 1;
        material.emissiveScale = 0;
        EXPECT_VEC3_NEAR(drawAndRead(material, false), math::Vector3{}, 0.001f);

        material.albedo = {0.5f, 0.5f, 0.5f, 1};
        light.lightColor = {1, 1, 1};
        // HDR の半精度量子化で小さな追加項が失われない光量に保つ。
        light.lightIntensity = 1;
        advanced.contactShadowStrength = 0;
        const auto direct = drawAndRead(material, false);
        EXPECT_GT(direct.x, 0.0f);
        material.emissiveScale = 4;
        const auto directAndEmission = drawAndRead(material, false);
        EXPECT_VEC3_NEAR(directAndEmission, (direct + math::Vector3{8, 0.5f, 2.25f}), 0.01f);
        const math::Vector3 reflected{0.125f, 0.5f, 1.25f};
        // アルファは有効性を表す。無効化時や無効な画素では直前の照明を維持する。
        EXPECT_VEC3_NEAR(drawAndRead(material, false, {reflected.x, reflected.y, reflected.z, 1}),
            directAndEmission, 0.01f);
        EXPECT_VEC3_NEAR(drawAndRead(material, false, {reflected.x, reflected.y, reflected.z, 0}, true),
            directAndEmission, 0.01f);
        EXPECT_VEC3_NEAR(drawAndRead(material, false, {reflected.x, reflected.y, reflected.z, 1}, true),
            (directAndEmission + reflected), 0.01f);

        advanced.iblIntensity = 1;
        advanced.iblSpecularScale = 1;
        material.metallic = 1;
        const auto withoutEnvironmentSpecular = drawAndRead(material, false, {0, 0, 0, 1}, true);
        const auto fallback = drawAndRead(material, false, {reflected.x, reflected.y, reflected.z, 0}, true);
        // 一様な白のキューブと倍率だけの LUT による寄与は 4 * F0 = 2。有効な RT に重ねて加えない。
        EXPECT_VEC3_NEAR(fallback, (withoutEnvironmentSpecular + math::Vector3{2, 2, 2}), 0.02f);
        EXPECT_VEC3_NEAR(drawAndRead(material, false, {reflected.x, reflected.y, reflected.z, 1}, true),
            (withoutEnvironmentSpecular + reflected), 0.02f);
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 法線の境界をまたいで再フィルターせず、GBuffer の最終粗さを使う。
TEST_F(DeferredEmissionTest, ConsumesFinalGBufferRoughnessWithoutFilteringAcrossNormalBoundaries)
{
    constexpr uint32_t extent = 4;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "Pipeline/Deferred/DeferredLighting.hlsl").generic_string());
        const auto plainShader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "Pipeline/Deferred/DeferredLightingPlain.hlsl").generic_string());
        const auto hdr = resources.RenderTargets().Create(extent, extent,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, false});
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(shader.IsValid() && plainShader.IsValid() && hdr.IsValid() && state.IsValid());
        std::array<uint8_t, extent * extent * 4> uniformPixels{}, varyingPixels{};
        for (uint32_t y = 0; y < extent; ++y) {
            for (uint32_t x = 0; x < extent; ++x) {
                const size_t offset = (y * extent + x) * 4;
                const bool boundary = (x + y) % 2 != 0;
                uniformPixels[offset] = uniformPixels[offset + 1] = 128;
                uniformPixels[offset + 2] = uniformPixels[offset + 3] = 255;
                varyingPixels[offset] = boundary ? 255 : 128;
                varyingPixels[offset + 1] = 128;
                varyingPixels[offset + 2] = boundary ? 128 : 255;
                varyingPixels[offset + 3] = 255;
            }
        }
        const auto uniformNormals = resources.Textures().Create(uniformPixels.data(), extent, extent);
        const auto varyingNormals = resources.Textures().Create(varyingPixels.data(), extent, extent);
        const uint8_t depthPixels[] = {128, 128, 128, 255};
        const uint8_t blackPixels[] = {0, 0, 0, 255};
        const auto depth = resources.Textures().Create(depthPixels, 1, 1);
        const auto black = resources.Textures().Create(blackPixels, 1, 1);
        ASSERT_TRUE(uniformNormals.IsValid() && varyingNormals.IsValid() && depth.IsValid() && black.IsValid());
        renderer::PerFrameCB frame{};
        frame.view = frame.projection = frame.viewProjection = frame.invViewProjection = math::Matrix4::Identity();
        frame.cameraPos = {0, 0, 10};
        frame.nearZ = 0.1f;
        frame.farZ = 20;
        renderer::LightConstantsCB light{};
        light.lightDir = {0, 0, -1};
        light.lightColor = {1, 1, 1};
        light.lightIntensity = 0.1f;
        renderer::ShadowConstantsCB shadow{};
        renderer::PostProcCB post{};
        renderer::AdvancedGraphicsCB advanced{};
        const auto frameCB = resources.Buffers().CreateConstant(sizeof(frame));
        const auto lightCB = resources.Buffers().CreateConstant(sizeof(light));
        const auto shadowCB = resources.Buffers().CreateConstant(sizeof(shadow));
        const auto postCB = resources.Buffers().CreateConstant(sizeof(post));
        const auto advancedCB = resources.Buffers().CreateConstant(sizeof(advanced));
        ASSERT_TRUE(frameCB.IsValid() && lightCB.IsValid() && shadowCB.IsValid()
            && postCB.IsValid() && advancedCB.IsValid());
        const auto render = [&](renderer::ResourceHandle<renderer::TextureTag> normals,
            renderer::ResourceHandle<renderer::TextureTag> material,
            renderer::ResourceHandle<renderer::ShaderTag> lightingShader) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            resources.Update(frameCB, &frame, sizeof(frame));
            resources.Update(lightCB, &light, sizeof(light));
            resources.Update(shadowCB, &shadow, sizeof(shadow));
            resources.Update(postCB, &post, sizeof(post));
            resources.Update(advancedCB, &advanced, sizeof(advanced));
            device.SetRenderTarget(hdr, resources);
            device.SetViewport(0, 0, extent, extent);
            device.Clear({0, 0, 0, 0});
            renderer::DrawCall draw;
            draw.shader = lightingShader;
            draw.pipelineState = state;
            draw.vertexCount = 3;
            draw.constantBuffers[0] = frameCB;
            draw.constantBuffers[3] = lightCB;
            draw.constantBuffers[4] = shadowCB;
            draw.constantBuffers[5] = postCB;
            draw.constantBuffers[8] = advancedCB;
            draw.textures[3] = black;
            draw.textures[5] = material;
            draw.textures[6] = normals;
            draw.textures[7] = depth;
            device.Submit(draw, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            m_allowHdrCubeClearMetadataWarning = false;
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height));
            EXPECT_EQ(width, extent);
            EXPECT_EQ(height, extent);
            return pixels;
        };
        // 2×2 の各クアッドで隣接法線だけを変え、評価点の法線、材質、深度を固定する。ddx で再フィルターすると実際の BRDF 出力が変わる。
        for (uint8_t roughness : {uint8_t{64}, uint8_t{0}, uint8_t{255}}) {
            const uint8_t materialPixels[] = {128, 128, 128, roughness};
            const auto material = resources.Textures().Create(materialPixels, 1, 1);
            ASSERT_TRUE(material.IsValid());
            const auto uniform = render(uniformNormals, material, shader);
            const auto varying = render(varyingNormals, material, shader);
            ASSERT_EQ(uniform.size(), extent * extent * 4u);
            ASSERT_EQ(varying.size(), uniform.size());
            // 水域もライトプローブも結び付けなければ、その計算を省いた版も同じ色になる。
            EXPECT_THAT(render(varyingNormals, material, plainShader), testing::Pointwise(testing::FloatNear(0.001f), varying));
            for (uint32_t y = 0; y < extent; ++y) {
                for (uint32_t x = 0; x < extent; ++x) {
                    const size_t offset = (y * extent + x) * 4;
                    for (size_t channel = 0; channel < 4; ++channel) {
                        EXPECT_TRUE(std::isfinite(uniform[offset + channel]));
                        EXPECT_TRUE(std::isfinite(varying[offset + channel]));
                        if ((x + y) % 2 == 0)
                            EXPECT_NEAR(varying[offset + channel], uniform[offset + channel], 0.001f)
                                << "roughness=" << static_cast<uint32_t>(roughness) << " pixel=" << x << ',' << y;
                    }
                    EXPECT_NEAR(uniform[offset + 3], 1, 0.001f);
                    EXPECT_NEAR(varying[offset + 3], 1, 0.001f);
                }
            }
            if (roughness == 64) {
                EXPECT_GT(uniform[(2 * extent + 2) * 4], 0.5f);
                EXPECT_GT(uniform[4], varying[4] + 0.1f);
            }
        }
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 解決済みのスクリーン反射やレイ反射を Composite で再適用しない。
TEST_F(DeferredEmissionTest, CompositeDoesNotReapplyResolvedScreenOrRayReflections)
{
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        auto shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "PostProcess/Color/Composite.hlsl").generic_string());
        const auto plainShader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "PostProcess/Color/CompositePlain.hlsl").generic_string());
        const renderer::RenderTargetDesc desc{1, renderer::Format::RGBA16F, false};
        const auto hdr = resources.RenderTargets().Create(1, 1, desc);
        const auto ssr = resources.RenderTargets().Create(1, 1, desc);
        const auto ray = resources.RenderTargets().Create(1, 1, desc);
        const auto output = resources.RenderTargets().Create(1, 1, desc);
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(shader.IsValid() && plainShader.IsValid());
        ASSERT_TRUE(hdr.IsValid() && ssr.IsValid() && ray.IsValid() && output.IsValid());
        ASSERT_TRUE(state.IsValid());
        renderer::PerFrameCB frame{};
        renderer::PostProcCB post = renderer::MakeScreenPostProcCB(1, 1);
        post.exposure = 1;
        post.saturation = 1;
        post.userBrightness = 1;
        renderer::AdvancedGraphicsCB advanced{};
        const auto frameCB = resources.Buffers().CreateConstant(sizeof(frame));
        const auto postCB = resources.Buffers().CreateConstant(sizeof(post));
        const auto advancedCB = resources.Buffers().CreateConstant(sizeof(advanced));
        const auto render = [&](bool enabled, float validity, float ssrIntensity,
            math::Vector3 resolvedHdr = math::Vector3{0.125f, 0.25f, 0.5f}) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            device.SetRenderTarget(hdr, resources);
            device.Clear({resolvedHdr.x, resolvedHdr.y, resolvedHdr.z, 1});
            device.SetRenderTarget(ssr, resources);
            device.Clear({4, 1, 2, 1});
            device.SetRenderTarget(ray, resources);
            device.Clear({0.25f, 0.5f, 1, validity});
            post.rayReflectionEnabled = enabled ? 1.0f : 0.0f;
            post.reflectionResolveEnabled = enabled ? 1.0f : 0.0f;
            post.reflectionSsrEnabled = ssrIntensity > 0 ? 1.0f : 0.0f;
            advanced.ssrIntensity = ssrIntensity;
            resources.Update(frameCB, &frame, sizeof(frame));
            resources.Update(postCB, &post, sizeof(post));
            resources.Update(advancedCB, &advanced, sizeof(advanced));
            device.SetRenderTarget(output, resources);
            renderer::DrawCall draw;
            draw.shader = shader;
            draw.pipelineState = state;
            draw.vertexCount = 3;
            draw.constantBuffers[0] = frameCB;
            draw.constantBuffers[5] = postCB;
            draw.constantBuffers[8] = advancedCB;
            draw.textures[5] = resources.RenderTargets().GetColorTexture(hdr, 0);
            draw.textures[19] = resources.RenderTargets().GetColorTexture(ssr, 0);
            if (enabled) {
                draw.textures[20] = resources.RenderTargets().GetColorTexture(ray, 0);
            }
            device.Submit(draw, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            if (!device.CaptureRenderTargetToLinearRGBA(output, resources, pixels, width, height)
                    || width != 1 || height != 1 || pixels.size() != 4) {
                ADD_FAILURE() << "Reflection composite readback failed";
                return math::Vector3{};
            }
            return math::Vector3{pixels[0], pixels[1], pixels[2]};
        };
        const auto original = render(false, 0, 0);
        EXPECT_GT(original.LengthSq(), 0.01f);
        // 反射合成は SSRResolve と DeferredLighting が担当する。古い入力テクスチャで Composite の HDR を変更しない。
        /// @see Docs/design/graphics-quality.md 不透明の鏡面反射。
        EXPECT_VEC3_NEAR(render(false, 0, 1), original, 0.002f);
        EXPECT_VEC3_NEAR(render(true, 0, 1), original, 0.002f);
        EXPECT_VEC3_NEAR(render(true, 1, 1), original, 0.002f);
        EXPECT_VEC3_NEAR(render(false, 1, 1), original, 0.002f);
        const math::Vector3 resolvedReflection{0.625f, 0.75f, 1.0f};
        const auto resolved = render(false, 0, 0, resolvedReflection);
        EXPECT_GT(resolved.x, original.x);
        EXPECT_GT(resolved.y, original.y);
        EXPECT_GT(resolved.z, original.z);
        EXPECT_VEC3_NEAR(render(true, 1, 1, resolvedReflection), resolved, 0.002f);
        // 水域を重ねなければ、その計算を省いた版も同じ色になる。
        shader = plainShader;
        EXPECT_VEC3_NEAR(render(false, 0, 0), original, 0.001f);
        EXPECT_VEC3_NEAR(render(false, 0, 0, resolvedReflection), resolved, 0.001f);
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 直接光と発光を混ぜずに、画面空間を優先して鏡面反射を解決する。
TEST_F(DeferredEmissionTest, ResolvesScreenFirstSpecularWithoutBlendingDirectLightOrEmission)
{
    constexpr uint32_t extent = 4;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "Pipeline/Deferred/DeferredLighting.hlsl").generic_string());
        const renderer::RenderTargetDesc description{1, renderer::Format::RGBA16F, false};
        const auto hdr = resources.RenderTargets().Create(extent, extent, description);
        const auto material = resources.RenderTargets().Create(extent, extent, description);
        const auto normals = resources.RenderTargets().Create(extent, extent, description);
        const auto emission = resources.RenderTargets().Create(extent, extent, description);
        const auto ray = resources.RenderTargets().Create(extent, extent, description);
        const auto ssr = resources.RenderTargets().Create(extent, extent, description);
        const auto environment = resources.RenderTargets().CreateCubemap(1);
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        const uint8_t depthPixels[] = {128, 128, 128, 255};
        const uint8_t brdfPixels[] = {255, 0, 0, 255};
        const auto depth = resources.Textures().Create(depthPixels, 1, 1);
        const auto brdf = resources.Textures().Create(brdfPixels, 1, 1);
        ASSERT_TRUE(shader && hdr && material && normals && emission && ray && ssr
            && environment && state && depth && brdf);
        renderer::PerFrameCB frame{};
        frame.view = frame.projection = frame.viewProjection = frame.invViewProjection = math::Matrix4::Identity();
        frame.cameraPos = {0, 0, 10};
        frame.nearZ = 0.1f;
        frame.farZ = 20;
        renderer::LightConstantsCB light{};
        light.lightDir = {0, 0, -1};
        light.lightColor = {1, 1, 1};
        light.lightIntensity = 1;
        renderer::ShadowConstantsCB shadow{};
        renderer::PostProcCB post = renderer::MakeScreenPostProcCB(extent, extent);
        renderer::AdvancedGraphicsCB advanced{};
        advanced.iblIntensity = 1;
        advanced.iblDiffuseScale = 0.5f;
        advanced.iblSpecularScale = 1;
        const auto frameCB = resources.Buffers().CreateConstant(sizeof(frame));
        const auto lightCB = resources.Buffers().CreateConstant(sizeof(light));
        const auto shadowCB = resources.Buffers().CreateConstant(sizeof(shadow));
        const auto postCB = resources.Buffers().CreateConstant(sizeof(post));
        const auto advancedCB = resources.Buffers().CreateConstant(sizeof(advanced));
        ASSERT_TRUE(frameCB && lightCB && shadowCB && postCB && advancedCB);
        const math::Vector3 baseEmission{0.5f, 1, 2};
        const auto render = [&](math::Vector4 screen, math::Vector4 traced, float intensity = 1,
                                bool screenEnabled = true, bool tracedEnabled = true, bool resolveEnabled = true,
                                math::Vector3 emissive = math::Vector3{0.5f, 1, 2}, float roughness = 0.25f, float metallic = 0,
                                float glassMarker = 0, float resolveModeOverride = -1) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            const auto clear = [&](auto target, math::Vector4 value) {
                device.SetRenderTarget(target, resources);
                device.Clear(value);
            };
            clear(material, {0.5f, 0.25f, 0.75f, roughness});
            clear(normals, {0.5f, 0.5f, 1, metallic});
            clear(emission, {emissive.x, emissive.y, emissive.z, glassMarker});
            clear(ray, traced);
            clear(ssr, screen);
            m_allowHdrCubeClearMetadataWarning = true;
            for (uint32_t face = 0; face < 6; ++face) {
                device.SetRenderTargetFace(environment, face, 0, resources);
                device.Clear({4, 4, 4, 1});
            }
            post.reflectionResolveEnabled = resolveModeOverride >= 0 ? resolveModeOverride : (resolveEnabled ? 1.0f : 0.0f);
            post.reflectionSsrEnabled = screenEnabled ? 1.0f : 0.0f;
            post.rayReflectionEnabled = tracedEnabled ? 1.0f : 0.0f;
            advanced.ssrIntensity = intensity;
            resources.Update(frameCB, &frame, sizeof(frame));
            resources.Update(lightCB, &light, sizeof(light));
            resources.Update(shadowCB, &shadow, sizeof(shadow));
            resources.Update(postCB, &post, sizeof(post));
            resources.Update(advancedCB, &advanced, sizeof(advanced));
            clear(hdr, {});
            device.SetViewport(0, 0, extent, extent);
            renderer::DrawCall draw;
            draw.shader = shader;
            draw.pipelineState = state;
            draw.vertexCount = 3;
            draw.constantBuffers[0] = frameCB;
            draw.constantBuffers[3] = lightCB;
            draw.constantBuffers[4] = shadowCB;
            draw.constantBuffers[5] = postCB;
            draw.constantBuffers[8] = advancedCB;
            draw.textures[3] = resources.RenderTargets().GetColorTexture(emission, 0);
            draw.textures[5] = resources.RenderTargets().GetColorTexture(material, 0);
            draw.textures[6] = resources.RenderTargets().GetColorTexture(normals, 0);
            draw.textures[7] = depth;
            draw.textures[16] = draw.textures[17] = resources.RenderTargets().GetCubemapTexture(environment);
            draw.textures[18] = brdf;
            if (tracedEnabled) {
                draw.textures[20] = resources.RenderTargets().GetColorTexture(ray, 0);
            }
            if (screenEnabled) {
                draw.textures[23] = resources.RenderTargets().GetColorTexture(ssr, 0);
            }
            device.Submit(draw, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            m_allowHdrCubeClearMetadataWarning = false;
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(hdr, resources, pixels, width, height));
            EXPECT_EQ(width, extent);
            EXPECT_EQ(height, extent);
            if (pixels.size() != extent * extent * 4u) {
                ADD_FAILURE() << "Specular resolve HDR readback failed";
                return math::Vector3{};
            }
            const size_t offset = (2u * extent + 2u) * 4u;
            EXPECT_NEAR(pixels[offset + 3], 1, 0.001f);
            return math::Vector3{pixels[offset], pixels[offset + 1], pixels[offset + 2]};
        };
        const math::Vector4 screen{0.25f, 0.5f, 0.75f, 1}, traced{0.125f, 0.375f, 1, 1};
        const math::Vector3 screenRgb{screen.x, screen.y, screen.z}, rayRgb{traced.x, traced.y, traced.z};
        light.lightIntensity = 0;
        const auto diffuseAndEmission = render({}, {0, 0, 0, 1});
        light.lightIntensity = 1;
        const auto base = render({}, {0, 0, 0, 1});
        const auto legacyBaseline = render({}, {}, 0, false, false, false);
        // F0=0.04、一様な放射輝度 4 のキューブ、倍率だけの LUT で 0.16。対象視点のフレネル 5 乗項は半精度の分解能未満。
        const math::Vector3 baselineSpecular{0.16f, 0.16f, 0.16f};
        EXPECT_GT(base.x - diffuseAndEmission.x, 0.05f);
        EXPECT_VEC3_NEAR(legacyBaseline, (base + baselineSpecular), 0.01f);
        EXPECT_VEC3_NEAR(render({}, {}), legacyBaseline, 0.01f);
        EXPECT_VEC3_NEAR(render({}, {0, 0, 0, 1}), base, 0.01f);
        EXPECT_VEC3_NEAR(render({0, 0, 0, 1}, traced), base, 0.01f);
        EXPECT_VEC3_NEAR(render(screen, traced), (base + screenRgb), 0.01f);
        EXPECT_VEC3_NEAR(render({screen.x, screen.y, screen.z, 0.25f}, traced),
            (base + screenRgb * 0.25f + rayRgb * 0.75f), 0.01f);
        EXPECT_VEC3_NEAR(render({screen.x, screen.y, screen.z, 0.25f}, {}),
            (base + screenRgb * 0.25f + baselineSpecular * 0.75f), 0.01f);
        EXPECT_VEC3_NEAR(render(screen, traced, 0.25f), render({screen.x, screen.y, screen.z, 0.25f}, traced), 0.01f);
        EXPECT_VEC3_NEAR(render(screen, traced, 1, false), (base + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(render({screen.x, screen.y, screen.z, 0.25f}, traced, 1, true, false),
            (base + screenRgb * 0.25f + baselineSpecular * 0.75f), 0.01f);
        EXPECT_VEC3_NEAR(render(screen, traced, 0), (base + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(render({screen.x, screen.y, screen.z, -1}, traced), (base + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(render({screen.x, screen.y, screen.z, 2}, traced), (base + screenRgb), 0.01f);
        const float invalid = std::numeric_limits<float>::quiet_NaN();
        EXPECT_VEC3_NEAR(render({invalid, screen.y, screen.z, 1}, traced), (base + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(render(screen, {invalid, traced.y, traced.z, 1}, 0), legacyBaseline, 0.01f);
        EXPECT_VEC3_NEAR(render(screen, traced, invalid), (base + rayRgb), 0.01f);
        // HDR は ACES の前で読む。SSR の確信度が完全でも部分的でも、発光の変更分を全量加算し、照明全体を補間しない。
        const math::Vector3 extraEmission{0.25f, 0.5f, 1};
        for (float confidence : {0.25f, 1.0f}) {
            const math::Vector4 sampled{screen.x, screen.y, screen.z, confidence};
            EXPECT_VEC3_NEAR(render(sampled, traced, 1, true, true, true, baseEmission + extraEmission),
                (render(sampled, traced) + extraEmission), 0.01f);
        }
        const auto renderMirror = [&](math::Vector4 sampled, math::Vector4 raySample,
            bool tracedEnabled = true, float intensity = 1) {
            return render(sampled, raySample, intensity, true, tracedEnabled, true, baseEmission, 0.045f, 1);
        };
        const auto mirrorBase = renderMirror({}, {0, 0, 0, 1});
        const auto mirrorIbl = renderMirror({}, {}, false);
        // 一様な放射輝度 4 のキューブと倍率だけの LUT は、完全な金属面に albedo*4 を与える。直接光と発光は mirrorBase に残す。
        const math::Vector3 mirrorSpecular{2, 1, 3};
        EXPECT_VEC3_NEAR(mirrorIbl, (mirrorBase + mirrorSpecular), 0.01f);
        EXPECT_VEC3_NEAR(renderMirror(screen, traced), (mirrorBase + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(renderMirror(screen, {0, 0, 0, 1}), mirrorBase, 0.01f);
        EXPECT_VEC3_NEAR(renderMirror(screen, {}), mirrorIbl, 0.01f);
        EXPECT_VEC3_NEAR(renderMirror(screen, traced, false), (mirrorBase + screenRgb), 0.01f);
        EXPECT_VEC3_NEAR(renderMirror({screen.x, screen.y, screen.z, 0.25f}, traced),
            (mirrorBase + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(renderMirror(screen, traced, true, 0.25f), (mirrorBase + rayRgb), 0.01f);
        EXPECT_VEC3_NEAR(renderMirror({screen.x, screen.y, screen.z, 0.25f}, {}, false),
            (mirrorBase + screenRgb * 0.25f + mirrorSpecular * 0.75f), 0.01f);
        EXPECT_VEC3_NEAR(render(screen, traced, 1, true, true, false, baseEmission, 0.045f, 1),
            (mirrorBase + rayRgb), 0.01f);
        // 方針のしきい値に隣接する RGBA16F 表現値を用い、クリア時の量子化で境界を越えないことを保証する。
        struct PolicyBoundary {
            float roughness, metallic;
            bool preferRay;
        };
        for (const auto boundary : {PolicyBoundary{0.2498779296875f, 0.900390625f, true},
                 PolicyBoundary{0.25f, 1, true},
                 PolicyBoundary{0.250244140625f, 1, false},
                 PolicyBoundary{0.1f, 1, true},
                 PolicyBoundary{0.2f, 1, true},
                 PolicyBoundary{0.045f, 0.89990234375f, false},
                 PolicyBoundary{0.1f, 0.6f, false},
                 PolicyBoundary{0.045f, 0, false}}) {
            SCOPED_TRACE(boundary.roughness);
            SCOPED_TRACE(boundary.metallic);
            const auto materialBase = render({}, {0, 0, 0, 1}, 1, true, true, true,
                baseEmission, boundary.roughness, boundary.metallic);
            EXPECT_VEC3_NEAR(render(screen, traced, 1, true, true, true, baseEmission,
                boundary.roughness, boundary.metallic),
                (materialBase + (boundary.preferRay ? rayRgb : screenRgb)), 0.01f);
        }
        const auto glassRender = [&](math::Vector4 sampled, float marker = 1,
            bool enabled = true, math::Vector3 glow = math::Vector3{0.5f, 1, 2}, float mode = 1) {
            return render(screen, sampled, 1, true, enabled, true, glow, 0.015f, 0, marker, mode);
        };
        // 誘電体の全放射輝度はラスタ照明全体を置き換える。SSR の確信度、発光、IBL でエネルギーを二重加算しない。
        const math::Vector4 glassSample{0.125f, 0.375f, 1, 2};
        EXPECT_VEC3_NEAR(glassRender(glassSample), rayRgb, 0.001f);
        light.lightIntensity = 50;
        advanced.iblIntensity = 20;
        EXPECT_VEC3_NEAR(glassRender(glassSample, 1, true, {32, 16, 8}), rayRgb, 0.001f);
        EXPECT_VEC3_NEAR(glassRender({0, 0, 0, 2}), math::Vector3{}, 0.001f);
        const auto glassFallback = glassRender({}, 1, false);
        EXPECT_VEC3_NEAR(glassRender(glassSample, 1, false), glassFallback, 0.01f);
        EXPECT_VEC3_NEAR(glassRender({invalid, 0, 0, 2}), glassFallback, 0.01f);
        // 初期媒質が確定していれば不透明な終端にも全放射輝度を公開する。marker0 は通常の kind1 鏡面応答で扱わない。
        EXPECT_VEC3_NEAR(glassRender(glassSample, 0), rayRgb, 0.001f);
        EXPECT_VEC3_NEAR(glassRender(glassSample, 0, true, {32, 16, 8}), rayRgb, 0.001f);
        EXPECT_VEC3_NEAR(glassRender({0, 0, 0, 2}, 0), math::Vector3{}, 0.001f);
        const auto insideOpaqueFallback = glassRender({}, 0, false);
        // 現在のラスタ受光面を置き換えるには現在の実行記録フラグが必要。古い全放射輝度テクスチャは使わない。
        EXPECT_VEC3_NEAR(glassRender(glassSample, 0, false), insideOpaqueFallback, 0.01f);
        EXPECT_VEC3_NEAR(glassRender({invalid, 0, 0, 2}, 0), glassRender({}, 0), 0.01f);
        EXPECT_VEC3_NEAR(glassRender({-1, 0, 0, 2}, 0), glassRender({}, 0), 0.01f);
        // 非対応の誘電体 marker2 は、現在の実行記録があっても全放射輝度を受け入れない。
        EXPECT_VEC3_NEAR(glassRender(glassSample, 2), glassRender({}, 2), 0.01f);
        EXPECT_VEC3_NEAR(glassRender(glassSample, 1, true, {8, 4, 2}, 2), math::Vector3{}, 0.001f);
        EXPECT_VEC3_NEAR(glassRender({}, 2, false, {8, 4, 2}, 2), math::Vector3{}, 0.001f);
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 古い SSR 実行記録を拒否し、以前の結果を再公開しない。
TEST_F(DeferredEmissionTest, RejectsStaleSsrReceiptBeforePublishingAnOldResult)
{
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        auto& postProcessRes = resources.Lifetime().AcquireOwnedSystem<renderer::PostProcessResources>();
        auto& commonRes = resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>();
        renderer::RenderViewResources view;
        postProcessRes.ssrShader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
            / "PostProcess/Reflections/SSR.cs.hlsl").generic_string());
        const auto ssrResult = resources.RenderTargets().CreateComputeTexture(1, 1); // SSR の結果はグラフの一時資源。論理名へ束縛して渡す。
        commonRes.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        view.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
        const auto gbuffer = resources.RenderTargets().Create(1, 1, renderer::CameraDepthTargetDesc(2));
        const auto hdr = resources.RenderTargets().Create(1, 1, renderer::CameraDepthTargetDesc(1));
        ASSERT_TRUE(postProcessRes.ssrShader && ssrResult && commonRes.frameCB
            && view.advancedGraphicsCB && postProcessRes.postprocCB && gbuffer && hdr);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        settings.ssr.enabled = true;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, {}, ~0u}};
        context.width = context.height = 1;
        context.viewResources = &view;
        context.externalReflectionResolvePlanned = context.ssrPassPlanned = true;
        context.resourceRegistry.BindTarget(renderer::resname::GBUFFER, gbuffer);
        context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
        context.resourceRegistry.BindTexture(renderer::resname::SSR_RESULT, ssrResult);
        renderer::SSRPass ssrPass;
        renderer::IRenderPass& pass = ssrPass;
        renderer::PassBuilder builder;
        pass.Setup(builder, context);
        renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
        context.passResources = &passResources;
        renderer::RenderPassOutputs ssrOutputs;
        // 入力はすべて有効だが、閉じた物理フレームではディスパッチの実行記録を生成できない。
        context.Res().Blackboard(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED) = true;
        fbzz::renderer_test::ExecutePassOutsideGraph(pass, context, ssrOutputs);
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED));
        context.resourceRegistry.BindTarget(renderer::resname::HDR, {});
        context.Res().Blackboard(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED) = true;
        fbzz::renderer_test::ExecutePassOutsideGraph(pass, context, ssrOutputs);
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED));
        context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
        resources.Release(commonRes.frameCB);
        context.Res().Blackboard(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED) = true;
        fbzz::renderer_test::ExecutePassOutsideGraph(pass, context, ssrOutputs);
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED));
        context.passResources = nullptr;
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

/// @brief 材質に依存しない確信度とモード別の検証で、重み付き SSR を生成する。
TEST_F(DeferredEmissionTest, ProducesWeightedSsrWithMaterialIndependentConfidenceAndModeSpecificValidation)
{
    constexpr uint32_t extent = 32;
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    {
        renderer::ResourceManager resources(device);
        const auto shaderRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        auto shader = resources.Shaders().Load((shaderRoot / "PostProcess/Reflections/SSR.cs.hlsl").generic_string());
        const auto plainShader = resources.Shaders().Load((shaderRoot / "PostProcess/Reflections/SSRPlain.cs.hlsl").generic_string());
        const auto copy = resources.Shaders().Load((shaderRoot / "PostProcess/Color/CopyColor.hlsl").generic_string());
        const renderer::RenderTargetDesc description{1, renderer::Format::RGBA16F, false};
        const auto hdr = resources.RenderTargets().Create(extent, extent, description);
        const auto material = resources.RenderTargets().Create(extent, extent, description);
        const auto normals = resources.RenderTargets().Create(extent, extent, description);
        const auto target = resources.RenderTargets().Create(extent, extent, description);
        const auto output = resources.RenderTargets().CreateComputeTexture(extent, extent);
        const auto glassMarkers = resources.RenderTargets().Create(extent, extent, description);
        const auto glassMarkerSource = resources.RenderTargets().Create(1, 1, description);
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(shader && plainShader && copy && hdr && material && normals && target && output && glassMarkers && glassMarkerSource && state);
        renderer::Camera camera;
        camera.m_projection = renderer::ProjectionMode::Orthographic;
        camera.m_position = {};
        camera.m_orthoHeight = 4;
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 10;
        const auto frame = renderer::MakeCameraFrameCB(camera, 0, 0);
        renderer::AdvancedGraphicsCB advanced{};
        advanced.ssrMaxDistance = 3;
        advanced.ssrThickness = 0.15f;
        advanced.ssrSteps = 64;
        advanced.ssrIntensity = 1;
        const auto frameCB = resources.Buffers().CreateConstant(sizeof(frame));
        const auto advancedCB = resources.Buffers().CreateConstant(sizeof(advanced));
        const auto postCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
        ASSERT_TRUE(frameCB && advancedCB && postCB);
        const auto depthByte = [&](float z) {
            return static_cast<uint8_t>(std::lround((camera.m_far - z) / (camera.m_far - camera.m_near) * 255.0f));
        };
        enum class TargetCase : uint8_t { FRONT_PLANE, BACK_FACE, BACKGROUND, SELF, THICKNESS_GAP };
        const math::Vector3 incident{5, 10, 15};
        const auto render = [&](float metallic, bool unified, uint32_t targetBoundary = 16,
            uint32_t receiverX = 8, math::Vector3 source = math::Vector3{5, 10, 15},
            TargetCase targetCase = TargetCase::FRONT_PLANE, float roughness = 0.045f,
            float thickness = 0.15f, float intensity = 1, float maxDistance = 3,
            float receiverGlassMarker = 0, float targetGlassMarker = 0) {
            std::array<uint8_t, extent * extent * 4> sceneDepthPixels{};
            for (uint32_t y = 0; y < extent; ++y) {
                for (uint32_t x = 0; x < extent; ++x) {
                    const size_t offset = (y * extent + x) * 4;
                    // カメラに面した別の対象は z=3.1898-(4/3)*(worldX-worldXAtBoundary)。法線 (-.8,0,-.6) が反射レイを向き、距離 3 以内でレイが届く。
                    const float targetZ = 3.1898f - static_cast<float>(static_cast<int>(x) - static_cast<int>(targetBoundary)) / 6.0f;
                    const uint8_t targetDepth = targetCase == TargetCase::BACKGROUND ? 0
                        : depthByte(targetCase == TargetCase::THICKNESS_GAP ? 2.4f : targetZ);
                    sceneDepthPixels[offset] = sceneDepthPixels[offset + 1] = sceneDepthPixels[offset + 2]
                        = x < targetBoundary || targetCase == TargetCase::SELF ? depthByte(3) : targetDepth;
                    sceneDepthPixels[offset + 3] = 255;
                }
            }
            const auto sceneDepth = resources.Textures().Create(sceneDepthPixels.data(), extent, extent);
            EXPECT_TRUE(sceneDepth);
            const uint8_t targetNormalPixels[] = {
                static_cast<uint8_t>(targetCase == TargetCase::BACK_FACE ? 230 : 26), 128,
                static_cast<uint8_t>(targetCase == TargetCase::BACK_FACE ? 204 : 51), 255};
            const auto targetNormal = resources.Textures().Create(targetNormalPixels, 1, 1);
            EXPECT_TRUE(targetNormal);
            renderer::PostProcCB post{};
            post.reflectionResolveEnabled = post.reflectionSsrEnabled = unified ? 1.0f : 0.0f;
            advanced.ssrSteps = targetCase == TargetCase::THICKNESS_GAP ? 1 : 64;
            advanced.ssrThickness = thickness;
            advanced.ssrIntensity = intensity;
            advanced.ssrMaxDistance = maxDistance;
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            device.SetViewport(0, 0, extent, extent);
            device.SetRenderTarget(hdr, resources);
            device.Clear({source.x, source.y, source.z, 1});
            device.SetRenderTarget(glassMarkerSource, resources);
            device.Clear({0, 0, 0, targetGlassMarker});
            device.SetRenderTarget(glassMarkers, resources);
            device.Clear({0, 0, 0, receiverGlassMarker});
            device.SetViewport(targetBoundary, 0, extent - targetBoundary, extent);
            renderer::DrawCall fillMarker;
            fillMarker.shader = copy;
            fillMarker.pipelineState = state;
            fillMarker.vertexCount = 3;
            fillMarker.textures[5] = resources.RenderTargets().GetColorTexture(glassMarkerSource, 0);
            device.Submit(fillMarker, resources);
            device.SetViewport(0, 0, extent, extent);
            device.SetRenderTarget(material, resources);
            device.Clear({0.2f, 0.4f, 0.8f, roughness});
            // 本来の対象では受光面で N.z=-3/4。SELF は Raster の粗い自己ヒットを再現し、Hybrid で棄却される。
            device.SetRenderTarget(normals, resources);
            device.Clear(targetCase == TargetCase::SELF ? math::Vector4{0.9f, 0.5f, 0.2f, metallic}
                : math::Vector4{(std::sqrt(7.0f) / 4.0f + 1) * 0.5f, 0.5f, 0.125f, metallic});
            if (targetCase != TargetCase::SELF) {
                device.SetViewport(targetBoundary, 0, extent - targetBoundary, extent);
                renderer::DrawCall fillTarget;
                fillTarget.shader = copy;
                fillTarget.pipelineState = state;
                fillTarget.vertexCount = 3;
                fillTarget.textures[5] = targetNormal;
                device.Submit(fillTarget, resources);
                device.SetViewport(0, 0, extent, extent);
            }
            device.SetRenderTarget({}, resources);
            resources.Update(frameCB, &frame, sizeof(frame));
            resources.Update(advancedCB, &advanced, sizeof(advanced));
            resources.Update(postCB, &post, sizeof(post));
            renderer::ComputeCall dispatch;
            dispatch.shader = shader;
            dispatch.constantBuffers[0] = frameCB;
            dispatch.constantBuffers[5] = postCB;
            dispatch.constantBuffers[8] = advancedCB;
            dispatch.srvInputs[0] = resources.RenderTargets().GetColorTexture(material, 0);
            dispatch.srvInputs[5] = resources.RenderTargets().GetColorTexture(hdr, 0);
            dispatch.srvInputs[6] = resources.RenderTargets().GetColorTexture(normals, 0);
            dispatch.srvInputs[7] = dispatch.srvInputs[25] = sceneDepth;
            dispatch.srvInputs[22] = resources.RenderTargets().GetColorTexture(glassMarkers, 0);
            dispatch.uavOutputs[3] = output;
            dispatch.dispatchX = dispatch.dispatchY = extent / 8;
            EXPECT_TRUE(device.TryDispatch(dispatch, resources));
            device.SetRenderTarget(target, resources);
            renderer::DrawCall draw;
            draw.shader = copy;
            draw.pipelineState = state;
            draw.vertexCount = 3;
            draw.textures[5] = output;
            device.Submit(draw, resources);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(target, resources, pixels, width, height));
            EXPECT_EQ(width, extent);
            EXPECT_EQ(height, extent);
            if (pixels.size() != extent * extent * 4u) {
                ADD_FAILURE() << "SSR adapter readback failed";
                return math::Vector4{};
            }
            const size_t offset = (16u * extent + receiverX) * 4u;
            return math::Vector4{pixels[offset], pixels[offset + 1], pixels[offset + 2], pixels[offset + 3]};
        };
        // CPU の Schlick 参照値はシェーダーの実装から独立する。誤差は半精度の材質・法線の保存分だけを許容する。
        const float fifthPower = 1.0f / 1024.0f;
        const float dielectricFresnel = 0.04f + 0.96f * fifthPower;
        const auto dielectric = render(0, true);
        EXPECT_NEAR(dielectric.x, incident.x * dielectricFresnel, 0.003f);
        EXPECT_NEAR(dielectric.y, incident.y * dielectricFresnel, 0.005f);
        EXPECT_NEAR(dielectric.z, incident.z * dielectricFresnel, 0.008f);
        // ポイントサンプルした UNORM 深度の量子化で小さな非ゼロの距離が残る。確信度は 1 に近いが完全交差として扱わない。
        EXPECT_GT(dielectric.w, 0.98f);
        EXPECT_LE(dielectric.w, 1);
        const auto metallic = render(1, true);
        EXPECT_NEAR(metallic.x, incident.x * (0.2f + 0.8f * fifthPower), 0.005f);
        EXPECT_NEAR(metallic.y, incident.y * (0.4f + 0.6f * fifthPower), 0.01f);
        EXPECT_NEAR(metallic.z, incident.z * (0.8f + 0.2f * fifthPower), 0.02f);
        EXPECT_NEAR(metallic.w, dielectric.w, 0.001f);
        const auto edge = render(0, true, 29, 24);
        EXPECT_GT(edge.w, 0);
        EXPECT_LT(edge.w, 0.5f);
        EXPECT_NEAR(edge.x, dielectric.x, 0.003f);
        EXPECT_NEAR(edge.y, dielectric.y, 0.005f);
        EXPECT_NEAR(edge.z, dielectric.z, 0.008f);
        const auto black = render(0, true, 16, 8, {});
        EXPECT_FLOAT_EQ(black.x, 0);
        EXPECT_FLOAT_EQ(black.y, 0);
        EXPECT_FLOAT_EQ(black.z, 0);
        EXPECT_NEAR(black.w, dielectric.w, 0.001f);
        // IBL 無効時、Raster の符号付き差分はフレネルで重み付けした入射放射輝度に幾何学的な確信度を掛けた値。
        /// @see Docs/design/graphics-quality.md 不透明の鏡面反射。
        const auto raster = render(0, false);
        EXPECT_NEAR(raster.w, 1.0f, 0.001f);
        EXPECT_NEAR(raster.x, incident.x * dielectricFresnel, 0.003f);
        EXPECT_NEAR(raster.y, incident.y * dielectricFresnel, 0.005f);
        EXPECT_NEAR(raster.z, incident.z * dielectricFresnel, 0.008f);
        const auto rasterMetallic = render(1, false);
        EXPECT_NEAR(rasterMetallic.w, raster.w, 0.001f);
        EXPECT_NEAR(rasterMetallic.x, incident.x * (0.2f + 0.8f * fifthPower), 0.005f);
        EXPECT_NEAR(rasterMetallic.y, incident.y * (0.4f + 0.6f * fifthPower), 0.01f);
        EXPECT_NEAR(rasterMetallic.z, incident.z * (0.8f + 0.2f * fifthPower), 0.02f);
        const auto rasterEdge = render(0, false, 29, 24);
        EXPECT_GT(rasterEdge.w, 0);
        EXPECT_LT(rasterEdge.w, 0.5f);
        EXPECT_NEAR(rasterEdge.x, incident.x * dielectricFresnel * rasterEdge.w, 0.003f);
        EXPECT_NEAR(rasterEdge.y, incident.y * dielectricFresnel * rasterEdge.w, 0.005f);
        EXPECT_NEAR(rasterEdge.z, incident.z * dielectricFresnel * rasterEdge.w, 0.008f);
        for (float marker : {1.0f, 2.0f}) {
            SCOPED_TRACE(marker);
            const auto receiverGlass = render(0, true, 16, 8, incident, TargetCase::FRONT_PLANE,
                0.045f, 0.15f, 1, 3, marker, 0);
            const auto targetGlass = render(0, true, 16, 8, incident, TargetCase::FRONT_PLANE,
                0.045f, 0.15f, 1, 3, 0, marker);
            for (const auto rejected : {receiverGlass, targetGlass}) {
                EXPECT_FLOAT_EQ(rejected.x, 0);
                EXPECT_FLOAT_EQ(rejected.y, 0);
                EXPECT_FLOAT_EQ(rejected.z, 0);
                EXPECT_FLOAT_EQ(rejected.w, 0);
            }
        }
        for (const TargetCase falseHit : {TargetCase::SELF, TargetCase::BACK_FACE,
                TargetCase::BACKGROUND, TargetCase::THICKNESS_GAP}) {
            SCOPED_TRACE(static_cast<uint32_t>(falseHit));
            const auto rejected = render(0, true, 16, 8, incident, falseHit);
            EXPECT_FLOAT_EQ(rejected.x, 0);
            EXPECT_FLOAT_EQ(rejected.y, 0);
            EXPECT_FLOAT_EQ(rejected.z, 0);
            EXPECT_FLOAT_EQ(rejected.w, 0);
            const auto rasterCandidate = render(0, false, 16, 8, incident, falseHit);
            if (falseHit == TargetCase::SELF || falseHit == TargetCase::BACK_FACE) {
                // Raster は粗いヒット判定を維持し、重み付き RGB と材質に依存しない確信度を公開する。
                const float remaining = falseHit == TargetCase::SELF ? 0.4f : 0.25f;
                const float rasterFresnel = 0.04f + 0.96f * remaining * remaining * remaining * remaining * remaining;
                EXPECT_GT(rasterCandidate.w, 0.01f);
                EXPECT_NEAR(rasterCandidate.x, incident.x * rasterFresnel * rasterCandidate.w, 0.003f);
                EXPECT_NEAR(rasterCandidate.y, incident.y * rasterFresnel * rasterCandidate.w, 0.005f);
                EXPECT_NEAR(rasterCandidate.z, incident.z * rasterFresnel * rasterCandidate.w, 0.008f);
            } else {
                EXPECT_FLOAT_EQ(rasterCandidate.x, 0);
                EXPECT_FLOAT_EQ(rasterCandidate.y, 0);
                EXPECT_FLOAT_EQ(rasterCandidate.z, 0);
                EXPECT_FLOAT_EQ(rasterCandidate.w, 0);
            }
        }
        // 水域もライトプローブも結び付けなければ、その計算を省いた版も同じ値になる。
        const auto fullShader = shader;
        shader = plainShader;
        for (const auto& [reduced, full] : {std::pair{render(0, true), dielectric}, std::pair{render(0, false), raster},
                 std::pair{render(1, false), rasterMetallic}, std::pair{render(0, false, 29, 24), rasterEdge}}) {
            EXPECT_NEAR(reduced.x, full.x, 0.001f);
            EXPECT_NEAR(reduced.y, full.y, 0.001f);
            EXPECT_NEAR(reduced.z, full.z, 0.001f);
            EXPECT_NEAR(reduced.w, full.w, 0.001f);
        }
        shader = fullShader;
        // Raster は粗さ 0.35 で信頼度が 0 になる。境のすぐ下ではまだ反射が残り、すぐ上からはレイを進めない。
        for (float roughness : {0.25f, 0.34f, 0.36f, 0.5f}) {
            SCOPED_TRACE(roughness);
            const auto rejected = render(0, true, 16, 8, incident, TargetCase::FRONT_PLANE, roughness);
            EXPECT_FLOAT_EQ(rejected.x, 0);
            EXPECT_FLOAT_EQ(rejected.y, 0);
            EXPECT_FLOAT_EQ(rejected.z, 0);
            EXPECT_FLOAT_EQ(rejected.w, 0);
            const auto rasterRough = render(0, false, 16, 8, incident, TargetCase::FRONT_PLANE, roughness);
            if (roughness < 0.35f) {
                EXPECT_GT(rasterRough.w, 0);
                EXPECT_LT(rasterRough.w, raster.w);
                EXPECT_NEAR(rasterRough.x, incident.x * dielectricFresnel * rasterRough.w, 0.003f);
                EXPECT_NEAR(rasterRough.y, incident.y * dielectricFresnel * rasterRough.w, 0.005f);
                EXPECT_NEAR(rasterRough.z, incident.z * dielectricFresnel * rasterRough.w, 0.008f);
            } else {
                EXPECT_FLOAT_EQ(rasterRough.x, 0);
                EXPECT_FLOAT_EQ(rasterRough.y, 0);
                EXPECT_FLOAT_EQ(rasterRough.z, 0);
                EXPECT_FLOAT_EQ(rasterRough.w, 0);
            }
        }
        const float invalid = std::numeric_limits<float>::quiet_NaN();
        const float infinite = std::numeric_limits<float>::infinity();
        for (float thickness : {0.0f, -0.1f, invalid, infinite}) {
            SCOPED_TRACE(thickness);
            const auto rejected = render(0, true, 16, 8, incident, TargetCase::FRONT_PLANE, 0.045f, thickness);
            EXPECT_FLOAT_EQ(rejected.x, 0);
            EXPECT_FLOAT_EQ(rejected.y, 0);
            EXPECT_FLOAT_EQ(rejected.z, 0);
            EXPECT_FLOAT_EQ(rejected.w, 0);
        }
        for (float setting : {invalid, infinite}) {
            SCOPED_TRACE(setting);
            const auto invalidIntensity = render(0, true, 16, 8, incident, TargetCase::FRONT_PLANE, 0.045f, 0.15f, setting);
            const auto invalidDistance = render(0, true, 16, 8, incident, TargetCase::FRONT_PLANE, 0.045f, 0.15f, 1, setting);
            for (const auto value : {invalidIntensity, invalidDistance}) {
                EXPECT_FLOAT_EQ(value.x, 0);
                EXPECT_FLOAT_EQ(value.y, 0);
                EXPECT_FLOAT_EQ(value.z, 0);
                EXPECT_FLOAT_EQ(value.w, 0);
            }
        }
        resources.Lifetime().Reset();
    }
    device.Shutdown();
}

}
}
