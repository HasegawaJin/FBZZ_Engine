/// @file    GraphicsQualityLifetimeTests.cpp
/// @brief   AA 切替の履歴退役と複数 Manager 間の地形描画を本番入口で検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-09
#include "Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp"
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include "../../Fixtures/GraphicsQualityFixture.hpp"
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/PassRunFixture.hpp"
#include <Graphics/Features/Geometry/VelocityResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include "../../../../Graphics/src/Features/PostProcess/PostProcessGraphPasses.hpp"
#include "../../../../Graphics/src/RHI/Commands/QueuedComputeComposite.hpp"
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include "../../../../Engine/src/Rendering/Extraction/MaterialSlotSync.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/EnvironmentVariable.hpp>
#include <cstring>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Features/Geometry/ForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <utility>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
namespace fbzz::tests {
namespace {
struct GBufferParameterTrace {
    struct Draw {
        uint8_t value = 0;
        r::ResourceHandle<r::ConstantBufferTag> constants;
        r::ResourceHandle<r::ShaderTag> shader;
    };
    size_t attempted = 0, created = 0, released = 0;
    bool failCreation = false;
    std::map<const r::IConstantBuffer*, std::shared_ptr<std::vector<uint8_t>>> bytes;
    std::vector<Draw> draws;
};

class GBufferTraceConstants final : public r::IConstantBuffer {
public:
    GBufferTraceConstants(size_t size, GBufferParameterTrace& trace)
        : m_trace(trace), m_bytes(std::make_shared<std::vector<uint8_t>>(size))
    {
        ++m_trace.created;
        m_trace.bytes.emplace(this, m_bytes);
    }
    ~GBufferTraceConstants() override
    {
        ++m_trace.released;
        m_trace.bytes.erase(this);
    }
    size_t GetSize() const override { return m_bytes->size(); }
    void Update(const void* data, size_t size) override
    {
        ASSERT_NE(data, nullptr);
        ASSERT_LE(size, m_bytes->size());
        std::memcpy(m_bytes->data(), data, size);
    }
private:
    GBufferParameterTrace& m_trace;
    std::shared_ptr<std::vector<uint8_t>> m_bytes;
};

class GBufferTraceBuffer final : public r::IBuffer {
public:
    GBufferTraceBuffer(size_t size, uint32_t stride) : m_size(size), m_stride(stride) {}
    void Update(const void*, size_t) override {}
    size_t GetSize() const override { return m_size; }
    uint32_t GetStride() const override { return m_stride; }

private:
    size_t m_size;
    uint32_t m_stride;
};

class GBufferTraceShader final : public r::IShader {
public:
    explicit GBufferTraceShader(std::string path) : m_path(std::move(path)) {}
    const std::string& GetPath() const override { return m_path; }
    const r::ShaderDescriptor& GetDescriptor() const override { return m_descriptor; }

private:
    std::string m_path;
    r::ShaderDescriptor m_descriptor;
};

class GBufferTracePipeline final : public r::IPipelineState {
public:
    explicit GBufferTracePipeline(r::PipelineStateDesc desc) : m_desc(desc) {}
    const r::PipelineStateDesc& GetDesc() const override { return m_desc; }

private:
    r::PipelineStateDesc m_desc;
};

/// @note バイト列を観測するのはネイティブの Submit 境界だけ。スレッド付きのフィクスチャで更新データの所有と実コマンド順を検証する。
class GBufferTraceRenderer final : public r::IRenderer {
public:
    explicit GBufferTraceRenderer(GBufferParameterTrace& trace) : m_trace(trace) {}
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const r::DrawCall& call, r::ResourceManager& resources) override
    {
        const auto found = m_trace.bytes.find(resources.Get(call.constantBuffers[2]));
        ASSERT_NE(found, m_trace.bytes.end());
        ASSERT_GE(found->second->size(), 96u);
        m_trace.draws.push_back({found->second->front(), call.constantBuffers[2], call.shader});
    }
    void Dispatch(const r::ComputeCall&, r::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 8; }
    uint32_t GetHeight() const override { return 8; }
    void SetRenderTarget(r::ResourceHandle<r::RenderTargetTag>, r::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
private:
    std::unique_ptr<r::IShader> CreateNativeShader(const std::string& path) override
    {
        return std::make_unique<GBufferTraceShader>(path);
    }
    std::unique_ptr<r::IConstantBuffer> CreateNativeConstantBuffer(size_t size) override
    {
        ++m_trace.attempted;
        if (m_trace.failCreation) {
            return {};
        }
        return std::make_unique<GBufferTraceConstants>(size, m_trace);
    }
    std::unique_ptr<r::IBuffer> CreateNativeVertexBuffer(const void*, size_t size, uint32_t stride) override
    {
        return std::make_unique<GBufferTraceBuffer>(size, stride);
    }
    std::unique_ptr<r::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t count) override
    {
        return std::make_unique<GBufferTraceBuffer>(count * sizeof(uint32_t), 0);
    }
    std::unique_ptr<r::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<r::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::ITexture> CreateNativeTextureFromRenderTarget(r::IRenderTarget&, uint32_t, r::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<r::IPipelineState> CreateNativePipelineState(const r::PipelineStateDesc& desc) override
    {
        return std::make_unique<GBufferTracePipeline>(desc);
    }
    std::unique_ptr<r::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const r::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<r::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    GBufferParameterTrace& m_trace;
};

class GBufferTraceGui final : public r::IImGuiRenderer {
public:
    void ImGuiInit(void*) override {}
    void ImGuiShutdown() override {}
    void ImGuiNewFrame() override {}
    void ImGuiRenderDrawData() override {}
    void ImGuiRenderPlatformWindows() override {}
    void* GetImTextureID(r::ResourceHandle<r::RenderTargetTag>, r::ResourceManager&, int) override { return nullptr; }
    void* GetImTextureID(r::ResourceHandle<r::TextureTag>, r::ResourceManager&) override { return nullptr; }
};

class GBufferParameterReuseTest : public testkit::Fixture {
protected:
    void CheckGroups(bool threaded)
    {
        GBufferParameterTrace trace;
        r::RendererBundle bundle{std::make_unique<GBufferTraceRenderer>(trace), std::make_unique<GBufferTraceGui>()};
        if (threaded) {
            bundle = r::EnableRenderThread(std::move(bundle));
        }
        ASSERT_NE(bundle.renderer, nullptr);
        auto& renderer = *bundle.renderer;
        r::ResourceManager resources(renderer);
        r::RenderViewResources firstView, secondView;
        const auto prepare = [&] {
            auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
            common.frameCB = resources.Buffers().CreateConstant(sizeof(r::PerFrameCB));
            common.objectCB = resources.Buffers().CreateConstant(sizeof(r::PerObjectCB));
            common.lightCB = resources.Buffers().CreateConstant(sizeof(r::LightConstantsCB));
            auto& shadow = resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>();
            shadow.shadowCB = resources.Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
            shadow.punctualShadowCB = resources.Buffers().CreateConstant(sizeof(r::PunctualShadowConstantsCB));
            firstView.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
            auto& deferred = resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>();
            deferred.gbufferShader = resources.Shaders().Load("GBufferReuseFixture.hlsl");
            deferred.gbufferSkinnedShader = resources.Shaders().Load("GBufferReuseSkinnedFixture.hlsl");
            secondView.advancedGraphicsCB = firstView.advancedGraphicsCB;
            firstView.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
            secondView.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
        };
        prepare();
        const auto& deferredShaders = resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>();
        ASSERT_TRUE(firstView.gbufferMaterialCB && secondView.gbufferMaterialCB && deferredShaders.gbufferShader && deferredShaders.gbufferSkinnedShader);
        const auto makeScene = [&](uint8_t base) {
            auto scene = std::make_shared<r::RenderInputs>();
            const r::Vertex vertices[3]{};
            const uint32_t indices[]{0, 1, 2};
            const auto vertex = resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
            const auto index = resources.Buffers().CreateIndex(indices, 3);
            for (uint32_t n = 0; n < 6; ++n) {
                r::RenderObject object;
                object.colorEligible = true;
                object.skinned = n >= 3;
                object.firstItem = n;
                object.itemCount = 1;
                object.world = object.worldInvTranspose = math::Matrix4::Identity();
                r::RenderMeshItem item;
                item.EditGeometry().vertexBuffer = item.EditGeometry().skinningVertexBuffer = vertex;
                item.EditGeometry().indexBuffer = index;
                item.EditGeometry().indexCount = item.EditGeometry().vertexCount = 3;
                item.material.valid = true;
                item.material.capabilities.gbufferEquivalentShader = true;
                item.material.gbufferParams[0] = static_cast<uint8_t>(base + (n * 2) % 3);
                scene->geometry.EditObjects().push_back(object);
                scene->items.push_back(item);
            }
            return scene;
        };
        r::Camera camera;
        r::RenderSettings settings;
        settings.geometry.gpuInstancing = false;
        const auto draw = [&](r::RenderViewResources& view, std::shared_ptr<const r::RenderInputs> scene) {
            r::RenderViewInputs context{{}, {renderer, resources, camera, settings, {}, ~0u}};
            context.viewResources = &view;
            r::RenderPassOutputs outputs;
            context.frustumCullingEnabled = false;
            context.renderInputs = std::move(scene);
            r::GBufferPass gbufferPass;
            renderer_test::ExecutePassOutsideGraph(gbufferPass, context, outputs);
        };
        const auto verify = [&](uint8_t base, size_t offset, r::ResourceHandle<r::ConstantBufferTag> expected) {
            const auto& deferred = resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>();
            ASSERT_GE(trace.draws.size(), offset + 6);
            for (size_t n = 0; n < 6; ++n) {
                EXPECT_EQ(trace.draws[offset + n].value, base + n % 3);
                EXPECT_EQ(trace.draws[offset + n].constants, expected);
                EXPECT_EQ(trace.draws[offset + n].shader, n < 3 ? deferred.gbufferShader : deferred.gbufferSkinnedShader);
            }
        };
        resources.Lifetime().AdvanceFrame();
        renderer.BeginCpuFrame(1);
        renderer.BeginFrame();
        const auto attempted = trace.attempted, created = trace.created, released = trace.released;
        draw(firstView, makeScene(1));
        draw(secondView, makeScene(4));
        renderer.WaitForCpuFrame();
        ASSERT_EQ(trace.draws.size(), 12u);
        verify(1, 0, firstView.gbufferMaterialCB);
        verify(4, 6, secondView.gbufferMaterialCB);
        EXPECT_EQ(trace.attempted, attempted);
        EXPECT_EQ(trace.created, created);
        EXPECT_EQ(trace.released, released);
        renderer.EndFrame();
        renderer.WaitForCpuFrame();
        resources.Lifetime().AdvanceFrame();
        renderer.BeginCpuFrame(2);
        renderer.BeginFrame();
        draw(firstView, makeScene(7));
        renderer.WaitForCpuFrame();
        ASSERT_EQ(trace.draws.size(), 18u);
        verify(7, 12, firstView.gbufferMaterialCB);
        EXPECT_EQ(trace.attempted, attempted);
        EXPECT_EQ(trace.created, created);
        EXPECT_EQ(trace.released, released);
        renderer.EndFrame();
        renderer.WaitForCpuFrame();
        const auto old = firstView.gbufferMaterialCB;
        resources.Lifetime().Reset();
        prepare();
        ASSERT_NE(firstView.gbufferMaterialCB, old);
        resources.Lifetime().AdvanceFrame();
        renderer.BeginCpuFrame(3);
        renderer.BeginFrame();
        const auto resetAttempted = trace.attempted, resetCreated = trace.created, resetReleased = trace.released;
        draw(firstView, makeScene(10));
        renderer.WaitForCpuFrame();
        ASSERT_EQ(trace.draws.size(), 24u);
        verify(10, 18, firstView.gbufferMaterialCB);
        EXPECT_EQ(trace.attempted, resetAttempted);
        EXPECT_EQ(trace.created, resetCreated);
        EXPECT_EQ(trace.released, resetReleased);
        renderer.EndFrame();
        renderer.WaitForCpuFrame();
        resources.Lifetime().PrepareRendererShutdown();
        renderer.Shutdown();
    }
};

/// @brief 順序付きのグループは一時確保なしで静的・スキン付き・ビューの値を保持する。
TEST_F(GBufferParameterReuseTest, OrderedGroupsPreserveStaticSkinnedAndViewValuesWithoutTemporaryAllocation)
{
    CheckGroups(false);
}

/// @brief スレッド付きのグループはビュー、フレーム、資源リセットをまたいで更新バイト列を所有する。
TEST_F(GBufferParameterReuseTest, ThreadedGroupsOwnUpdateBytesAcrossViewsFramesAndResourceReset)
{
    CheckGroups(true);
}

/// @brief ビューバッファがなければ作成失敗を保持し、次のパスで復旧する。
TEST_F(GBufferParameterReuseTest, MissingViewBufferRetainsCreationFailureAndNextPassRecovery)
{
    GBufferParameterTrace trace;
    GBufferTraceRenderer renderer(trace);
    r::ResourceManager resources(renderer);
    resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader = resources.Shaders().Load("GBufferReuseFixture.hlsl");
    r::Camera camera;
    r::RenderSettings settings;
    r::RenderViewResources view;
    r::RenderViewInputs context{{}, {renderer, resources, camera, settings, {}, ~0u}};
    r::RenderPassOutputs outputs;
    context.renderInputs = std::make_shared<const r::RenderInputs>();
    r::GBufferPass gbufferPass;
    // 資源の持ち主は、パスが最初に引いた時点で自分の定数を作る。別のビューで先に作らせ、このビューの定数の作成だけを数える。
    r::RenderViewResources warmupView;
    context.viewResources = &warmupView;
    renderer_test::ExecutePassOutsideGraph(gbufferPass, context, outputs);
    ASSERT_TRUE(resources.Get(warmupView.gbufferMaterialCB));
    const auto attempted = trace.attempted, created = trace.created;
    context.viewResources = &view;
    trace.failCreation = true;
    renderer_test::ExecutePassOutsideGraph(gbufferPass, context, outputs);
    EXPECT_FALSE(view.gbufferMaterialCB.IsValid());
    EXPECT_TRUE(trace.draws.empty());
    EXPECT_EQ(trace.attempted, attempted + 1u);
    EXPECT_EQ(trace.created, created);
    trace.failCreation = false;
    renderer_test::ExecutePassOutsideGraph(gbufferPass, context, outputs);
    EXPECT_TRUE(resources.Get(view.gbufferMaterialCB));
    EXPECT_EQ(trace.attempted, attempted + 2u);
    EXPECT_EQ(trace.created, created + 1u);
    renderer_test::ExecutePassOutsideGraph(gbufferPass, context, outputs);
    EXPECT_EQ(trace.attempted, attempted + 2u);
    EXPECT_EQ(trace.created, created + 1u);
}

/// @brief 準備済み材質がインスタンスごとの上書きを保持し、古い資源世代を拒否する。
TEST_F(GraphicsQualityShaderTest, PreparedMaterialKeepsPerInstanceOverridesAndRejectsStaleResourceGenerations)
{
    const auto shaderPath = m_temp.File("PreparedMaterial.hlsl").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(shaderPath,
        "cbuffer MaterialConstants : register(b2) { float4 albedo; uint code; float roughness; float2 padding; float metallic; float alphaCutoff; float2 uvTiling; float2 uvOffset; float2 tail; };\n"
        "float4 VSMain(uint id : SV_VertexID) : SV_Position { return float4(-1, -1, 0, 1); }\n"
        "float4 PSMain() : SV_Target { return albedo + float4(roughness + metallic + alphaCutoff + uvTiling.x + uvOffset.x, (float)(code & 1u), 0, 0); }\n"));
    ASSERT_TRUE(util::file_io::WriteText(shaderPath + ".meta",
        "[meta]\nguid='e9b2effacadb4498988de8262f913ca2'\n[shader]\nversion=1\n"
        "vertex='standard_surface_v1'\nsurface='metallic_roughness_v1'\nopacity='alpha_clip_v1'\nvariants='standard_surface_v1'\n"));
    const auto materialPath = m_temp.File("PreparedMaterial.mat").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(materialPath, "version=1\nshader='" + shaderPath
        + "'\n[params]\nalbedo=[0.1,0.2,0.3,1.0]\nroughness=0.5\n"));
    asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
    struct AssetLifetime {
        ~AssetLifetime() { asset::AssetManager::UnloadAll(); }
    } lifetime;
    scene::MaterialComponent red, green;
    red.SetMaterialPath(materialPath);
    green.SetMaterialPath(materialPath);
    ASSERT_TRUE(red.SyncMaterialAsset());
    ASSERT_TRUE(green.SyncMaterialAsset());
    auto* source = asset::AssetManager::Get<asset::MaterialAsset>(red.GetMaterialAsset());
    ASSERT_NE(source, nullptr);
    scene::PreparedMaterialParams prepared;
    prepared.source = source->ReadAuthoring();
    prepared.shaderPath = prepared.source->Data().shaderPath;
    prepared.shader = m_resources->Shaders().Load(source->Authoring().shaderPath);
    prepared.shaderEpoch = renderer::ShaderEpoch::Current(*m_resources);
    prepared.standardDescriptorVerified = true;
    ASSERT_TRUE(prepared.shader);
    ASSERT_EQ(m_resources->Shaders().GetCapabilities(prepared.shader).vertex, renderer::ShaderVertexContract::STANDARD_SURFACE);
    prepared.descriptor = std::make_shared<const renderer::ShaderDescriptor>(m_resources->Get(prepared.shader)->GetDescriptor());
    prepared.bytes.assign(prepared.descriptor->cbufferSize, 0);
    asset::InitDefaultMaterialParams(*prepared.descriptor, prepared.bytes);
    asset::ApplyMaterialAssetParams(*source, *prepared.descriptor, prepared.bytes);
    auto redEdit = red.BeginAuthoringEdit();
    redEdit.Draft().paramOverrides["albedo"] = {1,0,0,1};
    ASSERT_NE(redEdit.Commit(red), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
    auto greenEdit = green.BeginAuthoringEdit();
    greenEdit.Draft().paramOverrides["albedo"] = {0,1,0,1};
    greenEdit.Draft().integerParamOverrides["code"] = {4294967295LL};
    ASSERT_NE(greenEdit.Commit(green), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
    const auto verify = [&](scene::MaterialComponent& component, uint32_t expectedChannel, float expectedRoughness) {
        auto* material = scene::SyncMaterialSlotPrepared(component, 0, *m_resources, false, 50, &prepared);
        ASSERT_NE(material, nullptr);
        const auto& descriptor = m_resources->Get(material->shader)->GetDescriptor();
        const auto* albedo = descriptor.FindVar("albedo");
        const auto* roughness = descriptor.FindVar("roughness");
        ASSERT_NE(albedo, nullptr);
        ASSERT_NE(roughness, nullptr);
        float color[4]{};
        float value = 0;
        std::memcpy(color, material->paramData.data() + albedo->offset, sizeof(color));
        std::memcpy(&value, material->paramData.data() + roughness->offset, sizeof(value));
        EXPECT_FLOAT_EQ(color[expectedChannel], 1);
        EXPECT_FLOAT_EQ(color[1u - expectedChannel], 0);
        EXPECT_FLOAT_EQ(value, expectedRoughness);
        if (expectedChannel == 1) {
            const auto* code = descriptor.FindVar("code");
            ASSERT_NE(code, nullptr);
            uint32_t integer = 0;
            std::memcpy(&integer, material->paramData.data() + code->offset, sizeof(integer));
            EXPECT_EQ(integer, UINT32_MAX);
        }
    };
    verify(red, 0, 0.5f);
    verify(green, 1, 0.5f);
    EXPECT_NE(red.material->paramsBuffer, green.material->paramsBuffer);
    auto assetEdit = source->BeginAuthoringEdit();
    assetEdit.Draft().params["roughness"] = {0.75f};
    ASSERT_NE(assetEdit.Commit(*source), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
    ASSERT_TRUE(m_resources->Shaders().Reload(source->Authoring().shaderPath));
    verify(red, 0, 0.75f);
    verify(green, 1, 0.75f);
    prepared.shaderEpoch = renderer::ShaderEpoch::Current(*m_resources);
    prepared.descriptor = std::make_shared<const renderer::ShaderDescriptor>(m_resources->Get(prepared.shader)->GetDescriptor());
    m_resources->Release(prepared.shader);
    verify(red, 0, 0.75f);
    verify(green, 1, 0.75f);
    const auto preparedEpoch = prepared.shaderEpoch;
    prepared.shaderEpoch.resources = {preparedEpoch.resources.GetInstanceId() ^ 1u, preparedEpoch.resources.GetGeneration()};
    verify(red, 0, 0.75f);
    verify(green, 1, 0.75f);
    prepared.shaderEpoch = preparedEpoch;
    m_resources->Lifetime().Reset();
    verify(red, 0, 0.75f);
    verify(green, 1, 0.75f);
}

/// @brief GBuffer は同じ値をグループ化し、インスタンスの材質バッファを変更しない。
TEST_F(GraphicsQualityShaderTest, GBufferGroupsEqualValuesWithoutMutatingInstanceMaterialBuffers)
{
    m_camera.m_aspect = 1.0f;
    const r::Vertex vertices[] = {
        {{-0.22f,-0.6f,3},{0,0,-1},{1,0,0},{0,1}}, {{-0.22f,0.6f,3},{0,0,-1},{1,0,0},{0,0}},
        {{0.22f,0.6f,3},{0,0,-1},{1,0,0},{1,0}}, {{0.22f,-0.6f,3},{0,0,-1},{1,0,0},{1,1}}
    };
    const uint32_t indices[]{0,1,2,0,2,3};
    const auto vertexBuffer = m_resources->Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
    const auto indexBuffer = m_resources->Buffers().CreateIndex(indices, 6);
    auto scene = std::make_shared<r::RenderInputs>();
    std::array<float, 24> parameters{};
    parameters[0] = parameters[3] = parameters[6] = parameters[7] = parameters[12] = parameters[13] = 1;
    parameters[5] = parameters[16] = 0.5f;
    for (uint32_t index = 0; index < 3; ++index) {
        r::RenderObject object;
        object.colorEligible = true;
        object.firstItem = index;
        object.itemCount = 1;
        object.world = math::Matrix4::Translate({(static_cast<float>(index) - 1.0f) * 0.65f, 0, 0});
        object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(object.world);
        r::RenderMeshItem item;
        item.EditGeometry().vertexBuffer = vertexBuffer;
        item.EditGeometry().indexBuffer = indexBuffer;
        item.EditGeometry().indexCount = 6;
        item.EditGeometry().vertexCount = 4;
        item.material.valid = item.material.directGBufferParams = item.material.doubleSided = true;
        item.material.capabilities.gbufferEquivalentShader = true;
        item.material.paramsBuffer = m_resources->Buffers().CreateConstant(96);
        std::memcpy(item.material.gbufferParams.data(), parameters.data(), sizeof(parameters));
        scene->geometry.EditObjects().push_back(object);
        scene->items.push_back(item);
    }
    ASSERT_NE(scene->items[0].material.paramsBuffer, scene->items[1].material.paramsBuffer);
    const auto output = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(r::GBUFFER_COLOR_COUNT));
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    common.frameCB = m_frame;
    viewRes.advancedGraphicsCB = m_advanced;
    common.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    common.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB = m_resources->Buffers().CreateConstant(sizeof(r::PunctualShadowConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader = m_resources->Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferInstancedShader = m_resources->Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBufferInstanced.hlsl");
    ASSERT_TRUE(output && m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader && m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferInstancedShader);
    r::RenderSettings settings;
    settings.geometry.gpuInstancing = true;
    for (uint32_t frame = 0; frame < 6; ++frame) {
        SCOPED_TRACE(frame);
        if (frame == 1) {
            const float green[]{0,1,0};
            std::memcpy(scene->items[1].material.gbufferParams.data(), green, sizeof(green));
        }
        const auto savedParams = scene->items;
        if (frame == 2) for (auto& item : scene->items) {
            const float blue[]{0,0,1};
            std::memcpy(item.material.gbufferParams.data(), blue, sizeof(blue));
            item.material.directGBufferParams = false;
        }
        if (frame >= 4) for (uint32_t index = 0; index < scene->items.size(); ++index) {
            float color[3]{};
            color[(index + frame - 4) % 3] = 1.0f;
            auto& material = scene->items[index].material;
            std::memcpy(material.gbufferParams.data(), color, sizeof(color));
            material.directGBufferParams = false;
        }
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, output, ~0u}};
        context.viewResources = &viewRes;
        r::RenderPassOutputs outputs;
        context.width = context.height = 8;
        context.isDeferred = true;
        context.frustumCullingEnabled = false;
        context.renderInputs = scene;
        context.resourceRegistry.BindTarget(renderer::resname::GBUFFER, output);
        r::GBufferPass concretePass;
        r::IRenderPass& pass = concretePass;
        r::PassBuilder builder;
        pass.Setup(builder, context);
        r::PassResources access(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
        Begin();
        if (frame <= 1) for (const auto& item : scene->items)
            m_resources->Update(item.material.paramsBuffer, item.material.gbufferParams.data(), 96);
        context.passResources = &access;
        pass.Execute(access, context, outputs);
        context.passResources = nullptr;
        EXPECT_EQ(outputs.stats.drawCalls, frame == 0 || frame == 2 ? 1 : 3);
        EXPECT_EQ(outputs.stats.instancedDrawsSaved, frame == 0 || frame == 2 ? 2 : 0);
        EXPECT_EQ(outputs.stats.triangleCount, 6);
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(output, *m_resources, pixels, width, height));
        for (uint32_t object = 0; object < 3; ++object) {
            const uint32_t x = object == 0 ? 1u : object == 1 ? 4u : 6u;
            const uint32_t expectedChannel = frame >= 4 ? (object + frame - 4) % 3
                : frame == 2 ? 2u : frame > 0 && object == 1 ? 1u : 0u;
            for (uint32_t channel = 0; channel < 3; ++channel)
                EXPECT_NEAR(pixels[(4u * 8u + x) * 4u + channel], channel == expectedChannel ? 1.0f : 0.0f, 0.005f);
            EXPECT_TRUE(m_resources->Get(scene->items[object].material.paramsBuffer));
        }
        if (frame == 2) {
            scene->items = savedParams;
        }
    }
    r::ReleaseInstanceBatchCaches(*m_resources);
}

class TaaHistoryLifetimeTest : public testkit::Fixture {};

/// @brief 色の片側だけの場合は再試行し、位相履歴が途中で尽きた場合は基本の TAA に戻す。
TEST_F(TaaHistoryLifetimeTest, PartialAllocationsRetireAndRecoverAtTheExpectedBoundary)
{
    testkit::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    // 破棄後に「無効になったこと」を確かめるため、解放前のハンドルを控えておく。
    r::ResourceHandle<r::RenderTargetTag> lastColorB;
    r::ResourceHandle<r::ConstantBufferTag> lastCycleCB;
    std::array<r::ResourceHandle<r::RenderTargetTag>, r::TaaCycleCB::PHASE_COUNT> lastPhases{};
    {
        r::TaaHistoryResources history;
        device.m_failTargetAfter = 1;
        history.Prepare(resources, 8, 8);
        EXPECT_FALSE(history.ColorA().IsValid());
        EXPECT_FALSE(history.ColorB().IsValid());
        EXPECT_EQ(device.m_targetsAlive, 0u);

        // 2 枚の基本履歴と最初の位相だけ成功させ、途中までの位相を公開しないことを調べる。
        device.m_failTargetAfter = 3;
        history.Prepare(resources, 8, 8);
        ASSERT_TRUE(resources.Get(history.ColorA()));
        ASSERT_TRUE(resources.Get(history.ColorB()));
        EXPECT_EQ(device.m_targetsAlive, 2u);
        for (size_t i = 0; i < r::TaaCycleCB::PHASE_COUNT; ++i) {
            EXPECT_FALSE(history.PhaseHistory(i).IsValid());
        }
        device.m_failTargetAfter = -1;
        history.Prepare(resources, 8, 8);
        EXPECT_FALSE(history.PhaseHistory(0).IsValid());

        // 解像度変更で失敗状態を解除し、再確保した全ハンドルをビューとともに解放する。
        const auto staleColorA = history.ColorA();
        history.Prepare(resources, 16, 16);
        EXPECT_FALSE(resources.Get(staleColorA));
        for (size_t i = 0; i < r::TaaCycleCB::PHASE_COUNT; ++i) {
            lastPhases[i] = history.PhaseHistory(i);
            ASSERT_TRUE(resources.Get(lastPhases[i]));
        }
        lastColorB = history.ColorB();
        lastCycleCB = history.CycleCB();
    }
    EXPECT_FALSE(resources.Get(lastColorB));
    EXPECT_FALSE(resources.Get(lastCycleCB));
    EXPECT_EQ(device.m_targetsAlive, 0u);
    for (const auto phase : lastPhases) {
        EXPECT_FALSE(resources.Get(phase));
    }
}

/// @brief TAA 資源を遅延退役させ、古い履歴なしで再作成する。
TEST_F(GraphicsQualityShaderTest, TaaResourcesAreLazyRetiredAndRecreatedWithoutOldHistory)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& view = rendering.View(91);
    r::RenderSettings settings;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_FALSE(view.taa.ColorA().IsValid());
    EXPECT_FALSE(view.taa.ColorB().IsValid());
    settings.postProcess.fxaaEnabled = false;
    settings.taa.enabled = true;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    const auto oldA = view.taa.ColorA(), oldB = view.taa.ColorB();
    ASSERT_TRUE(m_resources->Get(oldA));
    ASSERT_TRUE(m_resources->Get(oldB));
    EXPECT_EQ(m_resources->Get(oldA)->GetColorCount(), 2u);
    settings.graph.passOverrides.push_back({"TAA", false});
    EXPECT_FALSE(settings.IsTaaActive());
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_EQ(m_resources->Get(oldA), nullptr);
    EXPECT_EQ(m_resources->Get(oldB), nullptr);
    EXPECT_FALSE(view.taa.valid);
    settings.graph.passOverrides.clear();
    EXPECT_TRUE(settings.IsTaaActive());
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_NE(view.taa.ColorA(), oldA);
    EXPECT_FALSE(view.taa.valid);
    const auto newA = view.taa.ColorA();
    settings.taa.enabled = false;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_EQ(m_resources->Get(newA), nullptr);
    EXPECT_FALSE(view.taa.ColorA().IsValid());
    EXPECT_FALSE(view.taa.ColorB().IsValid());
}
/// @brief サンプリングする HDR 合成資源の色面の数は設定から決め (実体はグラフが所有する)、モード切り替え時に以前の履歴を拒否する。
TEST_F(GraphicsQualityShaderTest, SampledHdrCompositeIsLazyAndSwitchingModesRejectsOldHistory)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& view = rendering.View(93);
    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::DeferredPlus;
    settings.clustered.enabled = settings.clustered.manyLights = true;
    settings.taa.enabled = true;
    settings.postProcess.fxaaEnabled = false;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_EQ(view.ldrColorCount, 2u);
    view.taa.valid = view.taa.provider.valid = true;
    settings.clustered.forceAllLights = true;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_EQ(view.ldrColorCount, 1u);
    EXPECT_FALSE(view.taa.valid);
    EXPECT_FALSE(view.taa.provider.valid);
    settings.clustered.forceAllLights = false;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_EQ(view.ldrColorCount, 2u);
    settings.taa.enabled = false;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    EXPECT_EQ(view.ldrColorCount, 1u);
    EXPECT_FALSE(view.taa.ColorA().IsValid());
}
/// @brief 資源管理者を交互に使い、一方をリセットしても地形を描画する。
TEST_F(GraphicsQualityShaderTest, TerrainRendersWhenManagersAlternateAndOneResets)
{
    r::ResourceManager second(*m_bundle.renderer);
    for (uint32_t step = 0; step < 4; ++step) {
        SCOPED_TRACE(step);
        auto& resources = (step % 2 == 0) ? *m_resources : second;
        if (step == 3) {
            resources.Lifetime().Reset();
        }
        const uint8_t white[]{255,255,255,255}, indicesPixels[]{0,0,0,0}, weights[]{255,0,0,0};
        const auto color = resources.Textures().Create(white, 1, 1);
        const auto splat = resources.Textures().Create(indicesPixels, 1, 1);
        const auto weight = resources.Textures().Create(weights, 1, 1);
        r::TerrainLayerGpu layer;
        layer.diffuseIndex = layer.normalIndex = layer.aoRoughnessIndex = layer.heightIndex = resources.Get(color)->GetBindlessIndex();
        layer.normalStrength = 0;
        layer.roughness = 0.2f;
        const auto layers = resources.Buffers().CreateStructured(&layer, 1, sizeof(layer));
        const r::Vertex vertices[] = {
            {{-1,-1,3},{0,0,-1},{1,0,0},{0,1}}, {{-1,1,3},{0,0,-1},{1,0,0},{0,0}},
            {{1,1,3},{0,0,-1},{1,0,0},{1,0}}, {{1,-1,3},{0,0,-1},{1,0,0},{1,1}}
        };
        const uint32_t indexData[]{0,1,2,0,2,3};
        r::RenderTerrainPatch patch;
        patch.vertexBuffer = resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
        const auto index = resources.Buffers().CreateIndex(indexData, 6);
        patch.indexBufferLOD = {index, index, index};
        patch.indexCountLOD = {6, 6, 6};
        patch.aabbMin = {-1, -1, 3};
        patch.aabbMax = {1, 1, 3};
        r::RenderTerrainInput terrain;
        terrain.constants.worldMatrix = math::Matrix4::Identity();
        terrain.constants.layerCount = 1;
        terrain.constants.layerBufferIndex = resources.Get(layers)->GetBindlessIndex();
        terrain.constants.terrainParams = {2,2,0,0};
        terrain.splatIndices = splat;
        terrain.splatWeights = weight;
        terrain.patches.push_back(patch);
        auto scene = std::make_shared<r::RenderInputs>();
        scene->EditView().terrains.push_back(terrain);
        const auto output = resources.RenderTargets().Create(8,8,r::CameraDepthTargetDesc(3));
        auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
        r::RenderViewResources viewRes;
        viewRes.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
        renderer_test::AcquireEmptyOwner<r::ShadowResources>(resources).shadowCB = resources.Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
        common.lightCB = resources.Buffers().CreateConstant(sizeof(r::LightConstantsCB));
        r::RenderSettings settings;
        r::RenderViewInputs context{{}, {*m_bundle.renderer, resources, m_camera, settings, output, ~0u}};
        context.viewResources = &viewRes;
        r::RenderPassOutputs outputs;
        context.width = context.height = 8;
        context.isDeferred = true;
        context.frustumCullingEnabled = false;
        context.renderInputs = scene;
        context.resourceRegistry.BindTarget(renderer::resname::GBUFFER, output);
        r::TerrainGBufferPass concretePass;
        r::IRenderPass& pass = concretePass;
        r::PassBuilder builder;
        pass.Setup(builder, context);
        r::PassResources access(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
        resources.Lifetime().AdvanceFrame();
        m_bundle.renderer->BeginFrame();
        m_open = true;
        const r::AdvancedGraphicsCB advanced{};
        const r::ShadowConstantsCB shadow{};
        const r::LightConstantsCB light{};
        resources.Update(viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
        resources.Update(resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB, &shadow, sizeof(shadow));
        resources.Update(common.lightCB, &light, sizeof(light));
        m_bundle.renderer->SetRenderTarget(output, resources);
        m_bundle.renderer->Clear({0, 0, 0, 0});
        context.passResources = &access;
        pass.Execute(access, context, outputs);
        context.passResources = nullptr;
        m_bundle.renderer->SetRenderTarget({}, resources);
        m_bundle.renderer->EndFrame();
        m_open = false;
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(output, resources, pixels, width, height));
        ASSERT_EQ(width, 8u);
        ASSERT_EQ(height, 8u);
        const auto center = (4 * 8 + 4) * 4;
        EXPECT_GT(pixels[center], 0.9f);
        EXPECT_NEAR(pixels[center + 3], 0.2f, 0.005f);
    }
}

/// @brief Forward のスキン付き面が環境の鏡面反射を受ける。
TEST_F(GraphicsQualityShaderTest, ForwardSkinnedSurfaceReceivesEnvironmentSpecular)
{
    const auto shader = m_resources->Shaders().Load("Assets/Shaders/Material/Skinned/SkinnedPBR.hlsl");
    ASSERT_TRUE(shader);
    const r::SkinnedVertex vertices[] = {
        {{-1,-1,3},{0,0,-1},{1,0,0},{0,1},{0,0,0,0},{1,0,0,0}},
        {{-1,1,3},{0,0,-1},{1,0,0},{0,0},{0,0,0,0},{1,0,0,0}},
        {{1,1,3},{0,0,-1},{1,0,0},{1,0},{0,0,0,0},{1,0,0,0}},
        {{1,-1,3},{0,0,-1},{1,0,0},{1,1},{0,0,0,0},{1,0,0,0}}
    };
    const uint32_t indices[]{0,1,2,0,2,3};
    r::RenderMeshItem item;
    item.EditGeometry().vertexBuffer = item.EditGeometry().skinningVertexBuffer = m_resources->Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::SkinnedVertex));
    item.EditGeometry().indexBuffer = m_resources->Buffers().CreateIndex(indices, 6);
    item.EditGeometry().indexCount = 6;
    item.EditGeometry().vertexCount = 4;
    std::array<float, 64> material{};
    material[0] = material[1] = material[2] = material[3] = material[4] = 1;
    material[5] = 0.2f;
    material[12] = material[13] = 1;
    item.material.doubleSided = true;
    item.material.valid = true;
    item.material.shader = shader;
    item.material.paramsBuffer = m_resources->Buffers().CreateConstant(sizeof(material));
    std::array<math::Matrix4, r::RENDER_SKINNING_BONES> bones;
    bones.fill(math::Matrix4::Identity());
    r::RenderObject object;
    object.skinned = true;
    object.colorEligible = true;
    object.itemCount = 1;
    object.skinningPalette = m_resources->Buffers().CreateConstant(sizeof(bones));
    auto scene = std::make_shared<r::RenderInputs>();
    scene->geometry.EditObjects().push_back(object);
    scene->items.push_back(item);
    const auto hdr = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(1));
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    common.frameCB = m_frame;
    viewRes.advancedGraphicsCB = m_advanced;
    common.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    common.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut = m_white;
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, hdr, ~0u}};
    context.viewResources = &viewRes;
    context.iblIrradiance = context.iblPrefilter = m_resources->RenderTargets().GetCubemapTexture(m_cube);
    r::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.frustumCullingEnabled = false;
    context.Lighting().shadowStrength = 0;
    context.Lighting().lightData.lightIntensity = 0;
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    m_data.iblIntensity = 1;
    m_data.iblDiffuseScale = 0;
    m_data.iblSpecularScale = 1;

    Begin();
    for (uint32_t face = 0; face < 6; ++face) {
        m_bundle.renderer->SetRenderTargetFace(m_cube, face, 0, *m_resources);
        m_bundle.renderer->Clear({0.2f,0.4f,0.8f,1});
    }
    m_resources->Update(item.material.paramsBuffer, material.data(), sizeof(material));
    m_resources->Update(object.skinningPalette, bones.data(), sizeof(bones));
    r::ForwardOpaquePass forwardPass;
    renderer_test::ExecutePassOutsideGraph(forwardPass, context, outputs);
    End();

    std::vector<float> pixels;
    uint32_t width = 0, height = 0;
    ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(hdr, *m_resources, pixels, width, height));
    const auto center = (4 * 8 + 4) * 4;
    EXPECT_GT(pixels[center + 2], 0.5f);
    EXPECT_GT(pixels[center + 2], pixels[center + 1] * 1.5f);
}

