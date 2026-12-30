/// @file    ReflectionProbeCaptureTests.cpp
/// @brief   DynamicScene のプローブ捕捉がカメラ依存入力を分離し、現在の直接光を保持することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <TestKit/Graphics/ShaderPath.hpp>
#include <TestKit/Graphics/ValidationMessages.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Core/Util/FileIO.hpp>
#include "../../../../Engine/src/Rendering/Passes/Geometry/SceneGeometryPasses.hpp"
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Geometry/Lighting/RenderProbeCapture.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Core/Logger/ILogSink.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::tests {
namespace {
namespace r = renderer;
constexpr uint32_t kConstantWords = (sizeof(r::ShadowConstantsCB) + sizeof(r::PunctualShadowConstantsCB)) / 4;
static_assert(kConstantWords == 828);
struct ReadConstants {
    uint32_t mode = 0;
    uint32_t reserved[3]{};
};
struct ProbeMaterialConstants {
    math::Vector4 albedo{0.6f, 0.6f, 0.6f, 1};
    float metallic = 0, roughness = 0.6f, normalStrength = 1, occlusionStrength = 1;
    math::Vector3 emission{};
    float emissionScale = 0;
    math::Vector2 uvTiling{1, 1}, uvOffset{};
    float alphaCutoff = 0.5f, reserved0[3]{};
    uint32_t textureMask = 0;
    float reserved1[3]{};
    float clearcoat = 0, clearcoatRoughness = 0, sheen = 0, anisotropy = 0;
    math::Vector3 sheenColor{};
    float reserved2 = 0;
    uint32_t textureIndices[8]{UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
        UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
};
static_assert(sizeof(ProbeMaterialConstants) == 160);

std::filesystem::path ResolveProbeShader(const std::filesystem::path& requested)
{
    return testkit::ResolveShaderPath(requested, FBZZ_GRAPHICS_SHADER_ROOT);
}

class ReflectionProbeCaptureTest : public testkit::Fixture, private core::ILogSink {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"Probe capture regression", WS_POPUP,
            0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        m_bundle = r::CreateRenderer(r::RendererBackend::DX12, m_window, 64, 64);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        r::SetShaderPathResolver(ResolveProbeShader);
        m_resources = std::make_unique<r::ResourceManager>(*m_bundle.renderer);
        ASSERT_TRUE(m_assets.IsValid());
        // プロジェクト索引は一時領域へ書き、共有 Engine Assets は読み取り専用で IBL パスと GUID を解決する。
        asset::AssetManager::Init(*m_resources, m_assets.Path().generic_string() + "/");
        m_assetManagerInitialized = true;
        core::Logger::AddSink(this);
        const auto root = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        m_inspector = m_resources->Shaders().Load((root / "../../Projects/Tests/Graphics/Shaders/ReflectionProbeCaptureState.hlsl").lexically_normal().generic_string());
        m_reader = m_resources->Shaders().Load((root / "../../Projects/Tests/Graphics/Shaders/CubeDepth.hlsl").lexically_normal().generic_string());
        m_depthFill = m_resources->Shaders().Load((root / "../../Projects/Tests/Graphics/Shaders/ReflectionProbeCaptureDepth.hlsl").lexically_normal().generic_string());
        m_pbr = m_resources->Shaders().Load((root / "Material/Surface/PBR.hlsl").generic_string());
        ASSERT_TRUE(m_inspector && m_reader && m_depthFill && m_pbr);
        auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
        auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
        auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
        auto& skyRes = fbzz::renderer_test::AcquireEmptyOwner<r::SkyResources>(*m_resources);
        auto& clusterLightRes = fbzz::renderer_test::AcquireEmptyOwner<r::ClusterLightResources>(*m_resources);
        shared.frameCB = m_resources->Buffers().CreateConstant(sizeof(r::PerFrameCB));
        shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
        shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
        shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
        shadowRes.punctualShadowCB = m_resources->Buffers().CreateConstant(sizeof(r::PunctualShadowConstantsCB));
        postProcessRes.postprocCB = m_resources->Buffers().CreateConstant(sizeof(r::PostProcCB));
        skyRes.atmCB = m_resources->Buffers().CreateConstant(sizeof(r::AtmosphereCB));
        skyRes.skyCaptureFrameCB = m_resources->Buffers().CreateConstant(sizeof(r::PerFrameCB));
        clusterLightRes.clusterLinearCB = m_resources->Buffers().CreateConstant(sizeof(r::ClusterConstantsCB));
        m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().PrepareViewResources(m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0));
        const r::Vertex vertices[] = {
            {{-1, -1, 2}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
            {{-1, 1, 2}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
            {{1, 1, 2}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
            {{1, -1, 2}, {0, 0, -1}, {1, 0, 0}, {1, 1}},
        };
        const uint32_t indices[] = {0, 1, 2, 0, 2, 3};
        m_vertex = m_resources->Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
        m_index = m_resources->Buffers().CreateIndex(indices, 6);
        // スカイドームの描画資源は SkyResources が持つ。頂点・インデックスは三角形 1 枚分だけ使う。
        skyRes.skydomeMesh = std::make_unique<r::Mesh>();
        skyRes.skydomeMesh->vertexBuffer = m_vertex;
        skyRes.skydomeMesh->indexBuffer = m_index;
        skyRes.skydomeMesh->indexCount = 3;
        skyRes.skydomeShader = m_inspector;
        m_noDepth = m_resources->Pipelines().Create({r::RasterizerMode::SOLID_NOCULL,
            r::BlendMode::OPAQUE_BLEND, r::DepthMode::DEPTH_OFF});
        m_depth = m_resources->Pipelines().Create({r::RasterizerMode::SOLID_NOCULL,
            r::BlendMode::OPAQUE_BLEND, r::DepthMode::DEPTH_ON});
        skyRes.skydomePSO = m_noDepth;
        m_material = m_resources->Buffers().CreateConstant(sizeof(ProbeMaterialConstants));
        m_readConstants = m_resources->Buffers().CreateConstant(sizeof(ReadConstants));
        m_cubeReadConstants = m_resources->Buffers().CreateConstant(sizeof(math::Vector4) * 2);
        m_cube = m_resources->RenderTargets().CreateCubemap(32);
        m_output = m_resources->RenderTargets().Create(8, 8, {1, r::Format::RGBA16F, false});
        m_bytes = m_resources->RenderTargets().Create(kConstantWords, 1, {1, r::Format::RGBA8, false});
        m_shadow = m_resources->RenderTargets().Create(4, 4, {0, r::Format::RGBA16F, true});
        m_punctual = m_resources->RenderTargets().Create(4, 4, {0, r::Format::RGBA16F, true});
        m_cookie = m_resources->RenderTargets().Create(4, 4, {1, r::Format::RGBA16F, false});
        const uint8_t black[] = {0, 0, 0, 255};
        m_screen = m_resources->Textures().Create(black, 1, 1);
        ASSERT_TRUE(m_vertex && m_index && m_noDepth && m_depth && m_material && m_readConstants
            && m_cubeReadConstants && m_cube && m_output && m_bytes && m_shadow && m_punctual && m_cookie && m_screen);
        auto scene = std::make_shared<r::RenderInputs>();
        r::RenderObject object;
        object.sourceIndex = 7;
        object.sourceGeneration = 3;
        object.itemCount = 1;
        object.colorEligible = true;
        scene->geometry.EditObjects().push_back(object);
        r::RenderMeshItem item;
        item.EditGeometry().vertexBuffer = m_vertex;
        item.EditGeometry().indexBuffer = m_index;
        item.EditGeometry().vertexCount = 4;
        item.EditGeometry().indexCount = 6;
        item.material.shader = m_pbr;
        item.material.paramsBuffer = m_material;
        item.material.valid = true;
        item.material.doubleSided = true;
        scene->items.push_back(item);
        m_scene = std::move(scene);
        m_settings.shadow.mapResolution = m_settings.shadow.punctualMapResolution = 64;
        m_settings.shadow.debugVisualizeCascades = true;
    }
    void TearDown() override
    {
        if (m_frameOpen && m_bundle.renderer) {
            m_bundle.renderer->EndFrame();
        }
        if (m_assetManagerInitialized) {
            asset::AssetManager::UnloadAll();
            m_assetManagerInitialized = false;
        }
        m_resources.reset();
        m_bundle.imguiRenderer.reset();
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        m_bundle.renderer.reset();
        r::SetShaderPathResolver(nullptr);
        core::Logger::RemoveSink(this);
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        EXPECT_EQ(m_validationFailures, 0u);
        testkit::Fixture::TearDown();
    }
    r::RenderViewInputs Context()
    {
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera,
            m_settings, m_output, ~0u}};
        context.InheritLightingTextures(m_environment);
        context.viewResources = &m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0);
        context.renderInputs = m_scene;
        context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, m_shadow);
        context.resourceRegistry.BindTarget(renderer::resname::PUNCTUAL_SHADOW_MAP, m_punctual);
        context.resourceRegistry.BindTarget(renderer::resname::LIGHT_COOKIE_ATLAS, m_cookie);
        context.screenAoTexture = context.screenContactShadowTexture = m_screen;
        context.Lighting().lightData = {};
        context.Lighting().lightData.lightDir = {0, 0, 1};
        context.Lighting().lightData.lightIntensity = 0;
        context.Lighting().lightData.ambientColor = {};
        context.Lighting().shadowCascadeCount = 2;
        context.Lighting().punctualShadowResolution = 64;
        context.Lighting().punctualShadowViewCount = 1;
        context.Lighting().lightCookieViewCount = 1;
        context.Lighting().legacyShadowSlots[0] = context.Lighting().legacyCookieSlots[0] = 0;
        context.Lighting().legacySourceRadius[0] = 0.25f;
        context.Lighting().legacyShapedLightCount = 1;
        auto& area = context.Lighting().legacyShapedLights[0];
        area.position = {};
        area.direction = {0, 0, 1};
        area.color = {1, 1, 1};
        area.intensity = 4;
        area.range = 10;
        area.type = static_cast<uint32_t>(r::PunctualLightType::Area);
        area.tangent = {1, 0, 0};
        area.bitangent = {0, 1, 0};
        area.halfWidth = area.halfHeight = 1;
        area.shadowIndex = 0;
        return context;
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
    bool Capture(r::RenderViewInputs& context)
    {
        r::RenderReflectionProbeInput input;
        input.sourceIndex = 99;
        input.captureScene = true;
        input.target = m_cube;
        input.resolution = 32;
        input.atmosphere = {};
        r::RenderReflectionProbeResult result;
        const bool recorded = r::CaptureReflectionProbe(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input, result);
        m_resources->Release(result.irradiance);
        m_resources->Release(result.prefilter);
        return recorded;
    }
    math::Vector3 CubeColor()
    {
        Begin();
        m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
        const std::array<math::Vector4, 2> data{{{}, {0, 0, 1, 0}}};
        m_resources->Update(m_cubeReadConstants, data.data(), sizeof(data));
        r::DrawCall draw;
        draw.shader = m_reader;
        draw.pipelineState = m_noDepth;
        draw.vertexCount = 3;
        draw.constantBuffers[0] = m_cubeReadConstants;
        draw.textures[0] = m_resources->RenderTargets().GetCubemapTexture(m_cube);
        m_bundle.renderer->Submit(draw, *m_resources);
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        if (!m_bundle.renderer->CaptureRenderTargetToLinearRGBA(m_output, *m_resources, pixels, width, height) || width != 8 || height != 8) {
            ADD_FAILURE() << "Cube readback failed";
            return {};
        }
        const size_t center = (4 * 8 + 4) * 4;
        return {pixels[center], pixels[center + 1], pixels[center + 2]};
    }
    std::vector<uint8_t> ConstantBytes(r::ResourceHandle<r::ConstantBufferTag> shadow,
        r::ResourceHandle<r::ConstantBufferTag> punctual)
    {
        Begin();
        m_bundle.renderer->SetRenderTarget(m_bytes, *m_resources);
        const ReadConstants data{1};
        m_resources->Update(m_readConstants, &data, sizeof(data));
        r::DrawCall draw;
        draw.shader = m_inspector;
        draw.pipelineState = m_noDepth;
        draw.vertexCount = 3;
        draw.constantBuffers[2] = m_readConstants;
        draw.constantBuffers[4] = shadow;
        draw.constantBuffers[12] = punctual;
        m_bundle.renderer->Submit(draw, *m_resources);
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        if (!m_bundle.renderer->CaptureRenderTargetToLinearRGBA(m_bytes, *m_resources, pixels, width, height) || width != kConstantWords || height != 1) {
            ADD_FAILURE() << "Constants readback failed";
            return {};
        }
        std::vector<uint8_t> bytes(pixels.size());
        for (size_t i = 0; i < pixels.size(); ++i) bytes[i] = static_cast<uint8_t>(std::lround(pixels[i] * 255.0f));
        return bytes;
    }
    void Poison(r::RenderViewInputs& context, bool enabled)
    {
        Begin();
        auto shadow = r::MakeShadowConstants(r::ViewCore{context}, context.settings.shadow);
        shadow.shadowStrength = enabled ? 1.0f : 0.0f;
        shadow.cloudShadowStrength = enabled ? 1.0f : 0.0f;
        shadow.cascadeDebugView = enabled ? 1 : 0;
        auto punctual = r::MakePunctualShadowConstants(r::ViewCore{context}, context.settings.shadow);
        punctual.legacyShapedLightCount = 0;
        punctual.punctualShadowCount = punctual.lightCookieCount = enabled ? 1 : 0;
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB, &shadow, sizeof(shadow));
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB, &punctual, sizeof(punctual));
        const ReadConstants data{enabled ? 3u : 4u};
        m_resources->Update(m_readConstants, &data, sizeof(data));
        // 影のアトラスは深度だけを持つので、色を出さないシェーダーで埋める。
        r::DrawCall occluder;
        occluder.shader = m_depthFill;
        occluder.pipelineState = m_depth;
        occluder.vertexCount = 3;
        for (auto target : {m_shadow, m_punctual}) {
            m_bundle.renderer->SetRenderTarget(target, *m_resources);
            m_bundle.renderer->ClearDepth();
            if (enabled) {
                m_bundle.renderer->Submit(occluder, *m_resources);
            }
        }
        r::DrawCall draw;
        draw.shader = m_inspector;
        draw.pipelineState = m_noDepth;
        draw.vertexCount = 3;
        draw.constantBuffers[2] = m_readConstants;
        m_bundle.renderer->SetRenderTarget(m_cookie, *m_resources);
        m_bundle.renderer->Submit(draw, *m_resources);
        End();
    }
    HWND m_window = nullptr;
    HRESULT m_comResult = E_FAIL;
    r::RendererBundle m_bundle;
    std::unique_ptr<r::ResourceManager> m_resources;
    testkit::TempDir m_assets{"reflection-probe-assets"};
    r::Camera m_camera;
    r::RenderSettings m_settings;
    r::RenderEnvironmentState m_environment;  ///< ビューの環境の状態。IBL とライトプローブのテクスチャを置き、文脈へ引き継ぐ。
    std::shared_ptr<r::RenderInputs> m_scene;
    r::ResourceHandle<r::ShaderTag> m_inspector, m_reader, m_pbr;
    r::ResourceHandle<r::ShaderTag> m_depthFill; ///< 色の描画先を持たない影のアトラスを、一定の深度で埋める。
    r::ResourceHandle<r::BufferTag> m_vertex, m_index;
    r::ResourceHandle<r::ConstantBufferTag> m_material, m_readConstants, m_cubeReadConstants;
    r::ResourceHandle<r::PipelineStateTag> m_noDepth, m_depth;
    r::ResourceHandle<r::RenderTargetTag> m_cube, m_output, m_bytes, m_shadow, m_punctual, m_cookie;
    r::ResourceHandle<r::TextureTag> m_screen;
    bool m_frameOpen = false;
    bool m_assetManagerInitialized = false;
