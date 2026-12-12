/// @file    RayHybridDiffuseGITests.cpp
/// @brief   Shared point diffuse response, environment accounting and immutable probe provenance.
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionPipeline.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionReconstructionResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Core/Logger/ILogSink.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>

namespace fbzz::tests {
namespace {
using Pixels = std::array<math::Vector4, 4>;
constexpr float SKY_IRRADIANCE = 4.0f;
constexpr float WHITE_DIELECTRIC_DIFFUSE_WEIGHT = 1.0f - 0.04f;

class RayHybridDiffuseGITest : public testkit::Fixture, private core::ILogSink {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"Hybrid diffuse GI regression", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        m_bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, 32, 32);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        if (!m_bundle.renderer->GetCapabilities().inlineRayQuery)
            GTEST_SKIP() << "Production reflection RayQuery is unavailable";
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);
        const std::filesystem::path root(FBZZ_GRAPHICS_SHADER_ROOT);
        m_source = std::make_unique<testkit::TempDir>("hybrid_point_gi");
        ASSERT_TRUE(m_source->IsValid());
        // テスト用シェーダールートに本番の依存ファイルを複製し、元のアセットと既存の CSO を保つ。
        const auto staged = m_source->File("Shaders");
        std::error_code error;
        for (const auto& file : std::filesystem::recursive_directory_iterator(root, error)) {
            if (!file.is_regular_file(error)) {
                continue;
            }
            const auto extension = file.path().extension();
            if (extension != ".hlsl" && extension != ".hlsli") {
                continue;
            }
            const auto destination = staged / file.path().lexically_relative(root);
            std::filesystem::create_directories(destination.parent_path(), error);
            ASSERT_FALSE(error) << error.message();
            std::filesystem::copy_file(file.path(), destination, std::filesystem::copy_options::overwrite_existing, error);
            ASSERT_FALSE(error) << error.message();
        }
        const auto testSource = (root / "../../Projects/Tests/Graphics/Shaders/RayHybridDiffuseGI.cs.hlsl").lexically_normal();
        const auto testShader = staged / "RayTracing/PointGiValidation.cs.hlsl";
        std::filesystem::copy_file(testSource, testShader, std::filesystem::copy_options::overwrite_existing, error);
        ASSERT_FALSE(error) << error.message();
        m_shader = m_resources->Shaders().Load(testShader.generic_string());
        m_copy = m_resources->Shaders().Load((root / "PostProcess/Color/CopyColor.hlsl").generic_string());
        m_reconstruction = m_resources->Shaders().Load((root / "RayTracing/RayReflectionReconstruction.cs.hlsl").generic_string());
        m_constants = m_resources->Buffers().CreateConstant(sizeof(renderer::RayReflectionConstants));
        m_point = m_resources->Buffers().CreateConstant(2 * sizeof(math::Vector4));
        m_viewRes.advancedGraphicsCB = m_resources->Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        m_cube = m_resources->RenderTargets().CreateCubemap(1);
        m_prefilterCube = m_resources->RenderTargets().CreateCubemap(1);
        m_environment.iblIrradiance = m_resources->RenderTargets().GetCubemapTexture(m_cube);
        m_environment.iblPrefilter = m_resources->RenderTargets().GetCubemapTexture(m_prefilterCube);
        const std::array<uint8_t, 4> black{};
        m_resources->Lifetime().AcquireOwnedSystem<renderer::SkyResources>().iblBrdfLut = m_resources->Textures().Create(black.data(), 1, 1);
        m_output = m_resources->RenderTargets().CreateComputeTexture(4, 1);
        m_target = m_resources->RenderTargets().Create(4, 1, {1, renderer::Format::RGBA16F, false});
        m_pipeline = m_resources->Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(m_shader && m_copy && m_reconstruction && m_constants && m_point
            && m_viewRes.advancedGraphicsCB && m_cube && m_prefilterCube && m_environment.iblIrradiance
            && m_environment.iblPrefilter && m_resources->Lifetime().AcquireOwnedSystem<renderer::SkyResources>().iblBrdfLut && m_output && m_target && m_pipeline);
        m_data.iblIntensity = 1;
        m_data.iblDiffuseScale = 1;
        m_data.iblSpecularScale = 1;
        m_camera.m_aspect = 1;
        m_camera.m_projection = renderer::ProjectionMode::Orthographic;
        m_camera.m_orthoHeight = 4;
        m_camera.m_near = 0.1f;
        m_camera.m_far = 20;
        Begin();
        for (uint32_t face = 0; face < 6; ++face) {
            m_bundle.renderer->SetRenderTargetFace(m_cube, face, 0, *m_resources);
            m_bundle.renderer->Clear({SKY_IRRADIANCE, SKY_IRRADIANCE, SKY_IRRADIANCE, 1});
            m_bundle.renderer->SetRenderTargetFace(m_prefilterCube, face, 0, *m_resources);
            m_bundle.renderer->Clear({0, 0, 0, 1});
        }
        End();
        core::Logger::AddSink(this);
    }

    void TearDown() override
    {
        if (m_frameOpen) {
            End();
        }
        m_resources.reset();
        m_bundle.imguiRenderer.reset();
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        m_bundle.renderer.reset();
        core::Logger::RemoveSink(this);
        m_source.reset();
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }

    void Begin()
    {
        m_resources->Lifetime().AdvanceFrame();
        m_bundle.renderer->BeginFrame();
        m_frameOpen = true;
    }
    void End()
    {
        m_bundle.renderer->SetRenderTarget({}, *m_resources);
        m_bundle.renderer->EndFrame();
        m_frameOpen = false;
    }
    renderer::ResourceHandle<renderer::TextureTag> ShVolume(uint8_t red = 128, uint8_t green = 64, uint8_t blue = 192)
    {
        std::array<uint8_t, 28> coefficients{};
        coefficients[3] = red;
        coefficients[7] = green;
        coefficients[11] = blue;
        return m_resources->Textures().Create3D(coefficients.data(), 1, 1, 7);
    }
    void ActiveVolume(uint32_t slot, renderer::ResourceHandle<renderer::TextureTag> texture)
    {
        m_environment.lightProbeSH[slot] = texture;
        auto& volume = m_data.probeVolumes[slot];
        volume.intensity = 1;
        volume.boxMin = {-1, -1, -1};
        volume.invSize = {0.5f, 0.5f, 0.5f};
        volume.grid[0] = volume.grid[1] = volume.grid[2] = 1;
    }
    Pixels Run(bool enabled = true, float x = 0, float metallic = 0, float ao = 1,
        float emission = 0, float environment = 0, bool medium = false, bool knownEnvironment = true)
    {
        renderer::RayReflectionConstants constants;
        constants.sceneLighting = 1;
        constants.diffuseIndirectEnabled = enabled ? 1u : 0u;
        constants.environmentMode = knownEnvironment ? 1u : 0u;
        constants.environmentRadiance[0] = constants.environmentRadiance[1] = constants.environmentRadiance[2] = environment;
        const std::array<math::Vector4, 2> point{{{x, 0, 0, metallic}, {0.6f, ao, emission, medium ? 1.0f : 0.0f}}};
        Begin();
        m_resources->Update(m_constants, &constants, sizeof(constants));
        m_resources->Update(m_point, point.data(), sizeof(point));
        m_resources->Update(m_viewRes.advancedGraphicsCB, &m_data, sizeof(m_data));
        renderer::ComputeCall call;
        call.shader = m_shader;
        call.constantBuffers[0] = m_constants;
        call.constantBuffers[1] = m_point;
        call.constantBuffers[8] = m_viewRes.advancedGraphicsCB;
        call.srvInputs[16] = m_environment.iblIrradiance;
        call.srvInputs[17] = m_environment.iblPrefilter;
        call.srvInputs[18] = m_resources->Lifetime().AcquireOwnedSystem<renderer::SkyResources>().iblBrdfLut;
        call.srvInputs[11] = m_environment.lightProbeSH[0];
        call.srvInputs[12] = m_environment.lightProbeSH[1];
        call.uavOutputs[0] = m_output;
        EXPECT_TRUE(m_bundle.renderer->TryDispatch(call, *m_resources));
        m_bundle.renderer->SetRenderTarget(m_target, *m_resources);
        renderer::DrawCall copy;
        copy.shader = m_copy;
        copy.pipelineState = m_pipeline;
        copy.vertexCount = 3;
        copy.textures[5] = m_output;
        m_bundle.renderer->Submit(copy, *m_resources);
        End();
        std::vector<float> rgba;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(m_target, *m_resources, rgba, width, height));
        EXPECT_EQ(width, 4u);
        EXPECT_EQ(height, 1u);
        EXPECT_EQ(rgba.size(), 16u);
        Pixels result{};
        if (rgba.size() == 16)
            for (uint32_t i = 0; i < 4; ++i) result[i] = {rgba[4*i], rgba[4*i+1], rgba[4*i+2], rgba[4*i+3]};
        return result;
    }
    void Expect(const math::Vector4& value, const math::Vector4& expected) const
    {
        // 内部で FP32 計算した線形 HDR の結果は、最後の RGBA16F 出力で丸められる。
        EXPECT_NEAR(value.x, expected.x, 0.008f);
        EXPECT_NEAR(value.y, expected.y, 0.008f);
        EXPECT_NEAR(value.z, expected.z, 0.008f);
        EXPECT_FLOAT_EQ(value.w, expected.w);
    }
    void View(renderer::RenderViewResources& view) const
    {
        // 拡張グラフィックスの定数バッファ (b8) とその写しは、同じビューの資源が持つ。
        view.advancedGraphicsCB = m_viewRes.advancedGraphicsCB;
        view.advancedGraphicsSnapshotValid = true;
        view.advancedGraphicsSnapshot = m_data;
        renderer::RayTracingView(view).reflection.diffuseIndirectEnabled = true;
        renderer::RayTracingView(view).reflection.constantEnvironmentKnown = true;
        renderer::RayTracingView(view).reflection.scene.sceneGeneration = 17;
        renderer::RayTracingView(view).reflection.pathScene.contentRevision = 1;
    }
    renderer::RendererBundle m_bundle;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    renderer::RenderViewResources m_viewRes; ///< ビューごとの資源 (advancedGraphicsCB など)。
    renderer::RenderEnvironmentState m_environment;  ///< ビューの環境の状態。IBL とライトプローブのテクスチャを置き、文脈へ引き継ぐ。
    renderer::AdvancedGraphicsCB m_data{};
    renderer::Camera m_camera;
    renderer::RenderSettings m_settings;
    renderer::ResourceHandle<renderer::ShaderTag> m_shader, m_copy, m_reconstruction;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_constants, m_point;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_cube, m_prefilterCube, m_target;
    renderer::ResourceHandle<renderer::TextureTag> m_output;
    renderer::ResourceHandle<renderer::PipelineStateTag> m_pipeline;
    std::unique_ptr<testkit::TempDir> m_source;
    HWND m_window = nullptr;
    HRESULT m_comResult = E_FAIL;
    bool m_frameOpen = false;