/// @brief TAA は現在のビューが速度を書き込むまで古い速度を使わない。
TEST_F(GraphicsQualityShaderTest, TaaIgnoresOldVelocityUntilTheCurrentViewWritesIt)
{
    const auto copy = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    const auto hdr = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(1));
    const auto velocity = m_resources->RenderTargets().Create(8,8,{1,r::Format::RGBA16F,false});
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    common.frameCB = m_frame;
    viewRes.advancedGraphicsCB = m_advanced;
    // TAA の資源は、持ち主 (共通・ポスト) とビューごとの履歴へ分けて用意する。
    // TAA はクラスター照明の定数も束縛する。値を書くビューの準備を通さないので、束縛させない。
    (void)renderer_test::AcquireEmptyOwner<r::ClusterLightResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    postProcessRes.postprocCB = m_post;
    postProcessRes.taaShader = m_taa;
    postProcessRes.taaPSO = m_opaque;
    r::RenderViewResources view;
    view.advancedGraphicsCB = m_advanced;
    view.taa.Prepare(*m_resources, 8, 8);
    ASSERT_TRUE(view.taa.ColorA().IsValid() && view.taa.ColorB().IsValid());
    r::RenderSettings settings;
    settings.taa.enabled = true;
    settings.postProcess.fxaaEnabled = false;
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
    context.viewResources = &viewRes;
    context.width = context.height = 8;
    context.viewResources = &view;
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::LDR, m_delta);
    context.resourceRegistry.BindTarget(renderer::resname::VELOCITY, velocity);
    // TAA を使うかはビューを組む側が決める (RenderSettings::IsTaaActive)。ここでは設定どおり使う状態を直接置く。
    context.taaActive = settings.IsTaaActive();
    r::TaaPass pass{true, false};
    r::RenderPassOutputs passOutputs;
    m_data.taaFeedback = 0.9f;
    m_data.prevViewProjection = m_camera.GetGpuViewProjection();
    for (bool written : {false, true}) {
        view.taa.flip = false;
        context.Res().Blackboard(fbzz::renderer::bbkey::VELOCITY_WRITTEN) = written;
        Begin();
        Probe(view.taa.ColorA(), {0, -1});
        m_bundle.renderer->SetRenderTarget(hdr, *m_resources);
        m_bundle.renderer->Clear({0, 0, 0, 1});
        m_bundle.renderer->SetRenderTarget(velocity, *m_resources);
        m_bundle.renderer->Clear({1, 0, 1, 0});
        m_bundle.renderer->SetRenderTarget(m_delta, *m_resources);
        auto draw = Draw(copy);
        draw.textures[5] = m_current;
        m_bundle.renderer->Submit(draw, *m_resources);
        fbzz::renderer_test::ExecutePassOutsideGraph(pass, context, passOutputs);
        ASSERT_TRUE(view.taa.valid);
        End();
        // TAA は履歴 B へ書くので、そこから中央の画素を読む。
        std::vector<float> pixels;
        uint32_t pixelWidth = 0, pixelHeight = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(view.taa.ColorB(), *m_resources, pixels, pixelWidth, pixelHeight));
        const math::Vector4 color{pixels[(4 * 8 + 4) * 4], 0.0f, 0.0f, 0.0f};
        if (written) {
            EXPECT_LT(color.x, 0.01f);
        } else {
            EXPECT_GT(color.x, 0.3f);
        }
    }
}