private:
    void OnLog(const core::LogEntry& entry) override
    {
        const auto message = testkit::ParseValidationMessage(entry.message);
        if (!message) {
            return;
        }
        // 補助カメラは、カメラの背景色で消去する。資源を作るときに伝える色 (全成分 0) と違うと消去が遅くなる、という警告だけを見逃す。
        if (message->IsClearColorMismatch()) {
            return;
        }
        ++m_validationFailures;
        ADD_FAILURE() << entry.message;
    }
    uint32_t m_validationFailures = 0;
};

constexpr uint32_t INITIAL_PROBE_SIZE = 32;
constexpr uint32_t RESIZED_PROBE_SIZE = 64;

/// @brief 影響範囲と距離が同じプローブが並んだら、コンポーネントを足した順によらず、Scene の順で先のものを使う。隠した物と、まだ撮っていない物は選ばない。
TEST_F(ReflectionProbeCaptureTest, EquallyNearProbesAreChosenInSceneOrder)
{
    scene::Scene world;
    auto& hidden = world.CreateGameObject("Hidden");
    auto& empty = world.CreateGameObject("Not captured yet");
    auto& first = world.CreateGameObject("First");
    auto& second = world.CreateGameObject("Second");
    const uint8_t pixel[] = {255, 255, 255, 255};
    const auto addProbe = [&](scene::GameObject& owner, bool captured) -> scene::ReflectionProbeComponent& {
        auto& probe = owner.AddComponent<scene::ReflectionProbeComponent>();
        probe.captureMode = scene::ReflectionProbeCaptureMode::DynamicSky;
        probe.runtimeResolution = probe.captureResolution = INITIAL_PROBE_SIZE;
        if (captured) {
            probe.runtimeIrradiance = m_resources->Textures().Create(pixel, 1, 1);
            probe.runtimePrefilter = m_resources->Textures().Create(pixel, 1, 1);
        }
        return probe;
    };
    (void)addProbe(second, true);
    auto& expected = addProbe(first, true);
    (void)addProbe(empty, false);
    (void)addProbe(hidden, true);
    hidden.SetActive(false);

    m_camera.m_position = {};
    scene::RenderViewInputs context(world, {*m_bundle.renderer, *m_resources, m_camera,
        m_settings, m_output, ~0u});
    context.InheritLightingTextures(m_environment);
    context.viewResources = &m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0);
    EXPECT_EQ(scene::ExecuteReflectionProbeCapturePass(context), &expected);
}

