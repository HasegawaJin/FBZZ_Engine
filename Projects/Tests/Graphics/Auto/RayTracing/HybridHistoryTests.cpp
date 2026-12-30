/// @file    HybridHistoryTests.cpp
/// @brief   Hybrid の実効照明方式変更と TAA 定数 snapshot を実 GPU で検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include "Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp"
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp"
#include <TestKit/TestKit.hpp>
#include <TestKit/Graphics/ValidationMessages.hpp>
#include "../../Fixtures/RayTracingViewExtensions.hpp"
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include "../../../../Graphics/src/Features/PostProcess/PostProcessGraphPasses.hpp"
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Logger/ILogSink.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <array>
#include <filesystem>
#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {

struct TaaReadback {
    math::Vector3 before;
    math::Vector3 after;
};

class HybridHistoryTest : public testkit::Fixture, private core::ILogSink {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        core::Logger::AddSink(this);
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"Hybrid history test", WS_POPUP,
            0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        m_bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 64, 64);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);
        auto& resources = *m_resources;
        const auto root = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        m_taaShader = resources.Shaders().Load((root / "PostProcess/AntiAliasing/TAA.hlsl").generic_string());
        m_copyShader = resources.Shaders().Load((root / "PostProcess/Color/CopyColor.hlsl").generic_string());
        m_state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(m_taaShader && m_copyShader && m_state);
        std::array<uint8_t, 3 * 3 * 4> current{};
        std::array<uint8_t, 3 * 3 * 4> previous{};
        constexpr std::array<uint8_t, 4> CURRENT_COLOR{64, 128, 192, 255};
        constexpr std::array<uint8_t, 4> HISTORY_COLOR{192, 64, 32, 255};
        // 3×3 近傍を現在色 5 点・履歴色 4 点にして両色を YCoCg の統計範囲に収め、履歴の重みだけを測る。
        for (uint32_t pixel = 0; pixel < 9; ++pixel) {
            const auto& color = (pixel & 1u) != 0 ? HISTORY_COLOR : CURRENT_COLOR;
            for (uint32_t channel = 0; channel < 4; ++channel) {
                current[pixel * 4 + channel] = color[channel];
                previous[pixel * 4 + channel] = HISTORY_COLOR[channel];
            }
        }
        m_current = resources.Textures().Create(current.data(), 3, 3);
        m_previous = resources.Textures().Create(previous.data(), 3, 3);
        m_source = resources.RenderTargets().Create(3, 3, {1, renderer::Format::RGBA16F, false});
        // TaaPass と同じく、色と履歴の 2 枚へ描く。読むのは色だけ。
        m_before = resources.RenderTargets().Create(3, 3, {2, renderer::Format::RGBA16F, false});
        m_depth = resources.RenderTargets().Create(3, 3, renderer::CameraDepthTargetDesc(0));
        renderer::PerFrameCB frame{};
        frame.invViewProjection = math::Matrix4::Identity();
        m_frameCB = resources.Buffers().CreateConstant(sizeof(frame));
        resources.Update(m_frameCB, &frame, sizeof(frame));
        const auto post = renderer::MakeScreenPostProcCB(3, 3);
        m_postCB = resources.Buffers().CreateConstant(sizeof(post));
        resources.Update(m_postCB, &post, sizeof(post));
        ASSERT_TRUE(m_current && m_previous && m_source && m_before && m_depth && m_frameCB && m_postCB);
        // 持ち主を空にするのは 1 回だけ。ビューごとに空にすると、貸した m_frameCB まで返されて 2 回目以降の描画が捨てられる。
        renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources).frameCB = m_frameCB;
        // TAA はクラスター照明の定数も束縛する。値を書くビューの準備を通さないので、束縛させない。
        (void)renderer_test::AcquireEmptyOwner<renderer::ClusterLightResources>(resources);
    }

    void TearDown() override
    {
        if (m_frameOpen) {
            m_bundle.renderer->EndFrame();
        }
        m_resources.reset();
        m_bundle.imguiRenderer.reset();
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        m_bundle.renderer.reset();
        core::Logger::RemoveSink(this);
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }

    TaaReadback Render(renderer::RenderViewResources& view, renderer::RenderMode mode,
        bool reflectionActive, uint64_t frameStamp, bool reflectionResolveActive = false,
        bool screenReflectionActive = false)
    {
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        if (!view.advancedGraphicsCB) {
            view.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
            view.taa.Prepare(resources, 3, 3);
        }
        view.width = view.height = 3;
        view.taa.valid = true;
        view.renderPlan.effectiveMode = mode;
        view.renderPlan.failureReason = renderer::RenderPlanReason::NONE;
        renderer::RenderSettings settings;
        settings.taa.enabled = true;
        settings.taa.feedback = 0.8f;
        settings.postProcess.fxaaEnabled = false;
        renderer::Camera camera;
        const auto cameraFrame = renderer::MakeCameraFrameCB(camera, 0, 0);
        view.prevViewProjection = cameraFrame.viewProjection;
        view.invPrevViewProjection = cameraFrame.invViewProjection;
        // TAA が読む資源は、持ち主 (共通・ポスト) とビューの履歴 (view.taa) に分かれている。共通の持ち主は SetUp で用意済み。
        auto& postProcessRes = m_resources->Lifetime().AcquireOwnedSystem<renderer::PostProcessResources>();
        postProcessRes.postprocCB = m_postCB;
        postProcessRes.taaShader = m_taaShader;
        postProcessRes.taaPSO = m_state;
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings, {}, ~0u}};
        context.experimentalFeaturesEnabled = true;
        context.viewResources = &view;
        context.frameStamp = frameStamp;
        context.width = context.height = 3;
        context.specularProvider = reflectionActive ? renderer::SpecularProvider::RAY_TRACED : renderer::SpecularProvider::RASTER;
        context.Res().Blackboard(fbzz::renderer::bbkey::EXTERNAL_REFLECTION_OUTCOME) = reflectionActive
            ? fbzz::renderer::ExternalReflectionOutcome::RESULT : fbzz::renderer::ExternalReflectionOutcome::NOT_RECORDED;
        context.externalReflectionResolvePlanned = reflectionResolveActive;
        context.Res().Blackboard(fbzz::renderer::bbkey::SSR_CONTRIBUTION_SUBMITTED) = screenReflectionActive;
        renderer::PrepareAdvancedConstants(context, view, {});
        EXPECT_FLOAT_EQ(view.advancedGraphicsSnapshot.taaFeedback, 0.8f);
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        m_frameOpen = true;
        resources.Update(m_frameCB, &cameraFrame, sizeof(cameraFrame));
        Copy(m_source, m_current);
        Copy(view.taa.ColorA(), m_previous);
        Copy(view.taa.ColorB(), m_previous);
        ClearHistorySkyDepth(view.taa.ColorA());
        ClearHistorySkyDepth(view.taa.ColorB());
        device.SetRenderTarget(m_depth, resources);
        device.ClearDepth();
        device.SetRenderTarget(m_before, resources);
        renderer::DrawCall before;
        before.shader = m_taaShader;
        before.pipelineState = m_state;
        before.vertexCount = 3;
        before.constantBuffers[0] = m_frameCB;
        before.constantBuffers[5] = m_postCB;
        before.constantBuffers[8] = view.advancedGraphicsCB;
        before.textures[5] = resources.RenderTargets().GetColorTexture(m_source, 0);
        before.textures[6] = resources.RenderTargets().GetColorTexture(view.taa.ColorA(), 1);
        before.textures[21] = resources.RenderTargets().GetColorTexture(view.taa.ColorA(), 0);
        before.textures[7] = resources.RenderTargets().GetDepthTexture(m_depth);
        device.Submit(before, resources);
        // TAA 直前の b8 更新は、先行 Submit の 0.8 feedback snapshot を書き換えてはならない。
        context.taaActive = settings.IsTaaActive();
        context.resourceRegistry.BindTarget(renderer::resname::LDR, m_source);
        context.resourceRegistry.BindTarget(renderer::resname::HDR, m_depth);
        context.resourceRegistry.BindTarget(renderer::resname::VELOCITY, {});
        // 履歴の準備 (PrepareTaaProviderHistory) と TAA の記録は、パスの Run が順に行う。申告は実際のパスのものをそのまま使う。
        renderer::TaaPass taaPass{true, false};
        renderer::IRenderPass& pass = taaPass;
        renderer::PassBuilder builder;
        pass.Setup(builder, context);
        renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), "TAA", context.outsideGraphBlackboard.get());
        context.passResources = &passResources;
        renderer::RenderPassOutputs outputs;
        pass.Execute(passResources, context, outputs);
        context.passResources = nullptr;
        view.taa.valid = true;
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        m_frameOpen = false;
        return {Center(m_before), Center(view.taa.ColorB())};
    }

    void Stop(renderer::RenderViewResources& view, bool passOverride)
    {
        renderer::RenderSettings settings;
        settings.taa.enabled = passOverride;
        settings.postProcess.fxaaEnabled = false;
        if (passOverride) {
            settings.graph.passOverrides.push_back({"TAA", false});
        }
        renderer::Camera camera;
        renderer::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, camera, settings, {}, ~0u}};
        context.experimentalFeaturesEnabled = true;
        renderer::CommonRenderResources shared;
        view.renderPlan = {};
        view.renderPlan.failureReason = renderer::RenderPlanReason::NONE;
        renderer::BuildViewPipeline(view.pipeline, context, view, shared, {}, WithRayTracing());
        EXPECT_FALSE(view.taa.valid);
        EXPECT_FALSE(view.taa.provider.valid);
    }

    void ExpectCurrent(const math::Vector3& color)
    {
        EXPECT_VEC3_NEAR(color, (math::Vector3{64 / 255.0f, 128 / 255.0f, 192 / 255.0f}), 0.001f);
    }

    void ExpectBlended(const math::Vector3& color)
    {
        EXPECT_VEC3_NEAR(color, (math::Vector3{
            (192 * 0.8f + 64 * 0.2f) / 255,
            (64 * 0.8f + 128 * 0.2f) / 255,
            (32 * 0.8f + 192 * 0.2f) / 255}), 0.001f);
    }

    void ExpectIblIntensity(renderer::ViewMode mode, bool dynamic, float expected)
    {
        renderer::RenderSettings settings;
        settings.plan.viewMode = mode;
        settings.ibl.enabled = !dynamic;
        settings.ibl.irradiancePath = "Irradiance.dds";
        settings.ibl.prefilterPath = "Prefilter.dds";
        settings.ibl.intensity = 0.5f;
        renderer::RenderViewResources view;
        view.advancedGraphicsCB = m_resources->Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        ASSERT_TRUE(view.advancedGraphicsCB);
        renderer::Camera camera;
        renderer::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, camera, settings, {}, ~0u}};
        context.iblIrradiance = context.iblPrefilter = m_current;
        renderer::AdvancedViewInput input;
        input.dynamicIblReady = dynamic;
        input.dynamicIblMipCount = 1;
        bool probesPrepared = false;
        renderer::PrepareAdvancedConstants(context, view, input, [&](renderer::AdvancedGraphicsCB&) {
            probesPrepared = true;
        });
        ASSERT_TRUE(view.advancedGraphicsSnapshotValid);
        EXPECT_FLOAT_EQ(view.advancedGraphicsSnapshot.iblIntensity, expected);
        EXPECT_EQ(probesPrepared, expected > 0.0f);
    }

