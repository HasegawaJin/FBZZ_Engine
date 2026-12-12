/// @file    RayRenderPlanTests.cpp
/// @brief   Engine をリンクせず明示選択の RT パイプラインと GPU 描画を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include "Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp"
#include "Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp"
#include <TestKit/TestKit.hpp>
#include "../../Fixtures/RayTracingViewExtensions.hpp"
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/RaySceneDeviceFixture.hpp"
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/RayTracing/PathTracing/PathTracingPipeline.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionPipeline.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionReconstructionResources.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/RHI/Resources/AccelerationStructure.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassInjectionPoint.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Core/Logger/ILogSink.hpp>
#include <cstdio>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {
class RayRenderPlanTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        ASSERT_EQ(GetModuleHandleW(L"FBZZEngine.dll"), nullptr);
        ASSERT_EQ(GetModuleHandleW(L"FBZZPhysics.dll"), nullptr);
        ASSERT_EQ(GetModuleHandleW(L"FBZZFluid.dll"), nullptr);
    }
};

/// @brief Hybrid の画面空間優先の上書きが現在の実行記録とビューごとの独立性を保つ。
TEST_F(RayRenderPlanTest, HybridScreenFirstOverridesKeepCurrentReceiptsAndIndependentViews)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct DiagnosticSink : core::ILogSink {
        uint32_t failures = 0;
        DiagnosticSink() { core::Logger::AddSink(this); }
        ~DiagnosticSink() { core::Logger::RemoveSink(this); }
        void OnLog(const core::LogEntry& entry) override {
            if (entry.message.find("  [WARNING] (id=") == std::string::npos
                && entry.message.find("  [ERROR] (id=") == std::string::npos
                && entry.message.find("  [CORRUPTION] (id=") == std::string::npos) return;
            // 空のビューのクリアに最適化クリア値がない場合がある。既知の性能警告 id820 だけを除外する。
            if (entry.message.find("  [WARNING] (id=820) ID3D12CommandList::ClearRenderTargetView: The application did not pass any clear value")
                != std::string::npos) return;
            ++failures;
            std::fprintf(stderr, "%s\n", entry.message.c_str());
        }
    } diagnostics;
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"Hybrid screen-first graph", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 32, 32);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    if (!device.GetCapabilities().inlineRayQuery) {
        GTEST_SKIP() << "Inline ray queries are unavailable";
    }
    {
        renderer::ResourceManager resources(device);
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
        rendering.SetExperimentalFeaturesEnabled(true);
        auto& shared = fbzz::renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        renderer::RegisterRayTracingShared(shared);
        auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
        auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::ShadowResources>(resources);
        auto& deferredRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::DeferredResources>(resources);
        shared.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        shared.objectCB = resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
        shared.lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
        shadowRes.shadowCB = resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
        shadowRes.punctualShadowCB = resources.Buffers().CreateConstant(sizeof(renderer::PunctualShadowConstantsCB));
        shared.defaultPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        shared.postprocPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        shadowRes.shadowMapRT.Ensure(resources, 1, 1, 0);
        shadowRes.punctualShadowRT.Ensure(resources, 1, 1, 0);
        shadowRes.lightCookieRT.Ensure(resources, renderer::kLightCookieAtlasWidth,
            renderer::kLightCookieAtlasHeight);
        ASSERT_TRUE(shadowRes.shadowMapRT.IsValid() && shadowRes.punctualShadowRT.IsValid()
            && shadowRes.lightCookieRT.IsValid());
        const std::string shaderRoot = FBZZ_GRAPHICS_SHADER_ROOT;
        deferredRes.gbufferShader = resources.Shaders().Load(shaderRoot + "/Pipeline/Deferred/GBuffer.hlsl");
        shared.depthCopyShader = resources.Shaders().Load(shaderRoot + "/Pipeline/Deferred/DepthCopy.hlsl");
        deferredRes.deferredLightingShader = resources.Shaders().Load(shaderRoot + "/Pipeline/Deferred/DeferredLighting.hlsl");
        postProcessRes.ssrShader = resources.Shaders().Load(shaderRoot + "/PostProcess/Reflections/SSR.cs.hlsl");
        renderer::RayTracingShared(shared).reflectionShader = resources.Shaders().Load(shaderRoot + "/RayTracing/RayReflection.cs.hlsl");
        postProcessRes.compositeShader = resources.Shaders().Load(shaderRoot + "/PostProcess/Color/Composite.hlsl");
        ASSERT_TRUE(deferredRes.gbufferShader.IsValid() && shared.depthCopyShader.IsValid()
            && deferredRes.deferredLightingShader.IsValid() && postProcessRes.ssrShader.IsValid()
            && renderer::RayTracingShared(shared).reflectionShader.IsValid() && postProcessRes.compositeShader.IsValid());
        renderer::RenderSettings settings;
        settings.plan.pipeline = renderer::RenderingPipeline::Deferred;
        settings.modeRequest.mode = renderer::RenderMode::HYBRID;
        settings.modeRequest.rayReflection = true;
        settings.display.renderScale = 1;
        settings.ssr.enabled = true;
        settings.ibl.enabled = settings.shadow.enabled = settings.autoExposure.enabled = false;
        settings.postProcess.fog.enabled = settings.froxelFog.enabled = settings.volumetricLight.enabled = false;
        settings.postProcess.bloom.enabled = false;
        settings.shadow.mapResolution = 1;
        auto secondSettings = settings;
        auto& firstView = rendering.View(60);
        renderer::RegisterRayTracingView(firstView);
        auto& secondView = rendering.View(61);
        renderer::RegisterRayTracingView(secondView);
        const std::array views{&firstView, &secondView};
        const std::array outputs{resources.RenderTargets().Create(8, 8), resources.RenderTargets().Create(8, 8)};
        ASSERT_TRUE(outputs[0].IsValid() && outputs[1].IsValid());
        auto scene = std::make_shared<renderer::RenderInputs>();
        scene->sceneGeneration = 812;
        renderer::Camera camera;
        camera.m_backgroundColor = {0, 0, 0, 1};
        for (uint32_t frame = 0; frame < 7; ++frame) {
            settings.graph.passOverrides.clear();
            if (frame == 1) {
                settings.graph.passOverrides.push_back({"SSR", false});
            }
            if (frame == 2) {
                settings.graph.passOverrides.push_back({"ReflectionSourceLighting", false});
            }
            if (frame == 4) {
                settings.graph.passOverrides.push_back({"DeferredGBuffer", false});
            }
            for (size_t viewIndex = 0; viewIndex < views.size(); ++viewIndex)
                ASSERT_TRUE(rendering.PrepareView(*views[viewIndex], device, outputs[viewIndex],
                    viewIndex == 0 ? settings : secondSettings));
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            for (size_t viewIndex = 0; viewIndex < views.size(); ++viewIndex) {
                SCOPED_TRACE(frame);
                SCOPED_TRACE(viewIndex);
                auto& view = *views[viewIndex];
                renderer::RegisterRayTracingView(view);
                const auto& currentSettings = viewIndex == 0 ? settings : secondSettings;
                rendering.PrepareViewResources(view);
                renderer::RenderViewInputs context{{}, {device, resources, camera, currentSettings,
                    outputs[viewIndex], ~0u}};
                renderer::RenderPassOutputs passOutputs;
                context.experimentalFeaturesEnabled = true;
                context.renderInputs = scene;
                const bool gbufferDisabled = viewIndex == 0 && frame == 4;
                const bool expectedLights = viewIndex == 1 || frame != 5;
                const bool expectedRay = expectedLights && !gbufferDisabled;
                renderer::EditRayLighting(context.Lighting()).complete = expectedLights;
                context.width = context.height = context.outputWidth = context.outputHeight = 8;
                context.chainOutputRT = outputs[viewIndex];
                context.frameStamp = resources.Lifetime().FrameStamp();
                context.Lighting().punctualShadowResolution = 1;
                // SSR パスが省略された場合、Engine が先に設定した有効フラグを引き継がない。
                view.pipeline.Blackboard().Set(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED, true);
                renderer::PrepareAdvancedConstants(context, view, {});
                const auto initial = renderer::PrepareViewRenderPlan(resources, device, currentSettings, view, {shared}, {true, RayTracingRenderExtensions()});
                ASSERT_TRUE(initial.IsValid());
                const auto previousReflectionFrame = renderer::RayTracingView(view).reflection.reconstruction.lastFrameStamp;
                const auto previousReflectionSurface = renderer::RayTracingView(view).reflection.reconstruction.surfaceReadIndex;
                if (frame == 0) {
                    // 拡張を登録しないビュー構築では、RT のパスも計画値も一切入らない。
                    renderer::BuildViewPipeline(view.pipeline, context, view, shared, {});
                    for (const auto& name : view.pipeline.RegisteredPassNames()) {
                        EXPECT_NE(std::string(name).rfind("Ray", 0), 0u) << name;
                    }
                    EXPECT_FALSE(context.specularProvider == renderer::SpecularProvider::RAY_TRACED);
                    EXPECT_FALSE(context.externalReflectionResolvePlanned);
                    EXPECT_FALSE(context.dedicatedViewActive);
                }
                renderer::BuildViewPipeline(view.pipeline, context, view, shared, {}, WithRayTracing());
                ASSERT_EQ(view.renderPlan.effectiveMode, expectedRay
                    ? renderer::RenderMode::HYBRID : renderer::RenderMode::RASTER);
                const bool expectedSsr = viewIndex == 1 || (frame != 1 && frame != 2 && frame != 4);
                EXPECT_TRUE(context.externalReflectionResolvePlanned);
                EXPECT_EQ(context.IsScreenFirstReflectionPlanned(), expectedSsr);
                EXPECT_FALSE(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED));
                ASSERT_TRUE(view.pipeline.Execute(context, passOutputs));
                EXPECT_EQ(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::EXTERNAL_REFLECTION_OUTCOME) != fbzz::renderer::ExternalReflectionOutcome::NOT_RECORDED, expectedRay);
                EXPECT_EQ(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED), expectedSsr);
                if (gbufferDisabled) {
                    // RAW や保存領域が残っていても、停止した生成処理は新しい RT・SSR 結果や履歴を公開しない。
                    EXPECT_NE(resources.Get(renderer::RayTracingView(view).reflection.output), nullptr);
                    EXPECT_FALSE(context.externalReflectionReconstructionPrepared);
                    EXPECT_FALSE(renderer::RayTracingView(view).reflection.reconstruction.historyValid);
                    EXPECT_FALSE(renderer::RayTracingView(view).reflection.reconstruction.rawSucceeded);
                    EXPECT_EQ(renderer::RayTracingView(view).reflection.reconstruction.lastFrameStamp, previousReflectionFrame);
                    EXPECT_EQ(renderer::RayTracingView(view).reflection.reconstruction.surfaceReadIndex, previousReflectionSurface);
                    EXPECT_EQ(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::EXTERNAL_REFLECTION_OUTCOME), fbzz::renderer::ExternalReflectionOutcome::NOT_RECORDED);
                }
                std::vector<std::string> executed;
                for (const auto& profile : view.pipeline.LastReport().profiles) executed.push_back(profile.name);
                const auto find = [&](const char* name) { return std::find(executed.begin(), executed.end(), name); };
                const auto reflection = find("RayReflection"), lighting = find("DeferredLighting");
                ASSERT_NE(lighting, executed.end());
                EXPECT_EQ(find("DeferredGBuffer") != executed.end(), !gbufferDisabled);
                EXPECT_EQ(reflection != executed.end(), expectedRay);
                if (expectedRay) {
                    EXPECT_LT(reflection, lighting);
                }
                EXPECT_EQ(std::count(executed.begin(), executed.end(), "Sky"), 1);
                EXPECT_EQ(std::count(executed.begin(), executed.end(), "VolumetricCloud"), 1);
                EXPECT_LT(lighting, find("VolumetricCloud"));
                EXPECT_EQ(find("SSR") != executed.end(), expectedSsr);
                EXPECT_EQ(find("ReflectionSourceLighting") != executed.end(), expectedSsr);
                if (expectedSsr) {
                    EXPECT_LT(find("ReflectionSourceLighting"), find("Sky"));
                    EXPECT_LT(find("Sky"), find("SSR"));
                    EXPECT_LT(find("SSR"), lighting);
                    if (expectedRay) {
                        EXPECT_LT(find("SSR"), reflection);
                    }
                }
            }
            // SSR の結果はグラフが所有する一時資源で、2 つのビューが同時に持てば別の実体になる。
            const auto firstSsr = firstView.pipeline.Transients().FindTexture(renderer::resname::SSR_RESULT);
            const auto secondSsr = secondView.pipeline.Transients().FindTexture(renderer::resname::SSR_RESULT);
            if (firstSsr.IsValid() && secondSsr.IsValid()) {
                EXPECT_NE(firstSsr, secondSsr);
            }
            device.SetRenderTarget({}, resources);
            device.EndFrame();
        }
    }
    bundle.imguiRenderer.reset();
    device.Shutdown();
    EXPECT_EQ(diagnostics.failures, 0u);
}