private:
    void OnLog(const core::LogEntry& entry) override
    {
        if (entry.message.starts_with("  [WARNING]") || entry.message.starts_with("  [ERROR]")
            || entry.message.starts_with("  [CORRUPTION]")) ADD_FAILURE() << entry.message;
    }
};

/// @brief Primary and secondary share diffuse and apply material AO once.
TEST_F(RayHybridDiffuseGITest, PrimaryAndSecondaryShareDiffuseAndApplyMaterialAoOnce)
{
    constexpr float MATERIAL_AO = 0.5f;
    constexpr float EMISSION = 2.0f;
    const auto values = Run(true, 0, 0, MATERIAL_AO, EMISSION);

    // 白い誘電体は正面で 4% を鏡面反射へ回す。拡散には材質 AO を一度掛け、発光はその後に足す。
    constexpr float REFLECTED_DIFFUSE = SKY_IRRADIANCE * WHITE_DIELECTRIC_DIFFUSE_WEIGHT * MATERIAL_AO;
    constexpr float HIT_RADIANCE = REFLECTED_DIFFUSE + EMISSION;
    const math::Vector4 expectedDiffuse{REFLECTED_DIFFUSE, REFLECTED_DIFFUSE, REFLECTED_DIFFUSE, 1};
    Expect(values[0], expectedDiffuse);
    Expect(values[1], expectedDiffuse);
    Expect(values[2], {HIT_RADIANCE, HIT_RADIANCE, HIT_RADIANCE, 1});
    Expect(values[3], {0, 0, 0, 1});
}