private:
    void ClearHistorySkyDepth(renderer::ResourceHandle<renderer::RenderTargetTag> history)
    {
        const std::array<renderer::RenderTargetColorAttachment, 1> depth{{{history, 1u}}};
        ASSERT_TRUE(m_bundle.renderer->SetRenderTargetColors(depth, *m_resources));
        // HDR の最遠深度をクリアした空の画素には、LDR 履歴の空を示す -1 を対応させる。
        m_bundle.renderer->Clear({-1, 0, 0, 1});
    }

    void Copy(renderer::ResourceHandle<renderer::RenderTargetTag> output,
        renderer::ResourceHandle<renderer::TextureTag> input)
    {
        auto& device = *m_bundle.renderer;
        device.SetRenderTarget(output, *m_resources);
        renderer::DrawCall draw;
        draw.shader = m_copyShader;
        draw.pipelineState = m_state;
        draw.vertexCount = 3;
        draw.textures[5] = input;
        device.Submit(draw, *m_resources);
    }

    math::Vector3 Center(renderer::ResourceHandle<renderer::RenderTargetTag> target)
    {
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(target, *m_resources, pixels, width, height));
        EXPECT_EQ(width, 3u);
        EXPECT_EQ(height, 3u);
        EXPECT_EQ(pixels.size(), 36u);
        if (pixels.size() != 36) {
            return {};
        }
        return {pixels[16], pixels[17], pixels[18]};
    }

    void OnLog(const core::LogEntry& entry) override
    {
        const auto message = testkit::ParseValidationMessage(entry.message);
        if (!message) {
            return;
        }
        // テストは Clear で入力の値を塗る。資源を作るときに伝える色 (全成分 0) と違うと消去が遅くなる、という警告だけを見逃す。
        if (message->IsClearColorMismatch()) {
            return;
        }
        // TAA.hlsl の raw (SV_Target2) は、位相ごとの履歴が使えるときだけ残す。エンジンも使えないときは描画先を付けない。
        if (message->IsUnboundOutput(2)) {
            return;
        }
        ADD_FAILURE() << entry.message;
    }

    renderer::RendererBundle m_bundle;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    HWND m_window = nullptr;
    HRESULT m_comResult = E_FAIL;
    bool m_frameOpen = false;
    renderer::ResourceHandle<renderer::ShaderTag> m_taaShader;
    renderer::ResourceHandle<renderer::ShaderTag> m_copyShader;
    renderer::ResourceHandle<renderer::PipelineStateTag> m_state;
    renderer::ResourceHandle<renderer::TextureTag> m_current;
    renderer::ResourceHandle<renderer::TextureTag> m_previous;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_source;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_before;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_depth;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_frameCB;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_postCB;
};