/// @brief 空の入力を失っても、一つ前の解像度で公開した反射を選択できる。
TEST_F(ReflectionProbeCaptureTest, FailedResizePreservesPublishedProbe)
{
    scene::Scene world;
    auto& probe = world.CreateGameObject("Probe").AddComponent<scene::ReflectionProbeComponent>();
    probe.captureMode = scene::ReflectionProbeCaptureMode::DynamicSky;
    probe.runtimeResolution = INITIAL_PROBE_SIZE;
    probe.captureResolution = RESIZED_PROBE_SIZE;
    probe.runtimeCubeRT = m_resources->RenderTargets().CreateCubemap(probe.runtimeResolution);
    const uint8_t pixel[] = {255, 255, 255, 255};
    probe.runtimeIrradiance = m_resources->Textures().Create(pixel, 1, 1);
    probe.runtimePrefilter = m_resources->Textures().Create(pixel, 1, 1);
    const auto target = probe.runtimeCubeRT.Get();
    const auto irradiance = probe.runtimeIrradiance.Get();
    const auto prefilter = probe.runtimePrefilter.Get();
    ASSERT_TRUE(target && irradiance && prefilter);

    // 描画継続を検証するカメラはプローブの影響範囲内に置く。
    m_camera.m_position = {};
    scene::RenderViewInputs context(world, {*m_bundle.renderer, *m_resources, m_camera,
        m_settings, m_output, ~0u});
    context.InheritLightingTextures(m_environment);
    context.viewResources = &m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0);
    EXPECT_EQ(scene::ExecuteReflectionProbeCapturePass(context), &probe);
    EXPECT_EQ(probe.runtimeResolution, INITIAL_PROBE_SIZE);
    EXPECT_EQ(probe.runtimeCubeRT.Get(), target);
    EXPECT_NE(m_resources->Get(irradiance), nullptr);
    EXPECT_NE(m_resources->Get(prefilter), nullptr);
    EXPECT_TRUE(probe.refreshRequested);
}

/// @brief 新しい解像度の描画先を用意した後に失敗しても、次の成功まで旧資源を保持する。
TEST_F(ReflectionProbeCaptureTest, PublishesReplacementOnlyAfterSuccessfulRetry)
{
    auto context = Context();
    r::ReflectionProbeResources published;
    r::RenderReflectionProbeInput input;
    input.resolution = INITIAL_PROBE_SIZE;
    Begin();
    ASSERT_TRUE(published.Update(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input));
    End();
    const auto oldTarget = published.runtimeCubeRT.Get();
    const auto oldDiffuse = published.runtimeIrradiance.Get();
    const auto oldSpecular = published.runtimePrefilter.Get();

    // シーン捕捉に必要な定数を外し、仮確保と公開の間で失敗させる。
    input.resolution = RESIZED_PROBE_SIZE;
    input.captureScene = true;
    m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCaptureShadowCB = {};
    Begin();
    EXPECT_FALSE(published.Update(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input));
    End();
    EXPECT_EQ(published.runtimeCubeRT.Get(), oldTarget);
    EXPECT_EQ(published.runtimePublishedIrradiance, oldDiffuse);
    EXPECT_EQ(published.runtimePublishedPrefilter, oldSpecular);
    ASSERT_NE(m_resources->Get(oldDiffuse), nullptr);

    input.captureScene = false;
    Begin();
    ASSERT_TRUE(published.Update(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input));
    End();
    EXPECT_EQ(published.runtimeResolution, RESIZED_PROBE_SIZE);
    EXPECT_NE(published.runtimeCubeRT.Get(), oldTarget);
    EXPECT_EQ(m_resources->Get(oldTarget), nullptr);
    EXPECT_EQ(m_resources->Get(oldDiffuse), nullptr);
    EXPECT_EQ(m_resources->Get(oldSpecular), nullptr);
}

/// @brief 前のカメラの入力を使わず、メインビューの定数を変更しない。
TEST_F(ReflectionProbeCaptureTest, IgnoresPreviousCameraProvidersAndKeepsMainConstantsUnchanged)
{
    auto context = Context();
    math::Vector3 reference{};
    for (bool enabled : {false, true}) {
        SCOPED_TRACE(enabled);
        Poison(context, enabled);
        const auto before = ConstantBytes(m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB, m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB);
        ProbeMaterialConstants material;
        Begin();
        m_resources->Update(m_material, &material, sizeof(material));
        ASSERT_TRUE(Capture(context));
        End();
        const auto color = CubeColor();
        EXPECT_GT(color.x, 0.05f);
        if (enabled) {
            EXPECT_VEC3_NEAR(color, reference, 0.001f);
        } else {
            reference = color;
        }
        EXPECT_EQ(ConstantBytes(m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB, m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB), before);
    }
    context.Lighting().legacyShapedLightCount = 0;
    Begin();
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(), (math::Vector3{}), 0.001f);
}
/// @brief カメラと入力元が変わっても、常駐インスタンスの捕捉は通常の捕捉と一致する。
TEST_F(ReflectionProbeCaptureTest, ResidentInstancesMatchOrdinaryCaptureAcrossCameraAndProviderChanges)
{
    auto context = Context();
    ProbeMaterialConstants material;
    Begin();
    m_resources->Update(m_material, &material, sizeof(material));
    ASSERT_TRUE(Capture(context));
    End();
    const auto reference = CubeColor();
    ASSERT_GT(reference.x, 0.05f);
    auto mesh=m_scene->items[0];
    mesh.material.shaderCapabilities={r::ShaderVertexContract::STANDARD_SURFACE,r::ShaderSurfaceContract::STANDARD_PBR,
        r::ShaderOpacityContract::ALPHA_CLIP,r::ShaderVariantSet::STANDARD_SURFACE};
    std::memcpy(mesh.material.gbufferParams.data(),&material,mesh.material.gbufferParams.size());
    auto data=std::make_shared<r::InstanceSetData>();
    for (uint32_t id=1;id<=64;++id) data->placements.push_back({id,{},{},{1,1,1},true});
    r::RenderInstanceInput input;
    input.identity = {1, (uint64_t{3} << 32) | 7};
    input.data = data;
    input.localBoundsCenter = {0, 0, 2};
    input.localBoundsRadius = 1.5f;
    input.lodCount = 1;
    input.parts.push_back({mesh, 0});
    m_scene->geometry.EditObjects().clear();
    m_scene->items.clear();
    m_scene->EditView().instances.push_back(input);
    m_camera.m_position = {80, 30, -40};
    m_camera.LookAt({100, 80, 100});
    for (bool gpu : {false,true}) {
        m_settings.geometry.drawMode=gpu ? r::GeometryDrawMode::GPU_INDIRECT : r::GeometryDrawMode::CPU;
        m_settings.geometry.bulkInstanceGpuCulling = gpu;
        Poison(context, true);
        const auto before=ConstantBytes(m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB,m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB);
        Begin();
        ASSERT_TRUE(Capture(context));
        End();
        EXPECT_VEC3_NEAR(CubeColor(),reference,0.003f);
        EXPECT_EQ(ConstantBytes(m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB,m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB),before);
    }
}
/// @brief 常駐プローブの所有者は自分自身を捕捉しない。
TEST_F(ReflectionProbeCaptureTest, ResidentProbeOwnerDoesNotCaptureItself)
{
    auto context = Context();
    ProbeMaterialConstants material;
    auto mesh = m_scene->items[0];
    std::memcpy(mesh.material.gbufferParams.data(), &material, mesh.material.gbufferParams.size());
    mesh.material.shaderCapabilities={r::ShaderVertexContract::STANDARD_SURFACE,r::ShaderSurfaceContract::STANDARD_PBR,
        r::ShaderOpacityContract::ALPHA_CLIP,r::ShaderVariantSet::STANDARD_SURFACE};
    auto data = std::make_shared<r::InstanceSetData>();
    data->placements.push_back({1, {}, {}, {1, 1, 1}, true});
    r::RenderInstanceInput input;
    input.identity = {1, 99};
    input.data = data;
    input.localBoundsCenter = {0, 0, 2};
    input.localBoundsRadius = 1.5f;
    input.lodCount = 1;
    input.parts.push_back({mesh, 0});
    m_scene->geometry.EditObjects().clear();
    m_scene->items.clear();
    m_scene->EditView().instances.push_back(input);
    Begin();
    m_resources->Update(m_material, &material, sizeof(material));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(),(math::Vector3{}),0.001f);
}