/// @brief Diffuse lighting samples spherical harmonics at the hit position within the probe volume.
TEST_F(RayHybridDiffuseGITest, HitPointUsesSpatialShRatherThanCameraSelectedConstant)
{
    constexpr uint8_t SH_RED = 128;
    constexpr uint8_t SH_GREEN = 64;
    constexpr uint8_t SH_BLUE = 192;
    ActiveVolume(0, ShVolume(SH_RED, SH_GREEN, SH_BLUE));
    ASSERT_TRUE(m_environment.lightProbeSH[0]);

    // プローブ内では UNORM8 の定数 SH 係数を、プローブ外では空の放射照度を材質応答に掛ける。
    const auto inside = Run();
    const math::Vector4 expectedProbeDiffuse{
        WHITE_DIELECTRIC_DIFFUSE_WEIGHT * (SH_RED / 255.0f),
        WHITE_DIELECTRIC_DIFFUSE_WEIGHT * (SH_GREEN / 255.0f),
        WHITE_DIELECTRIC_DIFFUSE_WEIGHT * (SH_BLUE / 255.0f), 1};
    Expect(inside[0], expectedProbeDiffuse);
    Expect(inside[1], expectedProbeDiffuse);
    Expect(inside[2], expectedProbeDiffuse);

    const auto outside = Run(true, 3);
    constexpr float SKY_DIFFUSE = SKY_IRRADIANCE * WHITE_DIELECTRIC_DIFFUSE_WEIGHT;
    const math::Vector4 expectedSkyDiffuse{SKY_DIFFUSE, SKY_DIFFUSE, SKY_DIFFUSE, 1};
    Expect(outside[0], expectedSkyDiffuse);
    Expect(outside[1], expectedSkyDiffuse);
}