/// @brief 移動するカットアウトの速度描画がテクスチャと材質の穴を保持する。
TEST_F(GraphicsQualityShaderTest, MovingCutoutVelocityPreservesTextureAndMaterialHoles)
{
    const r::Vertex vertices[] = {
        {{-1,-1,3},{0,0,-1},{1,0,0},{0,1}}, {{-1,1,3},{0,0,-1},{1,0,0},{0,0}},
        {{1,1,3},{0,0,-1},{1,0,0},{1,0}}, {{1,-1,3},{0,0,-1},{1,0,0},{1,1}}
    };
    const uint32_t indices[]{0,1,2,0,2,3};
    auto scene = std::make_shared<r::RenderInputs>();
    r::RenderObject object;
    object.colorEligible = true;
    object.itemCount = 1;
    object.previousWorld.m[0][3] = -0.5f;
    scene->geometry.EditObjects().push_back(object);
    r::RenderMeshItem item;
    item.EditGeometry().vertexBuffer = m_resources->Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
    item.EditGeometry().indexBuffer = m_resources->Buffers().CreateIndex(indices, 6);
    item.EditGeometry().indexCount = 6;
    item.EditGeometry().vertexCount = 4;
    item.material.alphaCutoff = 0.5f;
    scene->items.push_back(item);
    const uint8_t transparent[]{255,255,255,0};
    const auto alphaTexture = m_resources->Textures().Create(transparent, 1, 1);
    const auto hdr = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(1));
    const auto velocity = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(1));
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    common.frameCB = m_frame;
    viewRes.advancedGraphicsCB = m_advanced;
    common.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    auto& velocityRes = fbzz::renderer_test::AcquireEmptyOwner<r::VelocityResources>(*m_resources);
    velocityRes.velocityShader = m_resources->Shaders().Load("Assets/Shaders/Motion/Velocity.hlsl");
    // 検出力の確認だけは旧シェーダーを注入し、本番アセットを書き換えない。
    if (const char* mutation = util::ReadEnvironmentVariable("FBZZ_GRAPHICS_QUALITY_MUTATION");
        mutation && std::string_view(mutation) == "velocity-alpha")
        velocityRes.velocityAlphaShader = velocityRes.velocityShader;
    r::RenderSettings settings;
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, velocity, ~0u}};
    context.viewResources = &viewRes;
    r::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.frustumCullingEnabled = false;
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::VELOCITY, velocity);
    m_data.prevViewProjection = m_camera.GetGpuViewProjection();
    ASSERT_TRUE(item.Geometry().vertexBuffer && item.Geometry().indexBuffer && alphaTexture && hdr && velocity && velocityRes.velocityShader);

    for (bool instancing : {false, true}) for (uint32_t mode = 0; mode < 4; ++mode) {
        SCOPED_TRACE(::testing::Message() << "instancing=" << instancing << ", mode=" << mode);
        settings.geometry.gpuInstancing = instancing;
        auto& material = scene->items[0].material;
        std::array<float, 24> parameters{};
        parameters[3] = mode == 2 ? 0.0f : 1.0f;
        parameters[12] = parameters[13] = 1.0f;
        parameters[16] = 0.5f;
        std::memcpy(material.gbufferParams.data(), parameters.data(), sizeof(parameters));
        const uint32_t textureMask = mode == 1 ? 1u : 0u;
        std::memcpy(material.gbufferParams.data() + 80, &textureMask, sizeof(textureMask));
        material.textures[0] = alphaTexture;
        Begin();
        m_bundle.renderer->SetRenderTarget(hdr, *m_resources);
        m_bundle.renderer->Clear({0, 0, 0, 1});
        r::VelocityPass concretePass;
        r::IRenderPass& pass = concretePass;
        r::PassBuilder builder;
        pass.Setup(builder, context);
        r::PassResources access(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
        pass.Execute(access, context, outputs);
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(velocity, *m_resources, pixels, width, height));
        ASSERT_EQ(width, 8u);
        ASSERT_EQ(height, 8u);
        const auto center = (4 * 8 + 4) * 4;
        const bool visible = mode == 0 || mode == 3;
        EXPECT_NEAR(pixels[center + 2], visible ? 1.0f : 0.0f, 0.001f);
        if (visible) {
            EXPECT_GT(pixels[center], 0.05f);
        } else {
            EXPECT_NEAR(pixels[center], 0.0f, 0.001f);
        }
    }
}