/// @brief カメラ依存テクスチャを外しても、現在の雲と光源の形状を保持する。
TEST_F(ReflectionProbeCaptureTest, KeepsCurrentCloudAndLightShapeWhileUnbindingCameraTextures)
{
    auto context = Context();
    context.Lighting().cloudShadowStrength = 0.5f;
    context.Lighting().cloudShadowCoverage = 0.75f;
    context.Lighting().cloudShadowScale = 0.25f;
    context.Lighting().cloudShadowSpeed = 0.5f;
    context.Lighting().cloudShadowTime = 2;
    context.Lighting().cloudShadowWindX = 0.25f;
    context.Lighting().cloudShadowWindZ = 0.75f;
    Poison(context, true);
    const ReadConstants inspect{2};
    m_scene->items[0].material.shader = m_inspector;
    m_scene->items[0].material.paramsBuffer = m_readConstants;
    Begin();
    m_resources->Update(m_readConstants, &inspect, sizeof(inspect));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(), (math::Vector3{1, 1, 0}), 0.001f);
    context.Lighting().clusterLightMode = r::ClusterLightMode::Linear;
    r::ClusterConstantsCB linear{};
    linear.clusterLightMode = static_cast<uint32_t>(r::ClusterLightMode::Linear);
    linear.punctualLightCount = 1;
    Begin();
    m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::ClusterLightResources>().clusterLinearCB, &linear, sizeof(linear));
    m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0).punctualLightBuffer, context.Lighting().legacyShapedLights, sizeof(r::PunctualLightGPU));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(), (math::Vector3{1, 1, 1}), 0.001f);
    const auto bytes = ConstantBytes(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCaptureShadowCB,
        m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCapturePunctualCB);
    ASSERT_EQ(bytes.size(), sizeof(r::ShadowConstantsCB) + sizeof(r::PunctualShadowConstantsCB));
    r::ShadowConstantsCB shadow{};
    r::PunctualShadowConstantsCB punctual{};
    std::memcpy(&shadow, bytes.data(), sizeof(shadow));
    std::memcpy(&punctual, bytes.data() + sizeof(shadow), sizeof(punctual));
    EXPECT_FLOAT_EQ(shadow.shadowStrength, 0);
    EXPECT_EQ(shadow.cascadeDebugView, 0);
    EXPECT_FLOAT_EQ(shadow.cloudShadowStrength, context.Lighting().cloudShadowStrength);
    EXPECT_FLOAT_EQ(shadow.cloudShadowCoverage, context.Lighting().cloudShadowCoverage);
    EXPECT_FLOAT_EQ(shadow.cloudShadowScale, context.Lighting().cloudShadowScale);
    EXPECT_FLOAT_EQ(shadow.cloudShadowSpeed, context.Lighting().cloudShadowSpeed);
    EXPECT_FLOAT_EQ(shadow.cloudShadowTime, context.Lighting().cloudShadowTime);
    EXPECT_FLOAT_EQ(shadow.cloudShadowWindX, context.Lighting().cloudShadowWindX);
    EXPECT_FLOAT_EQ(shadow.cloudShadowWindZ, context.Lighting().cloudShadowWindZ);
    EXPECT_EQ(punctual.punctualShadowCount, 0);
    EXPECT_EQ(punctual.lightCookieCount, 0);
    EXPECT_EQ(punctual.legacyShapedLightCount, 1);
    EXPECT_FLOAT_EQ(punctual.legacyPunctualSlots[0].x, -1);
    EXPECT_FLOAT_EQ(punctual.legacyPunctualSlots[0].y, -1);
    EXPECT_FLOAT_EQ(punctual.legacyPunctualSlots[0].z, 0.25f);
    const auto expected = r::MakePunctualShadowConstants(r::ViewCore{context}, context.settings.shadow);
    for (int i = 0; i < r::kLegacyShapedLightStride; ++i) {
        auto light = expected.legacyShapedLight[i];
        if (i == 5) {
            light.z = -1;
        }
        EXPECT_VEC4_NEAR(punctual.legacyShapedLight[i], light, 0.0f);
    }
}

/// @brief 最初の材質が無効でも後続のサブメッシュを捕捉する。
TEST_F(ReflectionProbeCaptureTest, CapturesLaterSubmeshWhenFirstMaterialIsInvalid)
{
    const auto second = m_scene->items[0];
    m_scene->items.push_back(second);
    m_scene->geometry.EditObjects()[0].itemCount = 2;
    m_scene->items[0].material.valid = false;
    auto context = Context();
    Begin();
    const ProbeMaterialConstants material;
    m_resources->Update(m_material, &material, sizeof(material));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_GT(CubeColor().x, 0.05f);
}

/// @brief 独立した横長の鏡面には撮影方向の実物が映り、除外した車体は映らない。
TEST_F(ReflectionProbeCaptureTest, SurfaceViewDrawsLiveGeometryWithItsOwnCameraAndExclusions)
{
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    r::Camera camera;
    camera.m_position = {};
    camera.m_aspect = 4.0f;
    camera.m_fovY = 20.0f;
    r::RenderReflectionProbeInput input{};
    input.target = m_resources->RenderTargets().Create(64, 16, 1);
    input.sourceIndex = 99;
    input.resolution = 16;
    const std::array<uint32_t, 1> ownChassis{7};
    for (int view = 0; view < 3; ++view) {
        SCOPED_TRACE(view);
        // 同じ対象を前方、除外あり、後方から撮り、実際の出力中央を読み返す。
        camera.LookAt({0, 0, view == 2 ? -1.0f : 1.0f});
        const auto excluded = view == 1 ? std::span<const uint32_t>(ownChassis) : std::span<const uint32_t>();
        Begin();
        ProbeMaterialConstants material;
        material.emission = {3, 0, 0};
        material.emissionScale = 1;
        m_resources->Update(m_material, &material, sizeof(material));
        ASSERT_TRUE(r::CaptureSurfaceView(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input, camera, excluded));
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(input.target, *m_resources, pixels, width, height));
        ASSERT_EQ(width, 64u);
        ASSERT_EQ(height, 16u);
        const auto center = ((height / 2) * width + width / 2) * 4;
        EXPECT_EQ(pixels[center] > 2.0f, view == 0);
    }
}

/// @brief 鏡の面撮影は主ビューの IBL と b8 で材質を照らし、キューブ撮影は従来どおり IBL を使わない。
/// @note 画面空間 AO は主カメラの画素に対応するため面撮影の b8 では 0 にし、天候などの他の値は主ビューから引き継ぐ。
TEST_F(ReflectionProbeCaptureTest, SurfaceViewShadesWithMainViewIblWhileCubeCaptureDoesNot)
{
    // 撮影先と別のキューブを IBL に使い、束縛の誤りが描画先との競合で隠れないようにする。
    const auto iblCube = m_resources->RenderTargets().CreateCubemap(8);
    ASSERT_TRUE(iblCube);
    m_environment.iblIrradiance = m_resources->RenderTargets().GetCubemapTexture(iblCube);
    m_environment.iblPrefilter = m_environment.iblIrradiance;
    m_resources->Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut = m_screen;
    ASSERT_TRUE(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().surfaceCaptureAdvancedCB.IsValid());
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    m_scene->items[0].material.shader = m_inspector;
    m_scene->items[0].material.paramsBuffer = m_readConstants;

    r::AdvancedGraphicsCB mainView{};
    mainView.iblIntensity = 0.75f;
    mainView.screenAoStrength = 0.5f;
    mainView.weatherWetness = 0.25f;
    r::Camera camera;
    camera.m_aspect = 4.0f;
    camera.m_fovY = 20.0f;
    camera.LookAt({0, 0, 1});
    r::RenderReflectionProbeInput input{};
    input.target = m_resources->RenderTargets().Create(64, 16, 1);
    input.sourceIndex = 99;
    input.resolution = 16;
    const auto captureCenter = [&]() -> math::Vector4 {
        Begin();
        const ReadConstants surface{5};
        m_resources->Update(m_readConstants, &surface, sizeof(surface));
        EXPECT_TRUE(r::PrepareSurfaceCaptureShading(r::ViewCore{context}, context, &mainView));
        EXPECT_TRUE(r::CaptureSurfaceView(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input, camera, {}));
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        if (!m_bundle.renderer->CaptureRenderTargetToLinearRGBA(input.target, *m_resources, pixels, width, height) || width != 64 || height != 16) {
            ADD_FAILURE() << "Surface readback failed";
            return {};
        }
        const size_t center = ((height / 2) * width + width / 2) * 4;
        return {pixels[center], pixels[center + 1], pixels[center + 2], pixels[center + 3]};
    };

    // IBL が揃っていれば主ビューの強さで引き、主カメラの AO は受けない。
    EXPECT_VEC4_NEAR(captureCenter(), (math::Vector4{1.0f, 0.75f, 0.0f, 0.25f}), 0.001f);

    // 撮影時に IBL のキューブが欠けていれば、主ビューが IBL を使っていても面撮影では切る。
    context.iblPrefilter = {};
    EXPECT_VEC4_NEAR(captureCenter(), (math::Vector4{0.0f, 0.0f, 0.0f, 0.25f}), 0.001f);
    context.iblPrefilter = context.iblIrradiance;

    // 面撮影の b8 を外したキューブ撮影は IBL を束縛しない (自分が IBL の元になるため)。
    context.surfaceCaptureAdvancedCB = {};
    const ReadConstants cube{6};
    Begin();
    m_resources->Update(m_readConstants, &cube, sizeof(cube));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_NEAR(CubeColor().x, 0.0f, 0.001f);
}

/// @brief 鏡の面撮影では、配置物 (樹木など) も通常のメッシュと同じ b8 と IBL で照らす。
/// @note 主ビューの b8 のまま描くと、天候の濡れと IBL の有無が食い違い、同じ材質でも通常のメッシュと色が変わる。
TEST_F(ReflectionProbeCaptureTest, SurfaceViewShadesResidentInstancesLikeOrdinaryMeshes)
{
    const auto iblCube = m_resources->RenderTargets().CreateCubemap(8);
    ASSERT_TRUE(iblCube);
    m_environment.iblIrradiance = m_resources->RenderTargets().GetCubemapTexture(iblCube);
    m_environment.iblPrefilter = m_environment.iblIrradiance;
    m_resources->Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut = m_screen;
    auto context = Context();

    // 面撮影の b8 だけに強い濡れを持たせ、どちらの b8 で描いたかが色に出るようにする。
    r::AdvancedGraphicsCB mainView{};
    mainView.iblIntensity = 0.75f;
    mainView.weatherWetness = 0.9f;
    ProbeMaterialConstants material;
    r::Camera camera;
    camera.m_aspect = 4.0f;
    camera.m_fovY = 20.0f;
    camera.LookAt({0, 0, 1});
    r::RenderReflectionProbeInput input{};
    input.target = m_resources->RenderTargets().Create(64, 16, 1);
    input.sourceIndex = 99;
    input.resolution = 16;
    const auto captureCenter = [&]() -> math::Vector3 {
        Begin();
        m_resources->Update(m_material, &material, sizeof(material));
        EXPECT_TRUE(r::PrepareSurfaceCaptureShading(r::ViewCore{context}, context, &mainView));
        EXPECT_TRUE(r::CaptureSurfaceView(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input, camera, {}));
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        if (!m_bundle.renderer->CaptureRenderTargetToLinearRGBA(input.target, *m_resources, pixels, width, height) || width != 64 || height != 16) {
            ADD_FAILURE() << "Surface readback failed";
            return {};
        }
        const size_t center = ((height / 2) * width + width / 2) * 4;
        return {pixels[center], pixels[center + 1], pixels[center + 2]};
    };

    const auto reference = captureCenter();
    ASSERT_GT(reference.x, 0.01f);

    // 同じメッシュと材質を、1 個の配置物として描き直す。
    auto mesh = m_scene->items[0];
    mesh.material.shaderCapabilities = {r::ShaderVertexContract::STANDARD_SURFACE, r::ShaderSurfaceContract::STANDARD_PBR,
        r::ShaderOpacityContract::ALPHA_CLIP, r::ShaderVariantSet::STANDARD_SURFACE};
    std::memcpy(mesh.material.gbufferParams.data(), &material, mesh.material.gbufferParams.size());
    auto data = std::make_shared<r::InstanceSetData>();
    data->placements.push_back({1, {}, {}, {1, 1, 1}, true});
    r::RenderInstanceInput instance;
    instance.identity = {1, (uint64_t{3} << 32) | 7};
    instance.data = data;
    instance.localBoundsCenter = {0, 0, 2};
    instance.localBoundsRadius = 1.5f;
    instance.lodCount = 1;
    instance.parts.push_back({mesh, 0});
    m_scene->geometry.EditObjects().clear();
    m_scene->items.clear();
    m_scene->EditView().instances.push_back(instance);
    EXPECT_VEC3_NEAR(captureCenter(), reference, 0.003f);
}