/// @brief Unlit ビューの環境光は白を維持し、画像ベース照明を使わない。
TEST_F(HybridHistoryTest, UnlitViewKeepsWhiteAmbientInsteadOfUsingImageBasedLighting)
{
    for (const bool dynamic : {false, true}) {
        ExpectIblIntensity(renderer::ViewMode::Lit, dynamic, 0.5f);
        ExpectIblIntensity(renderer::ViewMode::Unlit, dynamic, 0.0f);
        ExpectIblIntensity(renderer::ViewMode::WireframeUnlit, dynamic, 0.0f);
        ExpectIblIntensity(renderer::ViewMode::WireframeLit, dynamic, 0.5f);
    }
}

/// @brief 反射の供給元の変更や棄却で GPU フィードバックをリセットし、以前の投入内容は変更しない。
TEST_F(HybridHistoryTest, ProviderChangesAndRejectedReflectionResetGpuFeedbackWithoutChangingEarlierSubmits)
{
    renderer::RenderViewResources view;
    auto pixels = Render(view, renderer::RenderMode::HYBRID, true, 10);
    ExpectBlended(pixels.before);
    ExpectCurrent(pixels.after);
    const auto initialEpoch = view.taa.provider.epoch;
    pixels = Render(view, renderer::RenderMode::HYBRID, true, 11);
    ExpectBlended(pixels.before);
    ExpectBlended(pixels.after);
    EXPECT_EQ(view.taa.provider.epoch, initialEpoch);
    pixels = Render(view, renderer::RenderMode::HYBRID, false, 12);
    ExpectBlended(pixels.before);
    ExpectCurrent(pixels.after);
    EXPECT_GT(view.taa.provider.epoch, initialEpoch);
    pixels = Render(view, renderer::RenderMode::RASTER, false, 13);
    ExpectBlended(pixels.before);
    ExpectCurrent(pixels.after);
    pixels = Render(view, renderer::RenderMode::RASTER, false, 14);
    ExpectBlended(pixels.after);
}