/// @brief MotionBlurPass を単体で 1 回実行する。ビュー専用の結果は view へ書かれる。
/// @param[in,out] context 実行に使う入力。viewResources は view へ向け直される。
/// @param[in,out] view モーションブラーの結果と拡張グラフィックス定数バッファを持つビュー資源。
/// @param[in] readsVelocity 速度バッファを読むと申告するか。
void RunMotionBlurOnce(r::RenderViewInputs& context, r::RenderViewResources& view, bool readsVelocity)
{
    context.viewResources = &view;
    r::MotionBlurPass concretePass(readsVelocity);
    r::IRenderPass& pass = concretePass;
    r::PassBuilder builder;
    pass.Setup(builder, context);
    r::PassResources access(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    r::RenderPassOutputs outputs;
    pass.Execute(access, context, outputs);
}

/// @brief モーションブラーはラスタジッターを除き、カメラ移動を維持する。
TEST_F(GraphicsQualityShaderTest, MotionBlurRemovesRasterJitterAndPreservesCameraMotion)
{
    std::array<uint8_t, 8 * 8 * 4> source{};
    source[(4 * 8 + 4) * 4] = 255;
    const auto texture = m_resources->Textures().Create(source.data(), 8, 8);
    const auto copy = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    const auto hdr = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(1));
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    common.frameCB = m_frame;
    viewRes.advancedGraphicsCB = m_advanced;
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    postProcessRes.motionBlurShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Motion/MotionBlur.cs.hlsl");
    r::RenderViewResources view;
    view.advancedGraphicsCB = m_advanced;
    // ジッター補正を除いた一時コピーで、静止画の回帰検出を確認できるようにする。
    if (const char* mutation = util::ReadEnvironmentVariable("FBZZ_GRAPHICS_QUALITY_MUTATION");
        mutation && std::string_view(mutation) == "motion-jitter") {
        std::ifstream input(std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT) / "PostProcess/Motion/MotionBlur.cs.hlsl");
        ASSERT_TRUE(input);
        std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        constexpr std::string_view before = "(uv - jitterUV) - NdcToUv(prevClip.xy)";
        const auto location = source.find(before);
        ASSERT_NE(location, std::string::npos);
        source.replace(location, before.size(), "uv - NdcToUv(prevClip.xy)");
        const auto path = m_temp.File("Shaders/MotionBlurMutation.cs.hlsl");
        std::ofstream output(path);
        ASSERT_TRUE(output);
        output << source;
        output.close();
        ASSERT_TRUE(output);
        postProcessRes.motionBlurShader = m_resources->Shaders().Load(path.generic_string());
    }
    const auto motionBlurResult = m_resources->RenderTargets().CreateComputeTexture(8,8); // 実体はグラフの一時資源。ここでは論理名へ束縛して渡す。
    r::RenderSettings settings;
    settings.motionBlur.enabled = true;
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
    context.viewResources = &viewRes;
    context.width = context.height = 8;
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTexture(renderer::resname::MOTION_BLUR_RESULT, motionBlurResult);
    m_data.motionBlurStrength = 1;
    m_data.motionBlurSamples = 32;
    m_data.screenWidth = m_data.screenHeight = 8;
    ASSERT_TRUE(texture && copy && hdr && postProcessRes.motionBlurShader && motionBlurResult);

    for (auto projection : {r::ProjectionMode::Perspective, r::ProjectionMode::Orthographic})
    for (bool moving : {false, true}) for (float jitter : {-0.375f, 0.0f, 0.375f}) {
        SCOPED_TRACE(::testing::Message() << "moving=" << moving << ", jitter=" << jitter);
        m_camera.m_projection = projection;
        auto previous = m_camera;
        if (moving) {
            previous.m_position.x -= 100.0f;
        }
        m_data.prevViewProjection = previous.GetGpuViewProjection();
        m_data.taaJitterX = 2.0f * jitter / 8.0f;
        m_data.taaJitterY = -2.0f * jitter / 8.0f;
        Begin();
        const auto frame = r::MakeCameraFrameCB(m_camera, m_data.taaJitterX, m_data.taaJitterY);
        m_resources->Update(m_frame, &frame, sizeof(frame));
        m_bundle.renderer->SetRenderTarget(hdr, *m_resources);
        m_bundle.renderer->Clear({0, 0, 0, 1});
        auto draw = Draw(copy);
        draw.textures[5] = texture;
        m_bundle.renderer->Submit(draw, *m_resources);
        RunMotionBlurOnce(context, view, false);
        m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
        draw.textures[5] = motionBlurResult;
        m_bundle.renderer->Submit(draw, *m_resources);
        End();
        if (moving) {
            EXPECT_LT(Read().x, 0.99f);
        } else {
            EXPECT_NEAR(Read().x, 1.0f, 0.002f);
        }
    }
}