/// @brief ひとつのパスへ登録した補助ビューが、別々の視点・サイズ・除外条件で HDR を書く。
TEST_F(ReflectionProbeCaptureTest, AuxiliaryViewsShareOnePassWithIndependentTargets)
{
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    constexpr r::GraphTargetId LEFT_EYE{"LeftEye"};
    constexpr r::GraphTargetId RIGHT_EYE{"RightEye"};
    constexpr r::GraphTargetId EXCLUDED_REAR{"ExcludedRear"};
    // 描画先 (幅 width、高さ 16) と、縦の画角 20 度・縦横比 aspect のカメラを持つ補助ビューを作る。
    const auto makeView = [&](r::GraphTargetId id, uint32_t width, float aspect) {
        r::AuxiliaryRenderView view{id, m_resources->RenderTargets().Create(width, 16, 1), {}, {}};
        view.camera.m_aspect = aspect;
        view.camera.m_fovY = 20.0f;
        return view;
    };
    std::vector<r::AuxiliaryRenderView> views{makeView(LEFT_EYE, 64, 4.0f), makeView(RIGHT_EYE, 32, 2.0f),
        makeView(EXCLUDED_REAR, 32, 2.0f)};
    views[2].excludedIndices = {7};

    r::RenderPipeline pipeline;
    auto duplicate = views;
    duplicate[1].target = duplicate[0].target;
    EXPECT_FALSE(r::AddAuxiliaryViewPass(pipeline, *m_resources, "RearViews", std::move(duplicate), {}));
    ASSERT_TRUE(r::AddAuxiliaryViewPass(pipeline, *m_resources, "RearViews", views, {}));
    pipeline.SetOutputs(LEFT_EYE, RIGHT_EYE, EXCLUDED_REAR);
    ASSERT_EQ(pipeline.RegisteredPassNames().size(), 1u);

    Begin();
    ProbeMaterialConstants emitter;
    emitter.emission = {3, 0, 0};
    emitter.emissionScale = 1;
    m_resources->Update(m_material, &emitter, sizeof(emitter));
    r::RenderPassOutputs outputs;
    ASSERT_TRUE(pipeline.Execute(context, outputs));
    End();

    for (size_t side = 0; side < views.size(); ++side) {
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(views[side].target, *m_resources, pixels, width, height));
        EXPECT_EQ(width, side == 0 ? 64u : 32u);
        EXPECT_EQ(height, 16u);
        EXPECT_EQ(pixels[((height / 2) * width + width / 2) * 4] > 2.0f, side < 2);
    }
}

/// @brief 遠くまで並んだ多数のライトの下で、鏡などの面撮影を確かめる。
class SurfaceCaptureLightTest : public ReflectionProbeCaptureTest {
protected:
    static constexpr uint32_t LIGHT_COUNT = 200; ///< 並べるライトの本数。ほとんどは撮影する板へ届かない。
    static constexpr float LIGHT_SPACING = 0.4f; ///< 隣のライトまでの距離 [m]。
    static constexpr float LIGHT_RANGE = 0.9f; ///< 1 本のライトが届く距離 [m]。
    static constexpr float SURFACE_DEPTH = 2.0f; ///< 撮影する板までの距離 [m]。
    static constexpr size_t CENTER = (8 * 64 + 32) * 4; ///< 64×16 の鏡の、中央の画素の先頭の添字。

    void SetUp() override
    {
        ReflectionProbeCaptureTest::SetUp();
        // 主ビューと同じ振り分けの資源を用意する。フィクスチャの既定は、全部のライトを順に調べる定数だけを持つ。
        auto& cluster = m_resources->Lifetime().AcquireOwnedSystem<r::ClusterLightResources>();
        const auto root = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        cluster.clusterCullCS = m_resources->Shaders().Load((root / "Pipeline/Clustered/ClusterLightCull.cs.hlsl").generic_string());
        cluster.clusterIndexBuffer = m_resources->Buffers().CreateRWStructured(nullptr,
            r::kClusterCount * r::kClusterStride, static_cast<uint32_t>(sizeof(uint32_t)));
        ASSERT_TRUE(cluster.clusterCullCS && cluster.clusterIndexBuffer);
    }

    /// @brief 板の手前を横切る点光源の列で照らす入力を作る。
    /// @param[in] mode 主ビューのライトの供給方式。Linear なら、鏡も全部のライトを順に調べる。
    r::RenderViewInputs LitContext(r::ClusterLightMode mode)
    {
        auto context = Context();
        auto& lighting = context.Lighting();
        lighting.legacyShapedLightCount = 0;
        lighting.clusterLightMode = mode;
        for (uint32_t index = 0; index < LIGHT_COUNT; ++index) {
            r::PunctualLightGPU light{};
            const float column = static_cast<float>(index) - static_cast<float>(LIGHT_COUNT) * 0.5f;
            light.position = {column * LIGHT_SPACING, 0.1f, SURFACE_DEPTH - 0.3f};
            light.range = LIGHT_RANGE;
            // 隣どうしで色を変え、欠けた 1 本が色の差として残るようにする。
            light.color = {index % 3 == 0 ? 1.0f : 0.1f, index % 3 == 1 ? 1.0f : 0.1f, index % 3 == 2 ? 1.0f : 0.1f};
            light.intensity = 3.0f;
            light.type = static_cast<uint32_t>(r::PunctualLightType::Point);
            lighting.punctualLights.push_back(light);
        }
        return context;
    }

    /// @brief ライトの配列と、全部を順に調べる撮影用の定数を GPU へ送る。Begin の後で呼ぶ。
    void UploadLights(const r::RenderViewInputs& context)
    {
        const auto& lights = context.Lighting().punctualLights;
        r::ClusterConstantsCB linear{};
        linear.clusterLightMode = static_cast<uint32_t>(r::ClusterLightMode::Linear);
        linear.punctualLightCount = static_cast<uint32_t>(lights.size());
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::ClusterLightResources>().clusterLinearCB, &linear, sizeof(linear));
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0).punctualLightBuffer,
            lights.data(), lights.size() * sizeof(r::PunctualLightGPU));
    }

    /// @brief 原点から前方の板を見る、横長の鏡のカメラ。
    static r::Camera MirrorCamera()
    {
        r::Camera camera;
        camera.m_position = {};
        camera.m_aspect = 4.0f;
        camera.m_fovY = 20.0f;
        camera.LookAt({0, 0, 1});
        return camera;
    }

    /// @brief 前方の板の代わりに、ライトの供給方式と、画素が調べるライトの本数を書き出させる。
    void InspectLights()
    {
        m_scene->items[0].material.shader = m_inspector;
        m_scene->items[0].material.paramsBuffer = m_readConstants;
        Begin();
        const ReadConstants inspect{7, {std::bit_cast<uint32_t>(SURFACE_DEPTH), 0, 0}};
        m_resources->Update(m_readConstants, &inspect, sizeof(inspect));
        End();
    }

    /// @brief 前方の板を鏡として撮り、全画素を読み返す。
    /// @param[in] mode 主ビューのライトの供給方式。
    /// @param[in] camera 撮影のカメラ。
    std::vector<float> CaptureMirror(r::ClusterLightMode mode, const r::Camera& camera = MirrorCamera())
    {
        auto context = LitContext(mode);
        r::RenderReflectionProbeInput input{};
        input.target = m_mirror;
        input.sourceIndex = 99;
        input.resolution = 16;

        Begin();
        UploadLights(context);
        const r::AdvancedGraphicsCB mainView{};
        EXPECT_TRUE(r::PrepareSurfaceCaptureShading(r::ViewCore{context}, context, &mainView));
        EXPECT_TRUE(r::CaptureSurfaceView(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), input, camera, {}));
        End();
        return ReadTarget(m_mirror);
    }

    std::vector<float> ReadTarget(r::ResourceHandle<r::RenderTargetTag> target)
    {
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(target, *m_resources, pixels, width, height));
        return pixels;
    }

    /// @brief 2 枚の絵の、最も大きく違う 1 成分の差を返す。
    static float LargestDifference(const std::vector<float>& left, const std::vector<float>& right)
    {
        EXPECT_EQ(left.size(), right.size());
        float largest = 0.0f;
        for (size_t index = 0; index < (std::min)(left.size(), right.size()); ++index) {
            largest = (std::max)(largest, std::abs(left[index] - right[index]));
        }
        return largest;
    }

    /// @brief 絵の中で最も明るい色の成分を返す。透明度は見ない。
    static float BrightestColor(const std::vector<float>& pixels)
    {
        float brightest = 0.0f;
        for (size_t index = 0; index < pixels.size(); ++index) {
            const bool isAlpha = index % 4 == 3;
            if (!isAlpha) {
                brightest = (std::max)(brightest, pixels[index]);
            }
        }
        return brightest;
    }

    r::ResourceHandle<r::RenderTargetTag> m_mirror; ///< 鏡の描画先 (64×16)。各テストが作る。
};