/// @brief 別ビューが派生プローブを準備した後も、参照 Path は蓄積を続ける。
TEST_F(RayRenderPlanTest, ReferencePathKeepsAccumulatingAfterAnotherViewPreparesDerivedProbes)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct DiagnosticSink : core::ILogSink {
        uint32_t failures = 0;
        DiagnosticSink() { core::Logger::AddSink(this); }
        ~DiagnosticSink() { core::Logger::RemoveSink(this); }
        void OnLog(const core::LogEntry& entry) override {
            if (entry.message.find("  [WARNING] (id=") == std::string::npos
                && entry.message.find("  [ERROR] (id=") == std::string::npos
                && entry.message.find("  [CORRUPTION] (id=") == std::string::npos) return;
            // 最適化クリア値なしで PathColor ターゲットをクリアする。警告 id820 は性能に関係し、検証の正しさに影響しない。
            if (entry.message.find("  [WARNING] (id=820) ID3D12CommandList::ClearRenderTargetView: The application did not pass any clear value")
                != std::string::npos) return;
            ++failures;
            std::fprintf(stderr, "%s\n", entry.message.c_str());
            std::fflush(stderr);
        }
    } diagnostics;
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"Path view probe regression", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 32, 32);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    device.SetRenderWhenOccluded(true);
    if (!device.GetCapabilities().inlineRayQuery) {
        GTEST_SKIP() << "Inline ray queries are unavailable";
    }
    {
        renderer::ResourceManager resources(device);
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
        rendering.SetExperimentalFeaturesEnabled(true);
        auto& gameView = rendering.View(10);
        renderer::RegisterRayTracingView(gameView);
        auto& sceneView = rendering.View(11);
        renderer::RegisterRayTracingView(sceneView);
        const auto gameOutput = resources.RenderTargets().Create(8, 8);
        const auto sceneOutput = resources.RenderTargets().Create(8, 8);
        const auto probeCube = resources.RenderTargets().CreateCubemap(1);
        const auto probeTexture = resources.RenderTargets().GetCubemapTexture(probeCube);
        ASSERT_TRUE(gameOutput.IsValid() && sceneOutput.IsValid() && probeTexture.IsValid());
        renderer::RenderSettings settings;
        settings.display.renderScale = 1;
        settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
        settings.modeRequest.pathProfile = renderer::PathTracingProfile::REFERENCE;
        settings.ibl.enabled = false;
        settings.postProcess.fog.enabled = false;
        settings.froxelFog.enabled = false;
        settings.volumetricLight.enabled = false;
        settings.postProcess.bloom.enabled = false;
        settings.autoExposure.enabled = false;
        auto sceneSettings = settings;
        sceneSettings.modeRequest.mode = renderer::RenderMode::RASTER;
        ASSERT_TRUE(rendering.PrepareView(gameView, device, gameOutput, settings));
        ASSERT_TRUE(rendering.PrepareView(sceneView, device, sceneOutput, sceneSettings));
        auto& shared = fbzz::renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        renderer::RegisterRayTracingShared(shared);
        auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
        shared.frameCB = resources.Buffers().CreateConstant(256);
        shared.objectCB = resources.Buffers().CreateConstant(256);
        shared.lightCB = resources.Buffers().CreateConstant(256);
        postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
        shared.defaultPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        shared.postprocPSO = shared.defaultPSO;
        const std::string shaderRoot = FBZZ_GRAPHICS_SHADER_ROOT;
        renderer::RayTracingShared(shared).pathShader = resources.Shaders().Load(shaderRoot + "/RayTracing/RayPathTrace.cs.hlsl");
        renderer::RayTracingShared(shared).pathResolveShader = resources.Shaders().Load(shaderRoot + "/RayTracing/RayPathResolve.hlsl");
        renderer::RayTracingShared(shared).reflectionShader = resources.Shaders().Load(shaderRoot + "/RayTracing/RayReflection.cs.hlsl");
        shared.copyColorShader = resources.Shaders().Load(shaderRoot + "/PostProcess/Color/CopyColor.hlsl");
        postProcessRes.compositeShader = shared.copyColorShader;
        ASSERT_TRUE(renderer::RayTracingShared(shared).pathShader.IsValid() && renderer::RayTracingShared(shared).pathResolveShader.IsValid()
            && renderer::RayTracingShared(shared).reflectionShader.IsValid() && shared.copyColorShader.IsValid());
        auto scene = std::make_shared<renderer::RenderInputs>();
        scene->sceneGeneration = 456;
        renderer::Camera camera;
        camera.m_backgroundColor = {1, 2, 3, 1};
        renderer::Camera sceneCamera;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, gameOutput, ~0u}};
        renderer::RenderPassOutputs outputs;
        renderer::RenderViewInputs sceneContext{{}, {device, resources, sceneCamera, sceneSettings,
            sceneOutput, ~0u}};
        context.experimentalFeaturesEnabled = true;
        sceneContext.experimentalFeaturesEnabled = true;
        context.renderInputs = scene;
        sceneContext.renderInputs = scene;
        renderer::EditRayLighting(context.Lighting()).complete = true;
        context.width = context.height = context.outputWidth = context.outputHeight = 8;
        sceneContext.width = sceneContext.height = sceneContext.outputWidth = sceneContext.outputHeight = 8;
        context.Lighting().lightData.lightDir = {0, -1, 0};
        context.Lighting().lightData.lightIntensity = 0;
        renderer::AdvancedViewInput input;
        input.dynamicIblReady = true;
        input.dynamicIblMipCount = 1;
        // SceneView は共有ラスタプローブを完成し、その後 GameView は独立した次の Path 履歴を準備する。
        for (uint32_t frame = 0; frame < 4; ++frame) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            ASSERT_TRUE(rendering.PrepareView(sceneView, device, sceneOutput, sceneSettings));
            ASSERT_TRUE(rendering.PrepareView(gameView, device, gameOutput, settings));
            rendering.PrepareViewResources(sceneView);
            rendering.PrepareViewResources(gameView);
            sceneContext.iblIrradiance = sceneContext.iblPrefilter = probeTexture;
            context.iblIrradiance = context.iblPrefilter = probeTexture;
            const float bakedIntensity = frame >= 2 ? 1.0f : 0.0f;
            uint32_t preparedProbeViews = 0;
            const auto prepareProbes = [&](renderer::AdvancedGraphicsCB& data) {
                ++preparedProbeViews;
                data.probeVolumes[0].intensity = bakedIntensity;
                data.probeVolumes[1].intensity = bakedIntensity * 2;
            };
            renderer::PrepareAdvancedConstants(sceneContext, sceneView, input, prepareProbes);
            EXPECT_EQ(renderer::RayTracingView(gameView).path.history.GetSampleCount(), frame);
            renderer::PrepareAdvancedConstants(context, gameView, input, prepareProbes);
            EXPECT_EQ(preparedProbeViews, 2u);
            EXPECT_FALSE(context.weatherAltersSurfaces);
            ++scene->snapshotSerial;
            const auto requestedPlan = renderer::PrepareViewRenderPlan(resources, device, settings, gameView, {shared}, {true, RayTracingRenderExtensions()});
            ASSERT_TRUE(requestedPlan.IsValid());
            renderer::BuildViewPipeline(gameView.pipeline, context, gameView, shared, {}, WithRayTracing());
            ASSERT_EQ(gameView.renderPlan.effectiveMode, renderer::RenderMode::PATH_TRACING);
            EXPECT_EQ(renderer::RayTracingView(gameView).path.constantsData.sampleBase, frame);
            EXPECT_EQ(renderer::RayTracingView(gameView).path.constantsData.resetHistory, frame == 0 ? 1u : 0u);
            EXPECT_EQ(renderer::RayTracingView(sceneView).path.history.GetSampleCount(), 0u);
            ASSERT_TRUE(gameView.pipeline.Execute(context, outputs));
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            EXPECT_EQ(renderer::RayTracingView(gameView).path.history.GetSampleCount(), frame + 1);
        }
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(gameView.pipeline.Transients().FindTarget(renderer::resname::HDR), resources, pixels, width, height));
        ASSERT_EQ(pixels.size(), 8u * 8u * 4u);
        EXPECT_NEAR(pixels[0], 1, 0.001f);
        EXPECT_NEAR(pixels[1], 2, 0.001f);
        EXPECT_NEAR(pixels[2], 3, 0.001f);

        // 反射ヒットの照明は、ラスタプローブから独立して完全な Ray テーブルと明示的な未加工の環境を使う。
        settings.modeRequest.mode = renderer::RenderMode::HYBRID;
        settings.modeRequest.rayReflection = true;
        renderer::PrepareAdvancedConstants(context, gameView, input);
        ASSERT_TRUE(renderer::PrepareRayReflectionView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), context, gameView, shared,
            {renderer::OpaqueRenderPath::DEFERRED}));
        EXPECT_TRUE(context.specularProvider == renderer::SpecularProvider::RAY_TRACED);
        renderer::PrepareAdvancedConstants(context, gameView, input, [](renderer::AdvancedGraphicsCB& data) {
            data.probeVolumes[0].intensity = 1;
        });
        EXPECT_TRUE(renderer::PrepareRayReflectionView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), context, gameView, shared,
            {renderer::OpaqueRenderPath::DEFERRED}));
        EXPECT_TRUE(renderer::RayTracingView(gameView).reflectionCovered);

        settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
        for (uint32_t condition = 0; condition < 3; ++condition) {
            input.weatherWetness = condition == 0 ? 0.5f : 0;
            input.weatherPuddle = condition == 1 ? 0.5f : 0;
            context.Lighting().lightData.pointLightCount = condition == 2 ? 1 : 0;
            renderer::EditRayLighting(context.Lighting()).complete = condition != 2;
            renderer::PrepareAdvancedConstants(context, gameView, input);
            EXPECT_FALSE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), gameView, shared));
            EXPECT_FALSE(renderer::RayTracingView(gameView).pathPrepared);
            const auto fallback = renderer::PrepareViewRenderPlan(resources, device, settings, gameView, {shared}, {true, RayTracingRenderExtensions()});
            EXPECT_EQ(fallback.effectiveMode, renderer::RenderMode::RASTER);
            EXPECT_EQ(settings.modeRequest.mode, renderer::RenderMode::PATH_TRACING);
        }
        input.weatherPuddle = 0;
        context.Lighting().lightData.pointLightCount = 0;
        renderer::EditRayLighting(context.Lighting()).complete = true;
        renderer::PrepareAdvancedConstants(context, gameView, input);
        EXPECT_TRUE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), gameView, shared));
        EXPECT_EQ(renderer::RayTracingView(gameView).path.history.GetSampleCount(), 0u);
        EXPECT_EQ(renderer::RayTracingView(gameView).path.constantsData.resetHistory, 1u);
        // 完全な Ray テーブルが切り詰められたラスタ入力を置き換え、本番グラフ経由で t3 と t5 を転送する。
        renderer::EditRayLighting(context.Lighting()).complete = true;
        context.Lighting().lightData.lightIntensity = 99;
        context.Lighting().lightData.pointLightCount = 8;
        context.Lighting().lightData.spotLightCount = 4;
        context.Lighting().legacyShapedLightCount = 4;
        context.Lighting().punctualLights.emplace_back();
        renderer::RayLightInput area;
        area.objectId = {scene->sceneGeneration, 20, 1};
        area.type = renderer::RayLightType::AREA;
        area.position = camera.m_position + camera.GetForward() * 3;
        area.direction = -camera.GetForward();
        area.tangent = camera.GetRight();
        area.bitangent = camera.GetUp();
        area.areaWidth = area.areaHeight = 20;
        area.color = {0.25f, 0.5f, 1};
        area.intensity = 2;
        renderer::RayLightInput point;
        point.objectId = {scene->sceneGeneration, 21, 1};
        point.position = camera.m_position;
        point.intensity = 3;
        renderer::EditRayLighting(context.Lighting()).lights = {area, point};
        for (uint32_t frame = 0; frame < 3; ++frame) {
            if (frame == 2) {
                renderer::EditRayLighting(context.Lighting()).lights[1].intensity = 4;
            }
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            ASSERT_TRUE(rendering.PrepareView(gameView, device, gameOutput, settings));
            rendering.PrepareViewResources(gameView);
            renderer::PrepareAdvancedConstants(context, gameView, input);
            ASSERT_TRUE(renderer::PrepareViewRenderPlan(resources, device, settings, gameView, {shared}, {true, RayTracingRenderExtensions()}).IsValid());
            renderer::BuildViewPipeline(gameView.pipeline, context, gameView, shared, {}, WithRayTracing());
            ASSERT_EQ(gameView.renderPlan.effectiveMode, renderer::RenderMode::PATH_TRACING);
            EXPECT_EQ(renderer::RayTracingView(gameView).path.constantsData.emitterCount, 2u);
            EXPECT_EQ(renderer::RayTracingView(gameView).path.constantsData.deltaLightCount, 1u);
            EXPECT_EQ(renderer::RayTracingView(gameView).path.constantsData.sampleBase, frame == 1 ? 1u : 0u);
            EXPECT_FLOAT_EQ(renderer::RayTracingView(gameView).path.constantsData.lightRadiance.x, 0);
            ASSERT_TRUE(gameView.pipeline.Execute(context, outputs));
            device.SetRenderTarget({}, resources);
            device.EndFrame();
        }
        ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(gameView.pipeline.Transients().FindTarget(renderer::resname::HDR), resources, pixels, width, height));
        for (size_t pixel = 0; pixel < pixels.size() / 4; ++pixel) {
            EXPECT_NEAR(pixels[pixel * 4], 0.5f, 0.001f);
            EXPECT_NEAR(pixels[pixel * 4 + 1], 1, 0.001f);
            EXPECT_NEAR(pixels[pixel * 4 + 2], 2, 0.001f);
        }
        EXPECT_EQ(renderer::RayTracingView(sceneView).path.history.GetSampleCount(), 0u);
        renderer::EditRayLighting(context.Lighting()).lights[1].unsupportedFlags = renderer::RAY_LIGHT_UNSUPPORTED_COOKIE;
        EXPECT_FALSE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), gameView, shared));
        renderer::EditRayLighting(context.Lighting()).lights[1].unsupportedFlags = 0;
        EXPECT_TRUE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), gameView, shared));
        const auto advancedConstants = gameView.advancedGraphicsCB;
        gameView.advancedGraphicsCB = {};
        input.weatherWetness = 0.5f;
        renderer::PrepareAdvancedConstants(context, gameView, input);
        EXPECT_TRUE(context.weatherAltersSurfaces);
        gameView.advancedGraphicsCB = advancedConstants;
    }
    bundle.imguiRenderer.reset();
    device.Shutdown();
    EXPECT_EQ(diagnostics.failures, 0u);
}