/// @brief モーションブラーは現在のビューが速度を書き込むまで古い速度を使わない。
TEST_F(GraphicsQualityShaderTest, MotionBlurIgnoresOldVelocityUntilTheCurrentViewWritesIt)
{
    const auto copy = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    const auto hdr = m_resources->RenderTargets().Create(8,8,r::CameraDepthTargetDesc(1));
    const auto velocity = m_resources->RenderTargets().Create(8,8,{1,r::Format::RGBA16F,false});
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    common.frameCB = m_frame;
    viewRes.advancedGraphicsCB = m_advanced;
    fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources).motionBlurShader
        = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Motion/MotionBlur.cs.hlsl");
    r::RenderViewResources view;
    view.advancedGraphicsCB = m_advanced;
    const auto motionBlurResult = m_resources->RenderTargets().CreateComputeTexture(8,8); // 実体はグラフの一時資源。ここでは論理名へ束縛して渡す。
    r::RenderSettings settings;
    settings.motionBlur.enabled = true;
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
    context.viewResources = &viewRes;
    context.width = context.height = 8;
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::VELOCITY, velocity);
    context.resourceRegistry.BindTexture(renderer::resname::MOTION_BLUR_RESULT, motionBlurResult);
    m_data.motionBlurStrength = 1;
    m_data.motionBlurSamples = 32;
    m_data.screenWidth = m_data.screenHeight = 8;
    m_data.prevViewProjection = m_camera.GetGpuViewProjection();
    for (bool written : {false, true}) {
        context.Res().Blackboard(fbzz::renderer::bbkey::VELOCITY_WRITTEN) = written;
        Begin();
        m_bundle.renderer->SetRenderTarget(velocity, *m_resources);
        m_bundle.renderer->Clear({1, 0, 1, 0});
        m_bundle.renderer->SetRenderTarget(hdr, *m_resources);
        m_bundle.renderer->Clear({0, 0, 0, 1});
        auto draw = Draw(copy);
        draw.textures[5] = m_current;
        m_bundle.renderer->Submit(draw, *m_resources);
        RunMotionBlurOnce(context, view, true);
        m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
        draw.textures[5] = motionBlurResult;
        m_bundle.renderer->Submit(draw, *m_resources);
        End();
        const auto color = Read();
        if (written) {
            EXPECT_GT(color.x, 0.04f);
        } else {
            EXPECT_LT(color.x, 0.01f);
        }
    }
}