/// @brief 鏡の画素が調べるのは、そこへ届くライトだけ。シーンの全部のライトを 1 本ずつ調べない。
/// @note 全部を調べると、鏡 1 枚の GPU 時間がライトの本数に比例して増える。Formula の夜のコース (222 本) では 1 フレーム 10〜20 ms を占めた。
TEST_F(SurfaceCaptureLightTest, EvaluatesOnlyLightsThatReachEachPixel)
{
    m_mirror = m_resources->RenderTargets().Create(64, 16, 1);
    InspectLights();
    const auto pixels = CaptureMirror(r::ClusterLightMode::Clustered);
    ASSERT_EQ(pixels.size(), 64u * 16u * 4u);
    EXPECT_FLOAT_EQ(pixels[CENTER], static_cast<float>(r::ClusterLightMode::Clustered));
    EXPECT_GE(pixels[CENTER + 1], 1.0f) << "届くライトまで一覧から落ちている";
    EXPECT_LE(pixels[CENTER + 1], 12.0f) << "届かないライトも調べている";
}

/// @brief 鏡の一覧を使えない撮影は、全部のライトを順に調べる。別の視点の一覧を読まない。
TEST_F(SurfaceCaptureLightTest, EvaluatesEveryLightWhereNoListFits)
{
    m_mirror = m_resources->RenderTargets().Create(64, 16, 1);
    InspectLights();
    constexpr auto LINEAR = static_cast<float>(r::ClusterLightMode::Linear);
    constexpr auto EVERY_LIGHT = static_cast<float>(LIGHT_COUNT);

    // 主ビューが確率でライトを選ぶ方式は、TAA でならす前提なので、撮影では使わない。
    const auto sampled = CaptureMirror(r::ClusterLightMode::SAMPLED);
    ASSERT_EQ(sampled.size(), 64u * 16u * 4u);
    EXPECT_FLOAT_EQ(sampled[CENTER], LINEAR);
    EXPECT_FLOAT_EQ(sampled[CENTER + 1], EVERY_LIGHT);

    // 撮影の行列は正射影の印を持たないので、正射影では視錐台を分けられない。
    auto orthographic = MirrorCamera();
    orthographic.m_projection = r::ProjectionMode::Orthographic;
    orthographic.m_orthoHeight = 1.0f;
    const auto flat = CaptureMirror(r::ClusterLightMode::Clustered, orthographic);
    ASSERT_EQ(flat.size(), 64u * 16u * 4u);
    EXPECT_FLOAT_EQ(flat[CENTER], LINEAR);
    EXPECT_FLOAT_EQ(flat[CENTER + 1], EVERY_LIGHT);

    // キューブの撮影は 6 方向を撮るので、主ビューの一覧も、直前の鏡の一覧も合わない。
    auto context = LitContext(r::ClusterLightMode::Clustered);
    Begin();
    UploadLights(context);
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(), (math::Vector3{LINEAR, EVERY_LIGHT, 0}), 0.001f);
}

/// @brief 振り分けた一覧で照らした鏡の絵は、全部のライトを調べた絵と同じ。通常のメッシュでも、配置物でも変わらない。
TEST_F(SurfaceCaptureLightTest, KeepsThePictureOfEvaluatingEveryLight)
{
    m_mirror = m_resources->RenderTargets().Create(64, 16, 1);
    const ProbeMaterialConstants material;
    Begin();
    m_resources->Update(m_material, &material, sizeof(material));
    End();
    for (const bool placed : {false, true}) {
        SCOPED_TRACE(placed ? "配置物" : "通常のメッシュ");
        if (placed) {
            auto mesh = m_scene->items[0];
            mesh.material.shaderCapabilities = {r::ShaderVertexContract::STANDARD_SURFACE, r::ShaderSurfaceContract::STANDARD_PBR,
                r::ShaderOpacityContract::ALPHA_CLIP, r::ShaderVariantSet::STANDARD_SURFACE};
            std::memcpy(mesh.material.gbufferParams.data(), &material, mesh.material.gbufferParams.size());
            auto data = std::make_shared<r::InstanceSetData>();
            data->placements.push_back({1, {}, {}, {1, 1, 1}, true});
            r::RenderInstanceInput instance;
            instance.identity = {1, (uint64_t{3} << 32) | 7};
            instance.data = data;
            instance.localBoundsCenter = {0, 0, SURFACE_DEPTH};
            instance.localBoundsRadius = 1.5f;
            instance.lodCount = 1;
            instance.parts.push_back({mesh, 0});
            m_scene->geometry.EditObjects().clear();
            m_scene->items.clear();
            m_scene->EditView().instances.push_back(instance);
        }
        const auto everyLight = CaptureMirror(r::ClusterLightMode::Linear);
        const auto listed = CaptureMirror(r::ClusterLightMode::Clustered);
        ASSERT_EQ(everyLight.size(), 64u * 16u * 4u);
        EXPECT_GT(BrightestColor(everyLight), 0.05f) << "ライトが板を照らしていない";
        EXPECT_LE(LargestDifference(everyLight, listed), 0.0005f);
    }
}

/// @brief 1 つのパスで続けて撮る鏡は、それぞれのカメラで振り分けた一覧を使う。前の鏡の一覧を使い回さない。
TEST_F(SurfaceCaptureLightTest, EachViewInOnePassListsLightsForItsOwnCamera)
{
    constexpr r::GraphTargetId LEFT_MIRROR{"LeftMirror"};
    constexpr r::GraphTargetId RIGHT_MIRROR{"RightMirror"};
    const ProbeMaterialConstants material;
    Begin();
    m_resources->Update(m_material, &material, sizeof(material));
    End();
    const auto captureBoth = [&](r::ClusterLightMode mode) {
        std::vector<r::AuxiliaryRenderView> views;
        for (const float side : {-0.7f, 0.6f}) {
            // 左右で位置・画角・解像度を変え、一方の一覧では他方を照らせないようにする。
            const bool left = side < 0.0f;
            r::AuxiliaryRenderView view{left ? LEFT_MIRROR : RIGHT_MIRROR,
                m_resources->RenderTargets().Create(left ? 64u : 32u, 16, 1), {}, {}};
            view.camera.m_position = {side, 0, left ? 0.0f : 0.8f};
            view.camera.m_aspect = left ? 4.0f : 2.0f;
            view.camera.m_fovY = left ? 10.0f : 25.0f;
            view.camera.LookAt({side, 0, SURFACE_DEPTH});
            views.push_back(std::move(view));
        }
        auto context = LitContext(mode);
        r::RenderPipeline pipeline;
        EXPECT_TRUE(r::AddAuxiliaryViewPass(pipeline, *m_resources, "Mirrors", views, {}));
        pipeline.SetOutputs(LEFT_MIRROR, RIGHT_MIRROR);
        Begin();
        UploadLights(context);
        const r::AdvancedGraphicsCB mainView{};
        EXPECT_TRUE(r::PrepareSurfaceCaptureShading(r::ViewCore{context}, context, &mainView));
        r::RenderPassOutputs outputs;
        EXPECT_TRUE(pipeline.Execute(context, outputs));
        End();
        return std::array{ReadTarget(views[0].target), ReadTarget(views[1].target)};
    };
    const auto everyLight = captureBoth(r::ClusterLightMode::Linear);
    const auto listed = captureBoth(r::ClusterLightMode::Clustered);
    for (size_t side = 0; side < everyLight.size(); ++side) {
        SCOPED_TRACE(side);
        ASSERT_FALSE(everyLight[side].empty());
        EXPECT_GT(BrightestColor(everyLight[side]), 0.05f) << "ライトが板を照らしていない";
        EXPECT_LE(LargestDifference(everyLight[side], listed[side]), 0.0005f);
    }
}