/// @brief Inner probe overrides outer and metal has no diffuse lobe.
TEST_F(RayHybridDiffuseGITest, InnerProbeOverridesOuterAndMetalHasNoDiffuseLobe)
{
    ActiveVolume(1, ShVolume(255, 255, 255));
    ActiveVolume(0, ShVolume(0, 0, 0));
    const math::Vector4 black{0, 0, 0, 1};

    // 内側の暗いプローブが外側の白いプローブに優先し、間接光はゼロになる。
    const auto inside = Run();
    Expect(inside[1], black);

    m_data.probeVolumes[0].intensity = 0;
    const auto outer = Run();
    constexpr float OUTER_PROBE_DIFFUSE = WHITE_DIELECTRIC_DIFFUSE_WEIGHT;
    Expect(outer[1], {OUTER_PROBE_DIFFUSE, OUTER_PROBE_DIFFUSE, OUTER_PROBE_DIFFUSE, 1});

    // 鏡面の入力は黒で、純金属は白いプローブからも拡散光を受けない。
    const auto metal = Run(true, 0, 1);
    Expect(metal[0], black);
    Expect(metal[1], black);
}

/// @brief Known environment diffuse is replaced not added twice.
TEST_F(RayHybridDiffuseGITest, KnownEnvironmentDiffuseIsReplacedNotAddedTwice)
{
    const auto shared = Run(true, 0, 0, 1, 2, 3);
    const auto legacy = Run(false, 0, 0, 1, 2, 3);
    ASSERT_GT(shared[3].x, 0);
    ASSERT_GT(legacy[3].x, shared[3].x);
    Expect(shared[2], {shared[1].x + shared[3].x + 2, shared[1].y + shared[3].y + 2,
        shared[1].z + shared[3].z + 2, 1});
    Expect(legacy[2], {legacy[3].x + 2, legacy[3].y + 2, legacy[3].z + 2, 1});
}

/// @brief Medium does not invent spatial gi or unknown ambient optical distance.
TEST_F(RayHybridDiffuseGITest, MediumDoesNotInventSpatialGiOrUnknownAmbientOpticalDistance)
{
    const auto black = Run(true, 0, 0, 1, 2, 0, true);
    Expect(black[1], {0, 0, 0, 1});
    Expect(black[2], {2, 2, 2, 1});
    const auto unknown = Run(true, 0, 0, 1, 2, 0, true, false);
    Expect(unknown[2], {0, 0, 0, 0});
}

/// @brief Readiness rejects missing stale wrong size and nonfinite active volumes.
TEST_F(RayHybridDiffuseGITest, ReadinessRejectsMissingStaleWrongSizeAndNonfiniteActiveVolumes)
{
    renderer::RenderViewResources view;
    renderer::RegisterRayTracingView(view);
    View(view);
    renderer::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings, {}, ~0u}};
    context.viewResources = &m_viewRes;
    context.InheritLightingTextures(m_environment);
    context.experimentalFeaturesEnabled = true;
    EXPECT_TRUE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
    ActiveVolume(0, {});
    context.InheritLightingTextures(m_environment);
    View(view);
    EXPECT_FALSE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
    ActiveVolume(0, ShVolume());
    context.InheritLightingTextures(m_environment);
    const auto* immutableVolume = m_resources->Get(m_environment.lightProbeSH[0]);
    ASSERT_NE(immutableVolume, nullptr);
    EXPECT_EQ(immutableVolume->GetWidth(), 1u);
    EXPECT_EQ(immutableVolume->GetHeight(), 1u);
    EXPECT_EQ(immutableVolume->GetDepth(), 7u);
    EXPECT_EQ(immutableVolume->GetContentVersion(), 1u);
    View(view);
    EXPECT_TRUE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
    view.advancedGraphicsSnapshot.probeVolumes[0].grid[2] = 2;
    EXPECT_FALSE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
    View(view);
    view.advancedGraphicsSnapshot.probeVolumes[0].normalBias = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
    View(view);
    m_resources->Release(m_environment.lightProbeSH[0]);
    EXPECT_FALSE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
    view.advancedGraphicsSnapshot.probeVolumes[0].intensity = 0;
    EXPECT_TRUE(renderer::IsRayDiffuseIndirectReady(context.resources, context, view));
}