/// @brief Engine なしで Ray 資源と Path の読戻しを利用できる。
TEST_F(RayRenderPlanTest, RayResourcesAndPathReadbackAreAvailableWithoutEngine)
{
    struct ComScope {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope()
        {
            if (SUCCEEDED(result)) {
                CoUninitialize();
            }
        }
    } com;
    ASSERT_TRUE(SUCCEEDED(com.result));
    struct DiagnosticSink : core::ILogSink {
        DiagnosticSink() { core::Logger::AddSink(this); }
        ~DiagnosticSink() { core::Logger::RemoveSink(this); }
        void OnLog(const core::LogEntry& entry) override {
            std::fprintf(stderr, "%s\n", entry.message.c_str());
            std::fflush(stderr);
        }
    } diagnostics;
    struct HiddenWindow {
        HWND handle = CreateWindowExW(0, L"STATIC", L"Ray render plan standalone test", WS_POPUP,
                                      0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~HiddenWindow()
        {
            if (handle) {
                DestroyWindow(handle);
            }
        }
    } window;
    ASSERT_NE(window.handle, nullptr);
    auto bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, window.handle, 64, 64);
    ASSERT_NE(bundle.renderer, nullptr);
    auto& device = *bundle.renderer;
    // 非表示ウィンドウでは DXGI がオクルージョンを返した後も複数フレームを記録する。
    device.SetRenderWhenOccluded(true);
    const auto capabilities = device.GetCapabilities();
    EXPECT_TRUE(capabilities.bindless);
    EXPECT_TRUE(!capabilities.inlineRayQuery || capabilities.rayTracingPipeline);
    {
        renderer::ResourceManager resources(device);
        const auto shader = resources.Shaders().Load(FBZZ_GRAPHICS_SMOKE_SHADER);
        const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        EXPECT_TRUE(shader.IsValid());
        const auto outputA = resources.RenderTargets().Create(320, 180);
        const auto outputB = resources.RenderTargets().Create(640, 360);
        auto& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
        auto& viewA = rendering.View(1);
        renderer::RegisterRayTracingView(viewA);
        auto& viewB = rendering.View(2);
        renderer::RegisterRayTracingView(viewB);
        renderer::RenderSettings settings;
        settings.display.renderScale = 1.0f;
        ASSERT_TRUE(rendering.PrepareView(viewA, device, outputA, settings));
        ASSERT_TRUE(rendering.PrepareView(viewB, device, outputB, settings));
        ASSERT_NE(resources.Get(viewA.gbuffer), nullptr);
        EXPECT_EQ(resources.Get(viewA.gbuffer)->GetColorCount(), renderer::GBUFFER_COLOR_COUNT);
        EXPECT_TRUE(resources.RenderTargets().GetColorTexture(viewA.gbuffer, 2).IsValid());
        EXPECT_NE(viewA.gbuffer, viewB.gbuffer);
        EXPECT_NE(viewA.exposureResult, viewB.exposureResult);
        EXPECT_NE(viewA.advancedGraphicsCB, viewB.advancedGraphicsCB);
        EXPECT_EQ(rendering.FindView(99), nullptr);
        auto& shared = fbzz::renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        renderer::RegisterRayTracingShared(shared);
        auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
        shared.frameCB = resources.Buffers().CreateConstant(256);
        shared.objectCB = resources.Buffers().CreateConstant(256);
        shared.lightCB = resources.Buffers().CreateConstant(256);
        postProcessRes.postprocCB = resources.Buffers().CreateConstant(256);
        shared.defaultPSO = state;
        shared.postprocPSO = state;
        postProcessRes.compositeShader = shader;
        settings.modeRequest.mode = renderer::RenderMode::HYBRID;
        settings.modeRequest.rayReflection = true;
        const auto planA = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared}, {false, RayTracingRenderExtensions()});
        ASSERT_TRUE(planA.IsValid());
        EXPECT_EQ(planA.requestedMode, renderer::RenderMode::HYBRID);
        EXPECT_EQ(planA.effectiveMode, renderer::RenderMode::RASTER);
        EXPECT_FALSE(planA.NeedsRayScene());
        settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
        const auto planB = renderer::PrepareViewRenderPlan(resources, device, settings, viewB, {shared}, {false, RayTracingRenderExtensions()});
        ASSERT_TRUE(planB.IsValid());
        EXPECT_EQ(planB.requestedMode, renderer::RenderMode::PATH_TRACING);
        EXPECT_EQ(viewA.renderPlan.requestedMode, renderer::RenderMode::HYBRID);
        EXPECT_EQ(settings.modeRequest.mode, renderer::RenderMode::PATH_TRACING);
        const auto oldGbufferA = viewA.gbuffer;
        const auto gbufferB = viewB.gbuffer;
        const auto exposureA = viewA.exposureResult;
        const auto cbA = viewA.advancedGraphicsCB;
        viewA.taa.valid = true;
        viewA.taaFrameIndex = 5;
        viewA.exposureResetGeneration = 7;
        viewA.prevViewProjection.m[0][0] = 2.0f;
        renderer::RayTracingView(viewA).reflection.gpu.ready = true;
        renderer::RayTracingView(viewA).reflectionCovered = true;
        auto resizeSettings = settings;
        // 停止時の露出履歴失効を避け、稼働中のビューをリサイズした場合の保持だけを検証する。
        resizeSettings.autoExposure.enabled = true;
        ASSERT_TRUE(rendering.PrepareView(viewA, device, outputB, resizeSettings));
        EXPECT_FALSE(viewA.renderPlan.IsValid());
        EXPECT_FALSE(renderer::RayTracingView(viewA).reflection.gpu.ready);
        EXPECT_FALSE(renderer::RayTracingView(viewA).reflectionCovered);
        EXPECT_EQ(viewB.renderPlan.requestedMode, renderer::RenderMode::PATH_TRACING);
        EXPECT_EQ(resources.Get(oldGbufferA), nullptr);
        EXPECT_NE(viewA.gbuffer, oldGbufferA);
        EXPECT_EQ(viewB.gbuffer, gbufferB);
        EXPECT_EQ(viewA.exposureResult, exposureA);
        EXPECT_EQ(viewA.advancedGraphicsCB, cbA);
        EXPECT_EQ(viewA.exposureResetGeneration, 7u);
        EXPECT_EQ(viewA.taaFrameIndex, 5u);
        EXPECT_FALSE(viewA.taa.valid);
        EXPECT_FLOAT_EQ(viewA.prevViewProjection.m[0][0], 2.0f);

        renderer::Camera camera;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, outputB, ~0u}};
        renderer::RenderPassOutputs outputs;
        context.width = viewA.width;
        context.height = viewA.height;
        context.outputWidth = viewA.nativeWidth;
        context.outputHeight = viewA.nativeHeight;
        context.chainOutputRT = outputB;
        {
            const math::Vector3 vertices[] = {{-1, -1, 3}, {0, 1, 3}, {1, -1, 3}};
            const math::Vector4 table[] = {{1, 2, 3, 4}};
            const auto vertexBuffer = resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(math::Vector3));
            const auto gpuTable = resources.Buffers().CreateStructured(table, 1, sizeof(math::Vector4));
            ASSERT_TRUE(vertexBuffer.IsValid() && gpuTable.IsValid());
            renderer::ResourceHandle<renderer::AccelerationStructureTag> bottomLevel;
            renderer::ResourceHandle<renderer::AccelerationStructureTag> topLevel;
            if (capabilities.inlineRayQuery) {
                renderer::AccelerationStructureDesc bottomDescription;
                bottomDescription.geometries.push_back({vertexBuffer, {}, 0, 3});
                bottomLevel = resources.Buffers().CreateAccelerationStructure(bottomDescription);
                renderer::AccelerationStructureDesc topDescription;
                topDescription.kind = renderer::AccelerationStructureKind::TOP_LEVEL;
                topDescription.instances.push_back({bottomLevel});
                topLevel = resources.Buffers().CreateAccelerationStructure(topDescription);
                ASSERT_TRUE(bottomLevel.IsValid() && topLevel.IsValid());
            }

            renderer::RenderPipeline typedPipeline;
            renderer::RenderGraphResourceDesc bufferDescription;
            bufferDescription.byteSize = sizeof(vertices);
            bufferDescription.stride = sizeof(math::Vector3);
            bufferDescription.external = true;
            typedPipeline.DeclareBuffer(renderer::GraphBufferId{"Vertices"}, vertexBuffer, bufferDescription);
            auto tableDescription = bufferDescription;
            tableDescription.byteSize = sizeof(table);
            tableDescription.stride = sizeof(math::Vector4);
            typedPipeline.DeclareStructuredBuffer(renderer::GraphStructuredBufferId{"GpuTable"}, gpuTable, tableDescription);
            renderer::RenderGraphResourceDesc accelerationDescription;
            accelerationDescription.external = true;
            typedPipeline.DeclareAccelerationStructure(renderer::GraphAccelId{"TLAS"}, topLevel, accelerationDescription);
            bool typedPassRan = false;
            typedPipeline.AddRawPass("InspectTypedResources", [](renderer::PassBuilder& builder) {
                using Purpose = renderer::PassBuilder::Purpose;
                builder.Read(renderer::GraphBufferId{"Vertices"}, Purpose::BUILD_INPUT)
                    .Read(renderer::GraphStructuredBufferId{"GpuTable"}, Purpose::SHADER_READ)
                    .Read(renderer::GraphAccelId{"TLAS"}, Purpose::TRACE_READ);
            }, [&](renderer::PassResources& passResources) {
                typedPassRan = true;
                EXPECT_EQ(passResources.Buffer(renderer::GraphBufferId{"Vertices"}), vertexBuffer);
                EXPECT_EQ(passResources.StructuredBuffer(renderer::GraphStructuredBufferId{"GpuTable"}), gpuTable);
                EXPECT_EQ(passResources.AccelerationStructure(renderer::GraphAccelId{"TLAS"}), topLevel);
            }, false);

            // このパスは GPU work を記録せず登録の経路だけを確認する。AS build / trace は RayTracingTests が担う。
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            const bool typedPassSucceeded = typedPipeline.Execute(context, outputs);
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            EXPECT_TRUE(typedPassSucceeded && typedPassRan);
            EXPECT_EQ(context.resourceRegistry.Buffer(renderer::GraphBufferId{"Vertices"}), vertexBuffer);
            EXPECT_EQ(context.resourceRegistry.StructuredBuffer(renderer::GraphStructuredBufferId{"GpuTable"}), gpuTable);
            EXPECT_EQ(context.resourceRegistry.AccelerationStructure(renderer::GraphAccelId{"TLAS"}), topLevel);
            const auto& lifetimes = typedPipeline.LastReport().lifetimes;
            const auto declaredVertices = std::find_if(lifetimes.begin(), lifetimes.end(),
                [](const renderer::RenderGraphResourceLifetime& lifetime) { return lifetime.name == "Vertices"; });
            ASSERT_NE(declaredVertices, lifetimes.end());
            EXPECT_EQ(declaredVertices->desc.byteSize, sizeof(vertices));
            EXPECT_EQ(declaredVertices->desc.stride, sizeof(math::Vector3));
            typedPipeline.ReleaseViewResources(resources);
            resources.Release(topLevel);
            resources.Release(bottomLevel);
            resources.Release(gpuTable);
            resources.Release(vertexBuffer);
        }
        std::vector<std::string> stages;
        auto extensions = WithRayTracing();
        extensions.begin = [&]() { stages.push_back("begin"); };
        extensions.setup = [&]() { stages.push_back("setup"); };
        extensions.userPasses = [&](renderer::UserRenderPassInjectionPoint) { stages.push_back("user"); };
        extensions.depthDebug = [&]() { stages.push_back("depth"); };
        extensions.overlayDebug = [&](renderer::GraphTargetId) { stages.push_back("overlay"); };
        extensions.ui = [&]() { stages.push_back("ui"); };
        if (capabilities.inlineRayQuery) {
            auto pathScene = std::make_shared<renderer::RenderInputs>();
            pathScene->sceneGeneration = 123;
            context.renderInputs = pathScene;
            context.experimentalFeaturesEnabled = false;
            context.width = viewA.width;
            context.height = viewA.height;
            renderer::EditRayLighting(context.Lighting()).complete = true;
            context.weatherAltersSurfaces = false;
            camera.m_clearMode = renderer::CameraClearMode::SolidColor;
            settings.ibl.enabled = false;
            settings.postProcess.fog.enabled = false;
            settings.froxelFog.enabled = false;
            settings.volumetricLight.enabled = false;
            settings.modeRequest.pathProfile = renderer::PathTracingProfile::REFERENCE;
            settings.plan.viewMode = renderer::ViewMode::RayHitDistance;
            EXPECT_FALSE(renderer::PrepareRayDebugView(renderer::ViewCore{context}, context.settings.plan, renderer_test::RayTracingSceneFor(context), viewA, shared));
            settings.plan.viewMode = renderer::ViewMode::Lit;
            settings.modeRequest.mode = renderer::RenderMode::HYBRID;
            settings.modeRequest.rayReflection = true;
            EXPECT_FALSE(renderer::PrepareRayReflectionView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), context, viewA, shared,
                {renderer::OpaqueRenderPath::DEFERRED}));
            EXPECT_FALSE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, viewA, shared));
            settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
            EXPECT_FALSE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), viewA, shared));
            EXPECT_EQ(renderer_test::RayTracingSceneFor(context).BottomLevelCount(), 0u);
            EXPECT_FALSE(renderer::RayTracingView(viewA).debug.output.IsValid());
            EXPECT_FALSE(renderer::RayTracingView(viewA).debug.constants.IsValid());
            EXPECT_FALSE(renderer::RayTracingView(viewA).reflection.output.IsValid());
            EXPECT_FALSE(renderer::RayTracingView(viewA).path.historyBuffer.IsValid());
            EXPECT_FALSE(renderer::RayTracingShared(shared).debugShader.IsValid());
            EXPECT_FALSE(renderer::RayTracingShared(shared).reflectionShader.IsValid());
            EXPECT_FALSE(renderer::RayTracingShared(shared).reflectionReconstructionShader.IsValid());
            EXPECT_FALSE(renderer::RayTracingShared(shared).pathShader.IsValid());
            rendering.SetExperimentalFeaturesEnabled(true);
            context.experimentalFeaturesEnabled = true;
            settings.display.renderScale = 1.0f;
            settings.postProcess.bloom.enabled = false;
            settings.autoExposure.enabled = false;
            settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
            settings.modeRequest.pathProfile = renderer::PathTracingProfile::REFERENCE;
            ASSERT_TRUE(rendering.PrepareView(viewA, device, outputA, settings));
            context.width = viewA.width;
            context.height = viewA.height;
            context.outputRT = outputA;
            context.outputWidth = viewA.nativeWidth;
            context.outputHeight = viewA.nativeHeight;
            context.Lighting().lightData.lightDir = {0, -1, 0};
            context.Lighting().lightData.lightIntensity = 0;
            camera.m_backgroundColor = {1, 2, 3, 1};
            renderer::RayTracingShared(shared).pathShader = resources.Shaders().Load(std::string(FBZZ_GRAPHICS_SHADER_ROOT) + "/RayTracing/RayPathTrace.cs.hlsl");
            renderer::RayTracingShared(shared).pathResolveShader = resources.Shaders().Load(std::string(FBZZ_GRAPHICS_SHADER_ROOT) + "/RayTracing/RayPathResolve.hlsl");
            shared.copyColorShader = resources.Shaders().Load(std::string(FBZZ_GRAPHICS_SHADER_ROOT) + "/PostProcess/Color/CopyColor.hlsl");
            postProcessRes.compositeShader = shared.copyColorShader;
            resources.Release(postProcessRes.postprocCB);
            postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
            ASSERT_TRUE(renderer::RayTracingShared(shared).pathShader.IsValid() && renderer::RayTracingShared(shared).pathResolveShader.IsValid());
            ASSERT_TRUE(shared.copyColorShader.IsValid());
            stages.clear();
            const auto initialPathPlan = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared}, {true, RayTracingRenderExtensions()});
            ASSERT_TRUE(initialPathPlan.IsValid());
            renderer::BuildViewPipeline(viewA.pipeline, context, viewA, shared, {}, extensions);
            ASSERT_EQ(viewA.renderPlan.effectiveMode, renderer::RenderMode::PATH_TRACING);
            EXPECT_EQ(stages, (std::vector<std::string>{"begin", "overlay", "ui"}));
            const auto pathNames = viewA.pipeline.RegisteredPassNames();
            for (const char* name : {"RayPathTrace", "RayPathColor", "RayPathResolve", "Composite"})
                EXPECT_NE(std::find(pathNames.begin(), pathNames.end(), name), pathNames.end());
            for (const char* name : {"DeferredLighting", "ForwardOpaque", "Shadow", "Sky", "SSR", "TAA", "GTAO"})
                EXPECT_EQ(std::find(pathNames.begin(), pathNames.end(), name), pathNames.end());
            // 深度 0 の背景でも Color が cull されず、前フレームの HDR を全画素で置換することを実行で確認する。
            // HDR はグラフが所有する一時資源なので、1 フレーム実行して実体を作ってから、中身を塗りつぶして 2 フレーム目を実行する。
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            EXPECT_TRUE(viewA.pipeline.Execute(context, outputs));
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            const auto pathHdr = viewA.pipeline.Transients().FindTarget(renderer::resname::HDR);
            ASSERT_TRUE(pathHdr.IsValid());
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            device.SetRenderTarget(pathHdr, resources);
            device.Clear({9, 0, 0, 1});
            EXPECT_TRUE(viewA.pipeline.Execute(context, outputs));
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            const auto& pathProfiles = viewA.pipeline.LastReport().profiles;
            const auto colorPass = std::find_if(pathProfiles.begin(), pathProfiles.end(),
                [](const renderer::RenderGraphPassProfile& profile) { return profile.name == "RayPathColor"; });
            const auto resolvePass = std::find_if(pathProfiles.begin(), pathProfiles.end(),
                [](const renderer::RenderGraphPassProfile& profile) { return profile.name == "RayPathResolve"; });
            ASSERT_NE(colorPass, pathProfiles.end());
            ASSERT_NE(resolvePass, pathProfiles.end());
            EXPECT_LT(colorPass, resolvePass);
            std::vector<float> pathPixels;
            uint32_t pathWidth = 0, pathHeight = 0;
            ASSERT_TRUE(device.CaptureRenderTargetToLinearRGBA(pathHdr, resources, pathPixels, pathWidth, pathHeight));
            ASSERT_EQ(pathPixels.size(), static_cast<size_t>(pathWidth) * pathHeight * 4);
            ASSERT_GT(pathPixels.size(), 0u);
            const size_t centerPixel = static_cast<size_t>(pathHeight / 2) * pathWidth + pathWidth / 2;
            for (const size_t pixel : {size_t{0}, centerPixel, pathPixels.size() / 4 - 1}) {
                EXPECT_NEAR(pathPixels[pixel * 4], 1, 0.001f);
                EXPECT_NEAR(pathPixels[pixel * 4 + 1], 2, 0.001f);
                EXPECT_NEAR(pathPixels[pixel * 4 + 2], 3, 0.001f);
            }
            EXPECT_EQ(renderer::RayTracingView(viewA).path.history.GetSampleCount(), 1u);
            ASSERT_TRUE(renderer::RayTracingView(viewA).path.history.Commit(1));
            pathScene->snapshotSerial += 1;
            settings.postProcess.exposure += 1.0f;
            ASSERT_TRUE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), viewA, shared));
            EXPECT_EQ(renderer::RayTracingView(viewA).path.history.GetSampleCount(), 2u);
            EXPECT_EQ(renderer::RayTracingView(viewA).path.constantsData.resetHistory, 0u);
            camera.m_position.x += 1.0f;
            ASSERT_TRUE(renderer::PrepareRayPathView(renderer::RayViewParts{renderer::PartReader{context}}, renderer_test::RayTracingSceneFor(context), viewA, shared));
            EXPECT_EQ(renderer::RayTracingView(viewA).path.history.GetSampleCount(), 0u);
            EXPECT_EQ(renderer::RayTracingView(viewA).path.constantsData.resetHistory, 1u);
            ASSERT_TRUE(rendering.PrepareView(viewA, device, outputA, settings));
            EXPECT_FALSE(renderer::RayTracingView(viewA).path.gpu.ready);
            EXPECT_FALSE(renderer::RayTracingView(viewA).pathCovered);
            EXPECT_EQ(renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared}, {true, RayTracingRenderExtensions()}).effectiveMode,
                renderer::RenderMode::RASTER);
            viewA.pipeline.BeginBuild();
            const auto rasterGbuffer = viewA.gbuffer;
            const auto pathAccumulation = renderer::RayTracingView(viewA).path.historyBuffer;
            const auto pathConstants = renderer::RayTracingView(viewA).path.constants;
            const auto pathShader = renderer::RayTracingShared(shared).pathShader;
            const auto pathResolveShader = renderer::RayTracingShared(shared).pathResolveShader;
            ASSERT_TRUE(pathAccumulation.IsValid() && pathConstants.IsValid());
            rendering.SetExperimentalFeaturesEnabled(false);
            context.experimentalFeaturesEnabled = false;
            EXPECT_EQ(resources.Get(pathAccumulation), nullptr);
            EXPECT_EQ(resources.Get(pathConstants), nullptr);
            EXPECT_EQ(resources.Get(pathShader), nullptr);
            EXPECT_EQ(resources.Get(pathResolveShader), nullptr);
            EXPECT_FALSE(renderer::RayTracingView(viewA).path.historyBuffer.IsValid());
            EXPECT_FALSE(renderer::RayTracingShared(shared).pathShader.IsValid());
            EXPECT_FALSE(renderer::RayTracingShared(shared).pathResolveShader.IsValid());
            EXPECT_EQ(viewA.gbuffer, rasterGbuffer);
            EXPECT_NE(resources.Get(rasterGbuffer), nullptr);
            const auto disabledPlan = renderer::PrepareViewRenderPlan(resources, device, settings, viewA, {shared}, {false, RayTracingRenderExtensions()});
            EXPECT_TRUE(disabledPlan.IsValid());
            EXPECT_EQ(disabledPlan.fallbackReason, renderer::RenderPlanReason::DEVELOPER_MODE_REQUIRED);
            EXPECT_EQ(disabledPlan.effectiveMode, renderer::RenderMode::RASTER);
            EXPECT_EQ(settings.modeRequest.mode, renderer::RenderMode::PATH_TRACING);
        }

        const auto releasedGbuffer = viewA.gbuffer;
        resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().ReleaseView(1);
        EXPECT_EQ(resources.Get(releasedGbuffer), nullptr);
        EXPECT_EQ(resources.Get(exposureA), nullptr);
        EXPECT_EQ(resources.Get(cbA), nullptr);
        EXPECT_NE(resources.Get(gbufferB), nullptr);
        resources.Release(outputB);
        EXPECT_EQ(resources.Get(gbufferB), nullptr);
        EXPECT_FALSE(rendering.View(2).gbuffer.IsValid());

        renderer::ResourceManager otherResources(device);
        EXPECT_NE(&resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>(), &otherResources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>());
        resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).taa.valid = true;
        resources.Lifetime().Reset();
        EXPECT_FALSE(resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).taa.valid);
        EXPECT_FALSE(resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).gbuffer.IsValid());
    }
    bundle.imguiRenderer.reset();
    device.Shutdown();
    const auto shutdownCapabilities = device.GetCapabilities();
    EXPECT_FALSE(shutdownCapabilities.bindless);
    EXPECT_FALSE(shutdownCapabilities.inlineRayQuery);
    EXPECT_FALSE(shutdownCapabilities.rayTracingPipeline);
}
}
}