/// @brief ビューの世代、フレームの欠落、TAA の無効化はそれぞれ独立して扱う。
TEST_F(HybridHistoryTest, ViewEpochsFrameGapsAndDisabledTaaRemainIndependent)
{
    renderer::RenderViewResources gameView, sceneView;
    ExpectCurrent(Render(gameView, renderer::RenderMode::HYBRID, true, 1).after);
    ExpectCurrent(Render(sceneView, renderer::RenderMode::RASTER, false, 1).after);
    ExpectCurrent(Render(gameView, renderer::RenderMode::HYBRID, true, 3).after);
    ExpectBlended(Render(sceneView, renderer::RenderMode::RASTER, false, 2).after);
    for (const bool passOverride : {false, true}) {
        Stop(gameView, passOverride);
        ExpectCurrent(Render(gameView, renderer::RenderMode::HYBRID, true, passOverride ? 5 : 4).after);
        ExpectBlended(Render(sceneView, renderer::RenderMode::RASTER, false, passOverride ? 4 : 3).after);
    }
}

/// @brief ラスタへのフォールバック中に画面空間の解決方法や実 SSR 結果が変わるとフィードバックをリセットする。
TEST_F(HybridHistoryTest, ScreenResolveAndActualSsrChangesResetFeedbackDuringRasterFallback)
{
    renderer::RenderViewResources view;
    uint64_t previousEpoch = 0;
    // 実効モードはラスタ、RT は利用不能のまま。解決方法と実 SSR の実行記録だけが変化し、以前に記録した b8 の値は元のフィードバックを保持する。
    const auto frame = [&](uint64_t stamp, bool resolve, bool screen, bool changed) {
        const auto pixels = Render(view, renderer::RenderMode::RASTER, false, stamp, resolve, screen);
        ExpectBlended(pixels.before);
        if (changed) {
            ExpectCurrent(pixels.after);
            EXPECT_GT(view.taa.provider.epoch, previousEpoch);
        } else {
            ExpectBlended(pixels.after);
            EXPECT_EQ(view.taa.provider.epoch, previousEpoch);
        }
        EXPECT_EQ(view.taa.provider.mode, renderer::RenderMode::RASTER);
        EXPECT_FALSE(view.taa.provider.reflectionActive);
        EXPECT_EQ(view.taa.provider.reflectionResolveActive, resolve);
        EXPECT_EQ(view.taa.provider.screenReflectionActive, screen);
        previousEpoch = view.taa.provider.epoch;
    };
    frame(10, false, false, true);
    frame(11, true, true, true);
    frame(12, true, true, false);
    frame(13, true, false, true);
    frame(14, true, false, false);
    frame(15, false, false, true);
}

}
}