/// @brief 補助ビューのパスは計画を省かない (Plan を持たない)。同じパス名のまま描画先の名前が変わっても、次のフレームの申告に反映される。
/// @note 申告はパス自身の引数 (描画先の名前) を読むので、Plan のバイト列で前フレームと比べて省くと、古い名前の申告が残ってしまう。
TEST_F(ReflectionProbeCaptureTest, AuxiliaryViewPassReplansWhenTargetNamesChange)
{
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    std::vector<r::AuxiliaryRenderView> mirror{{r::GraphTargetId{"Mirror"}, m_resources->RenderTargets().Create(32, 16, 1), {}, {}}};
    mirror[0].camera.m_aspect = 2.0f;
    mirror[0].camera.m_fovY = 20.0f;
    auto portal = mirror;
    portal[0].targetId = r::GraphTargetId{"Portal"};
    portal[0].target = m_resources->RenderTargets().Create(32, 16, 1);

    ProbeMaterialConstants emitter;
    emitter.emission = {3, 0, 0};
    emitter.emissionScale = 1;
    r::RenderPipeline pipeline;
    // 毎フレーム、パスを登録し直して実行する (製品の ViewPipeline と同じ順序)。
    const auto runFrame = [&](const std::vector<r::AuxiliaryRenderView>& views) {
        pipeline.BeginBuild();
        if (!r::AddAuxiliaryViewPass(pipeline, *m_resources, "AuxiliaryViews", views, {})) {
            return false;
        }
        pipeline.SetOutputs(views[0].targetId);
        Begin();
        m_resources->Update(m_material, &emitter, sizeof(emitter));
        r::RenderPassOutputs outputs;
        const bool executed = pipeline.Execute(context, outputs);
        End();
        return executed;
    };
    ASSERT_TRUE(runFrame(mirror));
    ASSERT_TRUE(runFrame(portal)) << "描画先の名前が変わったフレームで、申告が新しい名前に揃わなかった";

    std::vector<float> pixels;
    uint32_t width = 0, height = 0;
    ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(portal[0].target, *m_resources, pixels, width, height));
    EXPECT_GT(pixels[((height / 2) * width + width / 2) * 4], 2.0f) << "2 フレーム目の描画先へ撮影されていない";
}

/// @brief 補助カメラの所有メッシュが実際に見える大きさで解像度を変え、画面外では撮影を省く。
TEST_F(ReflectionProbeCaptureTest, BatchedSurfaceCamerasFollowProjectedSizeAndSkipOffscreenOwner)
{
    scene::Scene world;
    r::Mesh surface;
    surface.boundsExtents = {0.15f, 0.05f, 0.02f};
    auto& node = world.CreateGameObject("Auxiliary camera surface");
    const auto id = node.GetID();
    node.transform.worldPosition = {0, 0, 1};
    node.AddComponent<scene::MeshRenderer>().mesh = &surface;
    node.AddComponent<scene::MaterialComponent>();
    auto& probe = node.AddComponent<scene::ReflectionProbeComponent>();
    probe.captureMode = scene::ReflectionProbeCaptureMode::BATCHED_SURFACE_CAMERA;
    probe.surfaceAspect = 3.0f;
    probe.updateInterval = 1000.0f;

    r::Camera camera;
    camera.m_position = {};
    scene::RenderViewInputs context(world, {*m_bundle.renderer, *m_resources, camera, m_settings, m_output, ~0u});
    context.viewResources = &m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0);
    context.InheritLightingTextures(m_environment);
    context.renderInputs = m_scene;
    context.outputWidth = 640;
    context.outputHeight = 360;

    Begin();
    scene::PrepareSurfaceCaptureMaterials(context);
    const auto* initial = m_resources->Get(probe.surfaceTarget.Get());
    ASSERT_NE(initial, nullptr);
    const auto initialWidth = initial->GetWidth();
    // 主ビューの b8 を渡しても、撮影用の b8 は撮影の間だけ載り、後続のキューブ撮影へ残らない。
    const r::AdvancedGraphicsCB mainView{};
    scene::ExecuteSurfaceCapturePass(context, &mainView);
    EXPECT_FALSE(context.surfaceCaptureAdvancedCB.IsValid());
    EXPECT_EQ(probe.lastSurfaceFrame, m_resources->Lifetime().FrameStamp());
    End();

    Begin();
    context.outputWidth *= 2;
    context.outputHeight *= 2;
    scene::PrepareSurfaceCaptureMaterials(context);
    const auto* larger = m_resources->Get(probe.surfaceTarget.Get());
    ASSERT_NE(larger, nullptr);
    EXPECT_GT(larger->GetWidth(), initialWidth);
    scene::ExecuteSurfaceCapturePass(context);
    EXPECT_EQ(probe.lastSurfaceFrame, m_resources->Lifetime().FrameStamp());
    End();

    Begin();
    scene::PrepareSurfaceCaptureMaterials(context);
    scene::ExecuteSurfaceCapturePass(context);
    const auto lastCaptureFrame = m_resources->Lifetime().FrameStamp();
    EXPECT_EQ(probe.lastSurfaceFrame, lastCaptureFrame);
    End();

    Begin();
    auto& pose = world.GetGameObject(id)->transform;
    pose.SetWorldPosition({100.0f, pose.worldPosition.y, pose.worldPosition.z});
    scene::PrepareSurfaceCaptureMaterials(context);
    scene::ExecuteSurfaceCapturePass(context);
    EXPECT_EQ(probe.lastSurfaceFrame, lastCaptureFrame);
    End();
}

/// @brief 二つの独立した材質で毎フレーム撮影し、実際に液晶面へサンプリングした画素を比較する。
TEST_F(ReflectionProbeCaptureTest, SurfaceCamerasSampleIndependentMovingViewsAndReleaseOnDisable)
{
    const auto materialPath = m_assets.File("OpticalGlass.mat").generic_string();
    const auto shaderPath = (std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT) / "Material/Surface/Unlit.hlsl").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(materialPath, "version=1\nshader='" + shaderPath
        + "'\n[params]\nalbedo=[1.0,1.0,1.0,1.0]\nreceiveLighting=0\n"));
    scene::Scene world;
    const std::array<scene::EntityID, 2> eyes{world.CreateGameObject("Left").GetID(), world.CreateGameObject("Right").GetID()};
    for (const auto id : eyes) {
        auto& node = *world.GetGameObject(id);
        auto& probe = node.AddComponent<scene::ReflectionProbeComponent>();
        probe.captureMode = scene::ReflectionProbeCaptureMode::SURFACE_CAMERA;
        probe.captureResolution = 64;
        probe.surfaceHeight = 16;
        probe.surfaceVerticalFov = 20;
        probe.updateInterval = 0;
        auto& glass = node.AddComponent<scene::MaterialComponent>();
        glass.SetMaterialPath(materialPath);
        ASSERT_TRUE(glass.SyncMaterialAsset());
    }
    world.GetGameObject(eyes[1])->transform.worldRotation = math::Quaternion::LookRotation({0,0,-1}, {0,1,0});
    scene::RenderViewInputs context(world, {*m_bundle.renderer, *m_resources, m_camera, m_settings, m_output, ~0u});
    context.viewResources = &m_resources->Lifetime().AcquireOwnedSystem<r::RenderResources>().View(0);
    context.InheritLightingTextures(m_environment);
    context.renderInputs = m_scene;
    const std::array outputs{m_output, m_resources->RenderTargets().Create(8,8,1)};
    for (int tick = 0; tick < 2; ++tick) {
        // カメラ間で対象を移動し、両方のカラー面を同一フレーム内で書き込みから読み取りへ切り替える。
        Begin();
        m_scene->geometry.EditObjects()[0].world.m[2][3] = tick == 0 ? 0.0f : -4.0f;
        ProbeMaterialConstants emitter;
        emitter.emission = {3,0,0};
        emitter.emissionScale = 1;
        m_resources->Update(m_material, &emitter, sizeof(emitter));
        scene::PrepareSurfaceCaptureMaterials(context);
        scene::ExecuteSurfaceCapturePass(context);
        r::PerFrameCB view{};
        r::Camera presentation;
        presentation.m_position = {};
        view.viewProjection = presentation.GetViewProjection();
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().frameCB, &view, sizeof(view));
        const r::PerObjectCB pose{math::Matrix4::Identity(), math::Matrix4::Identity(), {}};
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().objectCB, &pose, sizeof(pose));
        for (size_t side = 0; side < eyes.size(); ++side) {
            auto& glass = *world.GetComponent<scene::MaterialComponent>(eyes[side]);
            auto* bound = scene::SyncMaterialSlotPrepared(glass, 0, *m_resources, false, 0.0f, nullptr);
            ASSERT_NE(bound, nullptr);
            ASSERT_FALSE(bound->textures.empty());
            r::DrawCall draw{};
            draw.shader = bound->shader;
            draw.pipelineState = m_noDepth;
            draw.vertexBuffer = m_vertex;
            draw.indexBuffer = m_index;
            draw.indexCount = 6;
            draw.constantBuffers[0] = m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().frameCB;
            draw.constantBuffers[1] = m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().objectCB;
            draw.constantBuffers[2] = bound->paramsBuffer;
            draw.textures[0] = bound->textures[0];
            m_bundle.renderer->SetRenderTarget(outputs[side], *m_resources);
            m_bundle.renderer->Clear({});
            m_bundle.renderer->Submit(draw, *m_resources);
        }
        End();
        for (size_t side = 0; side < eyes.size(); ++side) {
            std::vector<float> pixels;
            uint32_t width = 0, height = 0;
            ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(outputs[side], *m_resources, pixels, width, height));
            ASSERT_EQ(width, 8u);
            ASSERT_EQ(height, 8u);
            EXPECT_EQ(pixels[(4*8+4)*4] > 2.0f, side == static_cast<size_t>(tick));
        }
    }
    world.GetGameObject(eyes[0])->SetActive(false);
    scene::PrepareSurfaceCaptureMaterials(context);
    EXPECT_FALSE(world.GetComponent<scene::ReflectionProbeComponent>(eyes[0])->surfaceTarget.IsValid());
    EXPECT_TRUE(world.GetComponent<scene::ReflectionProbeComponent>(eyes[1])->surfaceTarget.IsValid());
}