/// @brief 速度を無効化してもビューグラフで TAA とモーションブラーが動作する。
TEST_F(GraphicsQualityShaderTest, ViewGraphKeepsTaaAndMotionBlurWorkingWhenVelocityIsDisabled)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& view = rendering.View(94);
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    auto& velocityRes = fbzz::renderer_test::AcquireEmptyOwner<r::VelocityResources>(*m_resources);
    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::Forward;
    settings.postProcess.fxaaEnabled = false;
    settings.taa.enabled = true;
    settings.motionBlur.enabled = true;
    settings.postProcess.bloom.enabled = false;
    settings.graph.passOverrides.push_back({"Velocity", false});
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    shared.frameCB = m_frame;
    postProcessRes.postprocCB = m_post;
    shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    shared.defaultPSO = shared.postprocPSO = postProcessRes.taaPSO = m_opaque;
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    postProcessRes.compositeShader = postProcessRes.upscaleShader = postProcessRes.downscaleShader = shared.copyColorShader;
    postProcessRes.taaShader = m_taa;
    postProcessRes.motionBlurShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Motion/MotionBlur.cs.hlsl");
    velocityRes.velocityShader = m_resources->Shaders().Load("Assets/Shaders/Motion/Velocity.hlsl");
    rendering.PrepareViewResources(view);
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
    r::RenderPassOutputs outputs;
    context.width = view.width;
    context.height = view.height;
    context.outputWidth = context.outputHeight = 8;
    context.chainOutputRT = view.upscaleSrc;
    context.renderInputs = std::make_shared<r::RenderInputs>();
    view.pipeline.Blackboard().Set(fbzz::renderer::bbkey::VELOCITY_WRITTEN, true);
    ASSERT_TRUE(r::PrepareViewRenderPlan(*m_resources, *m_bundle.renderer, settings, view, {shared}).IsValid());
    r::BuildViewPipeline(view.pipeline, context, view, shared, {});
    EXPECT_FALSE(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::VELOCITY_WRITTEN));

    Begin();
    const r::AdvancedGraphicsCB advanced{};
    m_resources->Update(view.advancedGraphicsCB, &advanced, sizeof(advanced));
    ASSERT_TRUE(view.pipeline.Execute(context, outputs));
    End();
    EXPECT_FALSE(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::VELOCITY_WRITTEN));
}

/// @brief 確率照明の切替で、LDR の面数と体積光の寸法が実体と同じ値で登録される。
TEST_F(GraphicsQualityShaderTest, ViewGraphDescribesAllocatedTargetsForSampledLighting)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    constexpr uint32_t VIEW_ID = 97;
    auto& view = rendering.View(VIEW_ID);
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::ForwardPlus;
    settings.clustered.enabled = true;
    settings.clustered.forceAllLights = false;
    settings.taa.enabled = true;
    settings.volumetricLight.enabled = true;
    settings.shadow.enabled = settings.ibl.enabled = settings.autoExposure.enabled = false;
    settings.postProcess.fxaaEnabled = settings.postProcess.bloom.enabled = false;

    shared.frameCB = m_frame;
    postProcessRes.postprocCB = m_post;
    shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    shared.defaultPSO = shared.postprocPSO = postProcessRes.taaPSO = m_opaque;
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    postProcessRes.compositeShader = shared.copyColorShader;
    postProcessRes.taaShader = m_taa;

    // LDR のカラー面数、体積光の幅、体積光の高さを、確保した実体とグラフの両方から読む。
    using Layout = std::array<uint32_t, 3>;
    using Layouts = std::pair<Layout, Layout>;
    const auto readViewLayouts = [&](bool sampledLighting) -> std::optional<Layouts> {
        settings.clustered.manyLights = sampledLighting;
        if (!rendering.PrepareView(view, *m_bundle.renderer, m_output, settings)) {
            return {};
        }
        rendering.PrepareViewResources(view);
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
        r::RenderPassOutputs outputs;
        context.width = view.width;
        context.height = view.height;
        context.outputWidth = view.nativeWidth;
        context.outputHeight = view.nativeHeight;
        context.chainOutputRT = m_output;
        context.renderInputs = std::make_shared<r::RenderInputs>();
        if (!r::PrepareViewRenderPlan(*m_resources, *m_bundle.renderer, settings, view, {shared}).IsValid()) {
            return {};
        }
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});

        Begin();
        const bool executed = view.pipeline.Execute(context, outputs);
        End();
        if (!executed) {
            return {};
        }
        // LDR と体積光の実体はグラフが所有する。計画のあとに論理名で引く。
        const auto* colorTarget = m_resources->Get(view.pipeline.Transients().FindTarget(renderer::resname::LDR));
        const auto* volumeTexture = m_resources->Get(view.pipeline.Transients().FindTexture(renderer::resname::VOLUMETRIC_RAW));
        if (!colorTarget || !volumeTexture) {
            return {};
        }
        const auto& lifetimes = view.pipeline.LastReport().lifetimes;
        const auto findResource = [&](std::string_view name) {
            return std::find_if(lifetimes.begin(), lifetimes.end(), [name](const auto& item) { return item.name == name; });
        };
        const auto color = findResource("LDR");
        const auto volume = findResource("VolumetricRaw");
        if (color == lifetimes.end() || volume == lifetimes.end()) {
            return {};
        }
        const Layout allocated{colorTarget->GetColorCount(), volumeTexture->GetWidth(), volumeTexture->GetHeight()};
        const Layout declared{color->desc.colorCount, volume->desc.width, volume->desc.height};
        return Layouts{allocated, declared};
    };

    constexpr Layout LINEAR_LIGHTING{1u, 4u, 4u};
    constexpr Layout SAMPLED_LIGHTING{2u, 2u, 2u};
    const std::optional<Layouts> linear{Layouts{LINEAR_LIGHTING, LINEAR_LIGHTING}};
    const std::optional<Layouts> sampled{Layouts{SAMPLED_LIGHTING, SAMPLED_LIGHTING}};
    const std::array expected{linear, sampled, linear};
    const std::array observed{readViewLayouts(false), readViewLayouts(true), readViewLayouts(false)};
    EXPECT_EQ(observed, expected);
}

/// @brief 最終効果を無効にしても Composite がビューの出力に描画する。
TEST_F(GraphicsQualityShaderTest, ViewGraphWritesOutputWhenTheFinalEffectIsOverriddenOff)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    constexpr uint32_t VIEW_ID = 99;
    auto& view = rendering.View(VIEW_ID);
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    shared.frameCB = m_frame;
    postProcessRes.postprocCB = m_post;
    shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    shared.defaultPSO = shared.postprocPSO = m_opaque;
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    postProcessRes.compositeShader = shared.copyColorShader;

    const auto writesOutput = [&](std::string_view disabledPass) {
        r::RenderSettings settings;
        settings.plan.pipeline = r::RenderingPipeline::Forward;
        settings.taa.enabled = settings.postProcess.bloom.enabled = false;
        settings.shadow.enabled = settings.autoExposure.enabled = false;
        settings.postProcess.fxaaEnabled = disabledPass == "FXAA";
        settings.graph.passOverrides.push_back({std::string(disabledPass), false});
        if (!rendering.PrepareView(view, *m_bundle.renderer, m_output, settings)) {
            return false;
        }
        rendering.PrepareViewResources(view);
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
        r::RenderPassOutputs outputs;
        context.width = context.outputWidth = view.width;
        context.height = context.outputHeight = view.height;
        context.chainOutputRT = m_output;
        context.renderInputs = std::make_shared<r::RenderInputs>();
        context.selectionOutlineEnabled = disabledPass == "SelectionOutline";
        if (!r::PrepareViewRenderPlan(*m_resources, *m_bundle.renderer, settings, view, {shared}).IsValid()) {
            return false;
        }
        r::ViewPipelineOptions options;
        if (disabledPass == "CustomPostProcess0") {
            options.customPostProcessIndices.push_back(0);
        }
        r::ViewPipelineExtensions extensions;
        // 選択マスクを描くホストとして振る舞う (輪郭はマスクを描くホストのときだけ載る)。マスクのパス自体は登録しない。
        extensions.selectionMask = [] {};
        r::BuildViewPipeline(view.pipeline, context, view, shared, options, extensions);

        Begin();
        const bool executed = view.pipeline.Execute(context, outputs);
        End();
        return executed;
    };

    const std::array written{writesOutput("FXAA"), writesOutput("SelectionOutline"), writesOutput("CustomPostProcess0")};
    const std::array expected{true, true, true};
    EXPECT_EQ(written, expected);
}