/// @brief Published irradiance history requires exact owner epoch handle and consumed values.
TEST_F(RayHybridDiffuseGITest, PublishedIrradianceHistoryRequiresExactOwnerEpochHandleAndConsumedValues)
{
    renderer::RenderViewResources view;
    renderer::RegisterRayTracingView(view);
    renderer::CommonRenderResources shared;
    renderer::RegisterRayTracingShared(shared);
    View(view);
    renderer::RayTracingShared(shared).reflectionReconstructionShader = m_reconstruction;
    renderer::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings, {}, ~0u}};
    context.viewResources = &m_viewRes;
    context.InheritLightingTextures(m_environment);
    context.experimentalFeaturesEnabled = true;
    context.width = context.height = 2;
    context.frameStamp = 1;
    auto& state = renderer::RayTracingView(view).reflection.reconstruction;
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.temporalAllowed, 0u);
    // Arrange the same explicit immutable publication that a successful fresh bake supplies; this cube is not written again.
    context.iblIrradiancePublication = {m_environment.iblIrradiance, m_resources.get(), m_resources->Lifetime().CurrentEpoch()};
    const auto next = [&]() { state.historyValid = true; state.lastFrameStamp = context.frameStamp++; };
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.temporalAllowed, 1u);
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.resetHistory, 0u);
    view.advancedGraphicsSnapshot.iblDiffuseScale = 2;
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.resetHistory, 1u);
    renderer::ResourceManager other(*m_bundle.renderer);
    context.iblIrradiancePublication.owner = &other;
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.temporalAllowed, 0u);
    context.iblIrradiancePublication.owner = m_resources.get();
    context.iblIrradiancePublication.resourceEpoch = renderer::ResourceEpoch(
        m_resources->GetInstanceId(), m_resources->Lifetime().CurrentEpoch().GetGeneration() + 1);
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.temporalAllowed, 0u);
    context.iblIrradiancePublication.resourceEpoch = m_resources->Lifetime().CurrentEpoch();
    ++context.iblIrradiancePublication.texture.gen;
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.temporalAllowed, 0u);
}

/// @brief Sh bindings and parameters invalidate history and unversioned writes cannot reuse.
TEST_F(RayHybridDiffuseGITest, ShBindingsAndParametersInvalidateHistoryAndUnversionedWritesCannotReuse)
{
    renderer::RenderViewResources view;
    renderer::RegisterRayTracingView(view);
    renderer::CommonRenderResources shared;
    renderer::RegisterRayTracingShared(shared);
    ActiveVolume(0, ShVolume());
    View(view);
    renderer::RayTracingShared(shared).reflectionReconstructionShader = m_reconstruction;
    renderer::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings, {}, ~0u}};
    context.viewResources = &m_viewRes;
    context.InheritLightingTextures(m_environment);
    context.experimentalFeaturesEnabled = true;
    context.width = context.height = 2;
    context.frameStamp = 1;
    context.iblIrradiancePublication = {m_environment.iblIrradiance, m_resources.get(), m_resources->Lifetime().CurrentEpoch()};
    auto& state = renderer::RayTracingView(view).reflection.reconstruction;
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    const auto next = [&]() { state.historyValid = true; state.lastFrameStamp = context.frameStamp++; };
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.resetHistory, 0u);
    m_environment.lightProbeSH[0] = ShVolume(32, 32, 32);
    context.InheritLightingTextures(m_environment);
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.resetHistory, 1u);
    view.advancedGraphicsSnapshot.probeVolumes[0].boxMin.x += 0.5f;
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.resetHistory, 1u);
    m_environment.lightProbeSH[0] = m_resources->RenderTargets().CreateComputeTexture3D(1, 1, 7);
    context.InheritLightingTextures(m_environment);
    ASSERT_TRUE(m_environment.lightProbeSH[0]);
    next();
    ASSERT_TRUE(renderer::PrepareRayReflectionReconstruction(renderer::RayViewParts{renderer::PartReader{context}}, context, view, shared));
    EXPECT_EQ(state.constantsData.temporalAllowed, 0u);
    EXPECT_EQ(state.constantsData.resetHistory, 1u);
}

} /// @note anonymous namespace
} /// @note namespace fbzz::tests