/// @brief 非表示の材質スロットは後続の可視サブメッシュを遮蔽しない。
TEST_F(ReflectionProbeCaptureTest, HiddenMaterialSlotDoesNotOccludeLaterVisibleSubmesh)
{
    auto second = m_scene->items[0];
    second.EditGeometry().materialSlot = 1;
    const auto secondParams = m_resources->Buffers().CreateConstant(sizeof(ProbeMaterialConstants));
    ASSERT_TRUE(secondParams.IsValid());
    second.material.paramsBuffer = secondParams;
    m_scene->items.push_back(second);
    m_scene->geometry.EditObjects()[0].itemCount = 2;
    m_scene->items[0].slotVisible = false;
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    Begin();
    ProbeMaterialConstants material;
    material.emission = {2, 0, 0};
    material.emissionScale = 1;
    m_resources->Update(m_material, &material, sizeof(material));
    material.emission = {0, 2, 0};
    m_resources->Update(secondParams, &material, sizeof(material));
    ASSERT_TRUE(Capture(context));
    End();
    const auto color = CubeColor();
    EXPECT_NEAR(color.x, 0, 0.001f);
    EXPECT_GT(color.y, 1.0f);
}

/// @brief シーン順が逆でも不透明面を透明面より先に捕捉する。
TEST_F(ReflectionProbeCaptureTest, OpaqueCapturePrecedesTransparentEvenWhenSceneOrderIsReversed)
{
    auto opaque = m_scene->items[0];
    const auto opaqueParams = m_resources->Buffers().CreateConstant(sizeof(ProbeMaterialConstants));
    ASSERT_TRUE(opaqueParams.IsValid());
    opaque.material.paramsBuffer = opaqueParams;
    m_scene->items[0].material.capabilities.blend = r::BlendMode::ALPHA_BLEND;
    m_scene->items[0].material.renderQueue = 3000;
    m_scene->items.push_back(opaque);
    auto opaqueObject = m_scene->geometry.EditObjects()[0];
    opaqueObject.sourceIndex = 8;
    opaqueObject.firstItem = 1;
    m_scene->geometry.EditObjects().push_back(opaqueObject);
    m_scene->geometry.EditObjects()[0].world.m[2][3] = -0.25f;
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    Begin();
    ProbeMaterialConstants material;
    material.albedo.w = 0.5f;
    material.emission = {2, 0, 0};
    material.emissionScale = 1;
    m_resources->Update(m_material, &material, sizeof(material));
    material.albedo.w = 1;
    material.emission = {0, 2, 0};
    m_resources->Update(opaqueParams, &material, sizeof(material));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(), (math::Vector3{1,1,0}), 0.01f);
}

/// @brief 透明面の捕捉順は捕捉面からの深度に従う。
TEST_F(ReflectionProbeCaptureTest, TransparentCaptureUsesFaceDepthInsteadOfSceneOrder)
{
    m_scene->items[0].material.capabilities.blend = r::BlendMode::ALPHA_BLEND;
    m_scene->items[0].material.renderQueue = 3000;
    m_scene->items[0].EditGeometry().boundsCenter = {0,0,2};
    auto farItem = m_scene->items[0];
    farItem.EditGeometry().objectIndex = 1;
    farItem.EditGeometry().boundsCenter = {0, 0, 3};
    const auto farParams = m_resources->Buffers().CreateConstant(sizeof(ProbeMaterialConstants));
    ASSERT_TRUE(farParams.IsValid());
    farItem.material.paramsBuffer = farParams;
    m_scene->items.push_back(farItem);
    auto farObject = m_scene->geometry.EditObjects()[0];
    farObject.sourceIndex = 8;
    farObject.firstItem = 1;
    farObject.world.m[2][3] = 1;
    m_scene->geometry.EditObjects().push_back(farObject);
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    Begin();
    ProbeMaterialConstants material;
    material.albedo.w = 0.5f;
    material.emission = {2, 0, 0};
    material.emissionScale = 1;
    m_resources->Update(m_material, &material, sizeof(material));
    material.emission = {0,2,0};
    m_resources->Update(farParams, &material, sizeof(material));
    ASSERT_TRUE(Capture(context));
    End();
    EXPECT_VEC3_NEAR(CubeColor(), (math::Vector3{1,0.5f,0}), 0.01f);
}

/// @brief ライトプローブは後続の不透明スロットを捕捉し、非表示のスロットは除外する。
TEST_F(ReflectionProbeCaptureTest, LightProbeCaptureIncludesLaterOpaqueSlotsAndRespectsHiddenSlots)
{
    // スロットの発光だけを画素値で照合するため、Context の既定の環境光 0 を維持する。
    auto context = Context();
    context.Lighting().legacyShapedLightCount = 0;
    const auto root = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
    m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().lightProbeCaptureFrameCB = m_resources->Buffers().CreateConstant(sizeof(r::PerFrameCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().lightProbeCaptureAdvancedCB = m_resources->Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().lightProbeProjectCB = m_resources->Buffers().CreateConstant(r::kLightProbeProjectCBSize);
    m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().lightProbeProjectCS = m_resources->Shaders().Load((root / "IBL/LightProbeProject.cs.hlsl").generic_string());
    ASSERT_TRUE(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().lightProbeProjectCS.IsValid());
    r::RenderLightProbeInput volume;
    volume.sourceIndex = 99;
    volume.boxMin = {-1, -1, -1};
    volume.boxSize = {2, 2, 2};
    volume.runtimeGrid = {1, 1, 1};
    volume.runtimeFaceSize = 32;
    for (auto& face : volume.runtimeFaces) face = m_resources->RenderTargets().Create(32,32,1);
    volume.runtimeRawVolume = m_resources->RenderTargets().CreateComputeTexture3D(1,1,7);
    volume.runtimeVisibility = m_resources->RenderTargets().CreateComputeTexture3D(8,8,1);
    auto later = m_scene->items[0];
    later.EditGeometry().materialSlot = 1;
    const auto laterParams = m_resources->Buffers().CreateConstant(sizeof(ProbeMaterialConstants));
    later.material.paramsBuffer = laterParams;
    m_scene->items.push_back(later);
    m_scene->geometry.EditObjects()[0].itemCount = 2;
    for (bool hidden : {false, true}) {
        SCOPED_TRACE(hidden);
        m_scene->items[0].material.valid = hidden;
        m_scene->items[0].slotVisible = !hidden;
        Begin();
        ProbeMaterialConstants material;
        material.emissionScale = 1;
        material.emission = {2, 0, 0};
        m_resources->Update(m_material, &material, sizeof(material));
        material.emission = {0, 2, 0};
        m_resources->Update(laterParams, &material, sizeof(material));
        const r::AdvancedGraphicsCB advanced{};
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().lightProbeCaptureAdvancedCB, &advanced, sizeof(advanced));
        m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().lightCB, &context.Lighting().lightData, sizeof(context.Lighting().lightData));
        r::BakeLightProbe(r::GeometryDrawParts{r::PartReader{context}}, r::ReadPart<r::ShadowSettings>(context), volume, 0, {});
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(volume.runtimeFaces[4], *m_resources, pixels, width, height));
        ASSERT_EQ(width, 32u);
        ASSERT_EQ(height, 32u);
        const auto center = (16 * 32 + 16) * 4;
        EXPECT_NEAR(pixels[center], 0.0f, 0.01f);
        EXPECT_NEAR(pixels[center+1], 2.0f, 0.01f);
    }
}

/// @brief 捕捉用バッファは資源管理者ごとに所有し、リセット後に再作成する。
TEST_F(ReflectionProbeCaptureTest, CaptureBuffersAreManagerOwnedAndRecreatedAfterReset)
{
    r::ResourceManager other(*m_bundle.renderer);
    auto& secondStorage = other.Lifetime().AcquireOwnedSystem<r::RenderResources>();
    secondStorage.View(0);
    const auto& secondCapture = other.Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>();
    ASSERT_NE(other.Get(secondCapture.reflectionProbeCaptureShadowCB), nullptr);
    ASSERT_NE(other.Get(secondCapture.reflectionProbeCapturePunctualCB), nullptr);
    EXPECT_NE(m_resources->Get(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCaptureShadowCB), other.Get(secondCapture.reflectionProbeCaptureShadowCB));
    EXPECT_NE(m_resources->Get(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCapturePunctualCB), other.Get(secondCapture.reflectionProbeCapturePunctualCB));
    const auto oldShadow = secondCapture.reflectionProbeCaptureShadowCB;
    const auto oldPunctual = secondCapture.reflectionProbeCapturePunctualCB;
    secondStorage.View(1);
    EXPECT_EQ(secondCapture.reflectionProbeCaptureShadowCB, oldShadow);
    EXPECT_EQ(secondCapture.reflectionProbeCapturePunctualCB, oldPunctual);
    secondStorage.ReleaseView(0);
    EXPECT_NE(other.Get(oldShadow), nullptr);
    EXPECT_NE(other.Get(oldPunctual), nullptr);
    other.Lifetime().Reset();
    EXPECT_EQ(other.Get(oldShadow), nullptr);
    EXPECT_EQ(other.Get(oldPunctual), nullptr);
    auto& freshStorage = other.Lifetime().AcquireOwnedSystem<r::RenderResources>();
    freshStorage.View(0);
    const auto& freshCapture = other.Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>();
    EXPECT_NE(other.Get(freshCapture.reflectionProbeCaptureShadowCB), nullptr);
    EXPECT_NE(other.Get(freshCapture.reflectionProbeCapturePunctualCB), nullptr);
    EXPECT_NE(freshCapture.reflectionProbeCaptureShadowCB, oldShadow);
    EXPECT_NE(freshCapture.reflectionProbeCapturePunctualCB, oldPunctual);
    EXPECT_NE(m_resources->Get(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCaptureShadowCB), nullptr);
    EXPECT_NE(m_resources->Get(m_resources->Lifetime().AcquireOwnedSystem<r::ProbeCaptureResources>().reflectionProbeCapturePunctualCB), nullptr);
}
}
}