/// @brief SSR の合成や入力が無効なビューでは TAA が前フレームの反射を引き継がない。計算と合成をまとめる構成と分ける構成で、判定は同じになる。
TEST_F(GraphicsQualityShaderTest, RasterSsrHistoryFollowsCurrentViewComposition)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& view = rendering.View(98);
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    auto& deferredRes = fbzz::renderer_test::AcquireEmptyOwner<r::DeferredResources>(*m_resources);
    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::Forward;
    settings.shadow.enabled = settings.ibl.enabled = settings.autoExposure.enabled = false;
    settings.postProcess.fxaaEnabled = settings.postProcess.bloom.enabled = false;
    settings.taa.enabled = settings.ssr.enabled = true;

    shared.frameCB = m_frame;
    postProcessRes.postprocCB = m_post;
    shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    shared.defaultPSO = shared.postprocPSO = postProcessRes.taaPSO = m_opaque;
    shared.causticsPSO = m_resources->Pipelines().Create(
        {r::RasterizerMode::SOLID, r::BlendMode::ADDITIVE, r::DepthMode::DEPTH_OFF});
    deferredRes.gbufferShader = m_resources->Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    postProcessRes.ssrShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Reflections/SSR.cs.hlsl");
    postProcessRes.ssrResolveShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Reflections/SSRResolve.hlsl");
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    postProcessRes.compositeShader = postProcessRes.upscaleShader = postProcessRes.downscaleShader = shared.copyColorShader;
    postProcessRes.taaShader = m_taa;
    ASSERT_TRUE(deferredRes.gbufferShader && postProcessRes.ssrShader && postProcessRes.ssrResolveShader && shared.causticsPSO);

    /// @brief 無効にするパスと、そのときの SSR の経路。
    struct Composition {
        const char* disabledPass; ///< 無効にするパス名。空なら上書き無しで、計算と合成を 1 つの記録にまとめる。
        bool composed; ///< SSR が HDR へ届くか。
        bool separateDispatch; ///< 計算の記録結果を待ってから、別のパスで合成する構成か。
        uint32_t epochStep; ///< 直前のフレームから TAA の照明履歴の世代が進む数。
    };
    constexpr std::array COMPOSITIONS{
        Composition{"", true, false, 1u}, Composition{"MotionBlur", true, true, 0u}, Composition{"SSRResolve", false, false, 1u},
        Composition{"DepthNormalPrepass", false, false, 0u}, Composition{"", true, false, 1u}};

    const auto renderInputs = std::make_shared<r::RenderInputs>();
    uint64_t previousEpoch = 0;
    for (const auto& [disabledPass, composed, separateDispatch, epochStep] : COMPOSITIONS) {
        SCOPED_TRACE(disabledPass);
        settings.graph.passOverrides.clear();
        if (*disabledPass) {
            settings.graph.passOverrides.push_back({disabledPass, false});
        }
        ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
        rendering.PrepareViewResources(view);
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
        r::RenderPassOutputs outputs;
        context.width = view.width;
        context.height = view.height;
        context.outputWidth = context.outputHeight = 8;
        context.chainOutputRT = m_output;
        context.renderInputs = renderInputs;

        Begin();
        context.frameStamp = m_resources->Lifetime().FrameStamp();
        r::PrepareAdvancedConstants(context, view, {});
        const auto plan = r::PrepareViewRenderPlan(*m_resources, *m_bundle.renderer, settings, view, {shared});
        ASSERT_TRUE(plan.IsValid() && plan.rasterPlan.HasScreenSpaceInputs());
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});
        EXPECT_FALSE(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED));
        ASSERT_TRUE(view.pipeline.Execute(context, outputs));
        End();

        EXPECT_EQ(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::SSR_DISPATCH_RECORDED), separateDispatch);
        EXPECT_EQ(view.pipeline.Blackboard().Value(fbzz::renderer::bbkey::SSR_CONTRIBUTION_SUBMITTED), composed);
        ASSERT_TRUE(view.ssrComposite);
        EXPECT_TRUE(view.ssrComposite->recorded.load());
        ASSERT_TRUE(view.taa.provider.valid);
        EXPECT_EQ(view.taa.provider.screenReflectionActive, composed);
        EXPECT_EQ(view.taa.provider.epoch, previousEpoch + epochStep);
        previousEpoch = view.taa.provider.epoch;
    }
}

/// @brief ビューグラフは水面の最初のフレームから必要な資源を宣言する。
TEST_F(GraphicsQualityShaderTest, ViewGraphDeclaresWaterResourcesForTheFirstWaterFrame)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& view = rendering.View(96);
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::Forward;
    settings.postProcess.fxaaEnabled = false;
    settings.postProcess.bloom.enabled = false;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));

    shared.frameCB = m_frame;
    postProcessRes.postprocCB = m_post;
    shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    shared.defaultPSO = shared.postprocPSO = m_opaque;
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    postProcessRes.compositeShader = postProcessRes.upscaleShader = postProcessRes.downscaleShader = shared.copyColorShader;

    rendering.PrepareViewResources(view);
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
    r::RenderPassOutputs outputs;
    context.width = view.width;
    context.height = view.height;
    context.outputWidth = context.outputHeight = 8;
    context.chainOutputRT = view.upscaleSrc;
    auto renderInputs = std::make_shared<r::RenderInputs>();
    context.renderInputs = renderInputs;
    context.frustumCullingEnabled = false;

    const auto buildFrame = [&]() {
        if (!r::PrepareViewRenderPlan(*m_resources, *m_bundle.renderer, settings, view, {shared}).IsValid()) {
            return false;
        }
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});
        return true;
    };
    const auto executeFrame = [&]() {
        Begin();
        const r::AdvancedGraphicsCB advanced{};
        m_resources->Update(view.advancedGraphicsCB, &advanced, sizeof(advanced));
        const bool executed = view.pipeline.Execute(context, outputs);
        End();
        return executed;
    };

    ASSERT_TRUE(buildFrame());
    ASSERT_TRUE(executeFrame());
    EXPECT_FALSE(context.resourceRegistry.Target(renderer::resname::WATER_MEDIUM_ATLAS).IsValid());
    EXPECT_FALSE(context.resourceRegistry.Target(renderer::resname::WATER_INTERFACE).IsValid());

    r::RenderWaterInput water;
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.aabbMin = {-4.0f, 0.0f, -4.0f};
    water.aabbMax = {4.0f, 0.0f, 4.0f};
    water.medium.stableOwnerKey = 96;
    water.medium.worldBoundsXZ = {-4.0f, -4.0f, 4.0f, 4.0f};
    water.medium.worldToLocalRows = {{{1.0f, 0.0f, 0.0f, 0.0f},
                                      {0.0f, 1.0f, 0.0f, 0.0f},
                                      {0.0f, 0.0f, 1.0f, 0.0f}}};
    water.medium.absorptionPhaseG = {0.2f, 0.1f, 0.05f, 0.2f};
    water.medium.scatteringLight = {0.01f, 0.02f, 0.03f, 1.0f};
    water.medium.surfaceY = 0.0f;
    water.medium.bottomY = -4.0f;
    water.medium.depthLimit = 4.0f;
    water.medium.maxDistance = 20.0f;
    water.medium.opticalEnabled = true;
    water.medium.analyticRectangle = true;
    water.medium.localHalfExtent = {4.0f, 4.0f};
    renderInputs->EditView().water.push_back(water);

    ASSERT_TRUE(buildFrame());
    ASSERT_TRUE(context.waterMediumPlanned);
    ASSERT_TRUE(context.waterInterfacePlanned);
    ASSERT_TRUE(view.waterMediumAtlasRT.IsValid());
    ASSERT_TRUE(view.waterInterfaceRT.IsValid());
    EXPECT_FALSE(context.resourceRegistry.Target(renderer::resname::WATER_MEDIUM_ATLAS).IsValid());
    EXPECT_FALSE(context.resourceRegistry.Target(renderer::resname::WATER_INTERFACE).IsValid());
    ASSERT_TRUE(executeFrame());
}

/// @brief 設定またはパスの無効化後、自動露出は現在の明るさから再開する。
TEST_F(GraphicsQualityShaderTest, AutoExposureResumesAtCurrentBrightnessAfterSettingsOrPassDisable)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    r::RenderSettings settings;
    settings.autoExposure.speedUp = settings.autoExposure.speedDown = 0;
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    postProcessRes.exposureHistogramCS = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/ExposureHistogram.cs.hlsl");
    postProcessRes.exposureAverageCS = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/ExposureAverage.cs.hlsl");
    postProcessRes.exposureCB = m_resources->Buffers().CreateConstant(sizeof(r::AutoExposureCB));
    ASSERT_TRUE(postProcessRes.exposureHistogramCS && postProcessRes.exposureAverageCS && postProcessRes.exposureCB);
    // HDR はグラフが所有する資源でビューには無い。このテストはグラフを通さないので、論理名へ束縛する描画先を自前で作る。
    const auto hdr = m_resources->RenderTargets().Create(8, 8, r::CameraDepthTargetDesc(1));
    ASSERT_TRUE(hdr.IsValid());
    for (bool overrideDisable : {false, true}) {
        auto& view = rendering.View(overrideDisable ? 93 : 92);
        for (uint32_t step = 0; step < 3; ++step) {
            settings.autoExposure.enabled = overrideDisable || step != 1;
            settings.graph.passOverrides.clear();
            if (overrideDisable && step == 1) {
                settings.graph.passOverrides.push_back({"AutoExposure", false});
            }
            ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
            r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
            context.width = context.height = 8;
            context.viewResources = &view;
            context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
            Begin();
            m_bundle.renderer->SetRenderTarget(hdr, *m_resources);
            const float brightness = step == 0 ? 0.25f : 4.0f;
            m_bundle.renderer->Clear({brightness,brightness,brightness,1});
            if (settings.autoExposure.enabled && settings.IsPassEnabled("AutoExposure")) {
                r::AutoExposurePass concretePass;
                r::IRenderPass& pass = concretePass;
                r::PassBuilder builder;
                pass.Setup(builder, context);
                r::PassResources access(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
                r::RenderPassOutputs outputs;
                pass.Execute(access, context, outputs);
            }
            const QualityConstants constants{6};
            m_resources->Update(m_quality, &constants, sizeof(constants));
            m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
            auto draw = Draw(m_probe);
            draw.psBuffers[0] = view.exposureResult;
            m_bundle.renderer->Submit(draw, *m_resources);
            End();
            const auto color = Read();
            EXPECT_NEAR(color.x, step == 2 ? 4.0f : 0.25f, step == 2 ? 0.3f : 0.03f);
        }
    }
}

/// @brief BRDF ベイクとカスタムブレンドは資源管理者の切り替えとリセットをまたいで有効。
TEST_F(GraphicsQualityShaderTest, BrdfBakeAndCustomBlendRemainValidAcrossManagersAndReset)
{
    r::ResourceManager first(*m_bundle.renderer);
    r::ResourceManager second(*m_bundle.renderer);
    for (uint32_t step = 0; step < 4; ++step) {
        SCOPED_TRACE(step);
        auto& resources = step % 2 == 0 ? first : second;
        if (step == 3) {
            resources.Lifetime().Reset();
        }
        // GraphicsQualityProbe.hlsl は 2 枚へ出力するので、描画先も 2 枚にする。検証するのは 1 枚目だけ。
        const auto target = resources.RenderTargets().Create(8,8,{2,r::Format::RGBA16F,false});
        const auto postprocCB = resources.Buffers().CreateConstant(sizeof(r::PostProcCB));
        const auto postprocPSO = resources.Pipelines().Create({r::RasterizerMode::SOLID_NOCULL,r::BlendMode::OPAQUE_BLEND,r::DepthMode::DEPTH_OFF});
        resources.Lifetime().AcquireOwnedSystem<r::PostProcessResources>().postprocCB = postprocCB;
        resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>().postprocPSO = postprocPSO;
        resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfBakeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AmbientOcclusion/BRDFIntegration.cs.hlsl");
        resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut = resources.RenderTargets().CreateComputeTexture(512,512);
        const auto clearShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Bloom/BloomDownsample.cs.hlsl");
        const auto copy = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
        ASSERT_TRUE(resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfBakeShader && resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut && copy);
        const uint8_t color[]{51, 102, 153, 255};
        const auto texture = resources.Textures().Create(color, 1, 1);
        auto scene = std::make_shared<r::RenderInputs>();
        r::RenderCustomPostInput custom;
        custom.shader = copy;
        custom.blendMode = r::BlendMode::ADDITIVE;
        custom.textures = {};
        scene->EditView().customPost.push_back(custom);
        r::RenderSettings settings;
        settings.postProcess.customEffects.push_back({});
        r::RenderViewInputs context{{}, {*m_bundle.renderer, resources, m_camera, settings, target, ~0u}};
        context.width = context.height = 8;
        context.renderInputs = scene;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, target);
        resources.Lifetime().AdvanceFrame();
        m_bundle.renderer->BeginFrame();
        m_open = true;
        // 未記録のベイクは必ず黒として検出し、未初期化 GPU メモリの値へ依存しない。
        const r::PostProcCB clearConstants{};
        resources.Update(postprocCB, &clearConstants, sizeof(clearConstants));
        r::ComputeCall clear;
        clear.shader = clearShader;
        clear.constantBuffers[5] = postprocCB;
        clear.uavOutputs[0] = resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut;
        clear.dispatchX = clear.dispatchY = 64;
        m_bundle.renderer->Dispatch(clear, resources);
        r::IBLBrdfBakePass bakePass;
        auto bakeResources = context.Res();
        r::RenderPassOutputs bakeOutputs;
        bakePass.Execute(bakeResources, context, bakeOutputs);
        m_bundle.renderer->SetRenderTarget(target, resources);
        r::DrawCall draw;
        draw.shader = copy;
        draw.pipelineState = postprocPSO;
        draw.vertexCount = 3;
        draw.textures[5] = resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut;
        m_bundle.renderer->Submit(draw, resources);
        m_bundle.renderer->SetRenderTarget({}, resources);
        m_bundle.renderer->EndFrame();
        m_open = false;
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(target, resources, pixels, width, height));
        EXPECT_GT(pixels[(4*8+4)*4], 0.1f);
        scene->EditView().customPost[0].textures[0] = texture;
        resources.Lifetime().AdvanceFrame();
        m_bundle.renderer->BeginFrame();
        m_open = true;
        m_bundle.renderer->SetRenderTarget(target, resources);
        m_bundle.renderer->Clear({0.1f, 0.1f, 0.1f, 1});
        // CopyColor の入力 t5 は材質 t0 と別枠なので、HDR 合成用シェーダーへ渡す。
        scene->EditView().customPost[0].shader = resources.Shaders().Load((m_temp.File("Shaders") / "GraphicsQualityProbe.hlsl").generic_string());
        const QualityConstants constants{0};
        scene->EditView().customPost[0].paramsBuffer = resources.Buffers().CreateConstant(sizeof(constants));
        resources.Update(scene->EditView().customPost[0].paramsBuffer, &constants, sizeof(constants));
        // HDR の段のカスタム効果のパスを、グラフを通さず 1 回だけ記録する。
        r::CustomHdrPass customPass{"CustomSceneHDR0", 0};
        r::RenderPassOutputs customOutputs;
        fbzz::renderer_test::ExecutePassOutsideGraph(customPass, context, customOutputs);
        m_bundle.renderer->SetRenderTarget({}, resources);
        m_bundle.renderer->EndFrame();
        m_open = false;
        ASSERT_TRUE(m_bundle.renderer->CaptureRenderTargetToLinearRGBA(target, resources, pixels, width, height));
        EXPECT_NEAR(pixels[(4*8+4)*4], 0.7f, 0.005f);
        resources.Release(target);
        resources.Release(resources.Lifetime().AcquireOwnedSystem<r::SkyResources>().iblBrdfLut);
    }
}

/// @brief クリア処理はバインド済みの所有者を維持し、その管理者の破棄後に復旧する。
TEST_F(GraphicsQualityShaderTest, ClearKeepsItsBoundOwnerAndRecoversAfterThatManagerIsDestroyed)
{
    auto other = std::make_unique<r::ResourceManager>(*m_bundle.renderer);
    const auto otherTarget = other->RenderTargets().Create(8,8,{1,r::Format::RGBA16F,false});
    ASSERT_TRUE(otherTarget);

    Begin();
    m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
    m_bundle.renderer->Clear({0.2f,0.3f,0.4f,1});
    m_bundle.renderer->SetRenderTarget(otherTarget, *other);
    m_bundle.renderer->Clear({0.6f,0.6f,0.6f,1});
    other.reset();
    // 終了した所有者へ触らず、同じ数値ハンドルの別 RT もクリアしない。
    m_bundle.renderer->Clear({0.9f,0.9f,0.9f,1});
    m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
    End();

    const auto color = Read();
    EXPECT_NEAR(color.x, 0.2f, 0.001f);
    EXPECT_NEAR(color.y, 0.3f, 0.001f);
    EXPECT_NEAR(color.z, 0.4f, 0.001f);
}

/// @brief フックの呼び出しを順に記録する拡張。BuildWholeView の返り値は外から決める。
class RecordingRenderExtension final : public r::IRenderExtension {
public:
    std::vector<std::string> calls; ///< 呼ばれたフックの名前。
    bool takeOver = false; ///< BuildWholeView が true を返すか。

    [[nodiscard]] std::string_view Name() const override { return "Recording"; }
    void BeginViewBuild(r::RenderViewInputs&) override { calls.emplace_back("BeginViewBuild"); }
    void PrepareView(r::RenderViewInputs&, r::RenderViewResources&, r::CommonRenderResources&) override
    {
        calls.emplace_back("PrepareView");
    }
    void PlanView(r::RenderViewInputs&, r::RenderViewResources&, const r::ResolvedRenderPlan&) override
    {
        calls.emplace_back("PlanView");
    }
    [[nodiscard]] bool BuildWholeView(r::RenderPipeline&, r::RenderViewInputs&, r::RenderViewResources&,
        r::CommonRenderResources&, const r::ViewPipelineExtensions&) override
    {
        calls.emplace_back("BuildWholeView");
        return takeOver;
    }
    void AddPresentationDiagnostics(r::RenderPipeline&, r::RenderViewInputs&, r::RenderViewResources&,
        r::CommonRenderResources&, r::GraphTargetId) override
    {
        calls.emplace_back("AddPresentationDiagnostics");
    }
};

/// @brief 拡張の一覧が空なら何も呼ばれず、登録した拡張は決まった順で呼ばれ、引き受けた拡張は通常経路のパスを止める。
TEST_F(GraphicsQualityShaderTest, ViewBuildCallsRegisteredRenderExtensionsInOrderAndHonorsTakeOver)
{
    auto& rendering = m_resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    constexpr uint32_t VIEW_ID = 98;
    auto& view = rendering.View(VIEW_ID);
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(*m_resources);
    auto& shadowRes = fbzz::renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    shared.frameCB = m_frame;
    postProcessRes.postprocCB = m_post;
    shared.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    shared.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    shadowRes.shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    shared.defaultPSO = shared.postprocPSO = m_opaque;
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    postProcessRes.compositeShader = shared.copyColorShader;

    r::RenderSettings settings;
    settings.plan.pipeline = r::RenderingPipeline::Forward;
    settings.taa.enabled = settings.postProcess.bloom.enabled = false;
    settings.shadow.enabled = settings.autoExposure.enabled = false;
    ASSERT_TRUE(rendering.PrepareView(view, *m_bundle.renderer, m_output, settings));
    rendering.PrepareViewResources(view);
    r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
    context.width = context.outputWidth = view.width;
    context.height = context.outputHeight = view.height;
    context.chainOutputRT = m_output;
    context.renderInputs = std::make_shared<r::RenderInputs>();
    ASSERT_TRUE(r::PrepareViewRenderPlan(*m_resources, *m_bundle.renderer, settings, view, {shared}).IsValid());

    // 拡張が無ければ通常経路のパスだけが入る。
    r::BuildViewPipeline(view.pipeline, context, view, shared, {}, {});
    const auto withoutExtensions = view.pipeline.RegisteredPassNames();
    EXPECT_FALSE(withoutExtensions.empty());

    const auto extension = std::make_shared<RecordingRenderExtension>();
    const std::array<std::shared_ptr<r::IRenderExtension>, 1> list{extension};
    r::ViewPipelineExtensions extensions;
    extensions.renderExtensions = list;
    r::BuildViewPipeline(view.pipeline, context, view, shared, {}, extensions);
    const std::vector<std::string> expectedCalls{
        "BeginViewBuild", "PrepareView", "PlanView", "BuildWholeView", "AddPresentationDiagnostics"};
    EXPECT_EQ(extension->calls, expectedCalls);
    EXPECT_EQ(view.pipeline.RegisteredPassNames(), withoutExtensions);

    // 引き受けた拡張がいれば、通常経路はそのビューのパスを登録しない。
    extension->calls.clear();
    extension->takeOver = true;
    r::BuildViewPipeline(view.pipeline, context, view, shared, {}, extensions);
    const std::vector<std::string> takeOverCalls{"BeginViewBuild", "PrepareView", "PlanView", "BuildWholeView"};
    EXPECT_EQ(extension->calls, takeOverCalls);
    EXPECT_TRUE(view.pipeline.RegisteredPassNames().empty());
}
}
}
