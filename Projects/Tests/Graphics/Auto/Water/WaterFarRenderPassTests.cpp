/// @file    WaterFarRenderPassTests.cpp
/// @brief   水面と遮蔽準備の本番描画経路・資源同期の境界を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include "Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp"
#include <TestKit/TestKit.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumAtlasPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterInterfacePass.hpp>
#include <Graphics/Features/Geometry/ForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/Geometry/RenderSceneDraw.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include "../../../../Graphics/src/Features/PostProcess/PostProcessGraphPasses.hpp"
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/PassRunFixture.hpp"
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>

namespace fbzz::tests {
namespace {

class FarPassBuffer final : public renderer::IBuffer {
public:
    FarPassBuffer(size_t size, uint32_t stride) : m_size(size), m_stride(stride) {}
    void Update(const void*, size_t) override {}
    size_t GetSize() const override { return m_size; }
    uint32_t GetStride() const override { return m_stride; }

private:
    size_t m_size;
    uint32_t m_stride;
};

class FarPassStructuredBuffer final : public renderer::IStructuredBuffer {
public:
    FarPassStructuredBuffer(uint32_t count, uint32_t stride, bool writable = false)
        : m_count(count), m_stride(stride), m_writable(writable) {}
    void Update(const void*, size_t) override {}
    uint32_t GetElementCount() const override { return m_count; }
    uint32_t GetStride() const override { return m_stride; }
    size_t GetSize() const override { return static_cast<size_t>(m_count) * m_stride; }
    uint32_t GetBindlessUavIndex() const override { return m_writable ? 0u : renderer::INVALID_BINDLESS_INDEX; }

private:
    uint32_t m_count, m_stride;
    bool m_writable;
};

class FarPassConstants final : public renderer::IConstantBuffer {
public:
    explicit FarPassConstants(size_t size) : m_size(size) {}
    void Update(const void* data, size_t size) override
    {
        if (data && size == sizeof(renderer::WaterCB)) {
            std::memcpy(&water, data, size);
        }
        if (data && size == sizeof(renderer::PostProcCB)) {
            std::memcpy(&postproc, data, size);
            hasPostproc = true;
        }
        if (data && size == sizeof(renderer::AtmosphereCB)) {
            std::memcpy(&atmosphere, data, size);
            hasAtmosphere = true;
        }
    }
    size_t GetSize() const override { return m_size; }
    renderer::WaterCB water{};
    renderer::PostProcCB postproc{};
    bool hasPostproc = false;
    renderer::AtmosphereCB atmosphere{}; ///< 大気定数の最終更新値。
    bool hasAtmosphere = false; ///< 大気定数を更新したかどうか。
private:
    size_t m_size;
};

class FarPassTexture final : public renderer::ITexture {
public:
    FarPassTexture(uint32_t width, uint32_t height, uint32_t depth = 1)
        : m_width(width), m_height(height), m_depth(depth) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint32_t GetDepth() const override { return m_depth; }

private:
    uint32_t m_width, m_height, m_depth;
};

class FarPassTarget final : public renderer::IRenderTarget {
public:
    FarPassTarget(uint32_t width, uint32_t height) : m_width(width), m_height(height) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint32_t GetColorCount() const override { return 1; }
    void* GetNativeSRV(int) const override { return nullptr; }

private:
    uint32_t m_width, m_height;
};

class FarPassShader final : public renderer::IShader {
public:
    explicit FarPassShader(std::string path) : m_path(std::move(path)) {}
    const std::string& GetPath() const override { return m_path; }
    const renderer::ShaderDescriptor& GetDescriptor() const override { return m_descriptor; }

private:
    std::string m_path;
    renderer::ShaderDescriptor m_descriptor{};
};

class FarPassState final : public renderer::IPipelineState {
public:
    explicit FarPassState(const renderer::PipelineStateDesc& description) : m_description(description) {}
    const renderer::PipelineStateDesc& GetDesc() const override { return m_description; }

private:
    renderer::PipelineStateDesc m_description;
};

struct FarPassDrawSnapshot {
    renderer::ResourceHandle<renderer::ConstantBufferTag> appearance;
    renderer::ResourceHandle<renderer::TextureTag> projectTexture;
    std::string shaderPath;
    renderer::PostProcCB postproc{};
    bool hasPostproc = false;
    renderer::AtmosphereCB atmosphere{}; ///< 描画時点に束縛されていた大気定数。
    bool hasAtmosphere = false; ///< 束縛された大気定数が初期化済みかどうか。
    renderer::ResourceHandle<renderer::TextureTag> texture5;
    renderer::ResourceHandle<renderer::TextureTag> texture21;
    renderer::ResourceHandle<renderer::StructuredBufferTag> instanceBuffer;
    uint32_t instanceCount = 1;
    uint32_t indexCount = 0;
    renderer::ResourceHandle<renderer::StructuredBufferTag> indirectArguments;
    uint32_t meshGroupCountX = 0;
};

struct FarPassDispatchSnapshot {
    std::string shaderPath;
    renderer::PostProcCB postproc{};
    bool hasPostproc = false;
    bool recorded = false;
    renderer::ResourceHandle<renderer::TextureTag> shadowTexture;
};

/// @note 本番 Execute の Submit 時点で定数の値を捕捉する。シェーダーの画素結果は別の GPU テストが扱う。
class FarPassRenderer final : public renderer::IRenderer {
public:
    renderer::ResourceHandle<renderer::BufferTag> watchedVertices;
    std::vector<renderer::WaterCB> draws;
    std::vector<FarPassDrawSnapshot> drawSnapshots;
    std::vector<renderer::DrawCall> submittedCalls;
    std::function<void()> afterSubmit;
    std::function<void()> afterCpuFrameWait;
    std::vector<FarPassDispatchSnapshot> dispatchSnapshots;
    std::unordered_map<const renderer::IConstantBuffer*, FarPassConstants*> constants;
    renderer::GraphicsCapabilities capabilities{true, false, false};
    int failDispatchIndex = -1;
    uint32_t resourceOperationCount = 0;
    uint32_t cpuFrameWaits = 0;
    uint32_t legacyDispatchCount = 0;
    mutable uint32_t threadChecks = 0;
    bool renderThread = true;
    bool supportsIndirect = false;
    bool supportsWritableBuffers = false;
    bool SupportsIndirectDraw() const override { return supportsIndirect; }
    bool IsRenderThread() const override
    {
        ++threadChecks;
        return renderThread;
    }
    void Shutdown() override {}
    void BeginFrame() override {}
    void WaitForCpuFrame() override
    {
        ++cpuFrameWaits;
        if (afterCpuFrameWait) {
            afterCpuFrameWait();
        }
    }
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall& draw, renderer::ResourceManager& resources) override
    {
        submittedCalls.push_back(draw);
        if (draw.vertexBuffer == watchedVertices) {
            const auto* buffer = resources.Get(draw.constantBuffers[1]);
            const auto found = constants.find(buffer);
            if (found != constants.end()) {
                draws.push_back(found->second->water);
            }
        }
        FarPassDrawSnapshot snapshot;
        if (const auto* shader = resources.Get(draw.shader)) {
            snapshot.shaderPath = shader->GetPath();
        }
        if (const auto* buffer = resources.Get(draw.constantBuffers[5])) {
            const auto found = constants.find(buffer);
            if (found != constants.end() && found->second->hasPostproc) {
                snapshot.postproc = found->second->postproc;
                snapshot.hasPostproc = true;
            }
        }
        if (const auto* buffer = resources.Get(draw.constantBuffers[renderer::cb::ATMOSPHERE])) {
            const auto found = constants.find(buffer);
            if (found != constants.end() && found->second->hasAtmosphere) {
                snapshot.atmosphere = found->second->atmosphere;
                snapshot.hasAtmosphere = true;
            }
        }
        snapshot.texture5 = draw.textures[5];
        snapshot.texture21 = draw.textures[21];
        snapshot.appearance = draw.constantBuffers[2];
        snapshot.projectTexture = draw.textures[0];
        snapshot.instanceBuffer = draw.instanceBuffer;
        snapshot.instanceCount = draw.instanceCount;
        snapshot.indexCount = draw.indexCount;
        snapshot.indirectArguments = draw.indirectArguments;
        snapshot.meshGroupCountX = draw.meshGroupCountX;
        drawSnapshots.push_back(std::move(snapshot));
        if (afterSubmit) {
            afterSubmit();
        }
    }
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override { ++legacyDispatchCount; }
    void ExecuteResourceOperation(const std::function<void()>& operation) override
    {
        ++resourceOperationCount;
        operation();
    }
    renderer::GraphicsCapabilities GetCapabilities() const override { return capabilities; }
    bool TryDispatch(const renderer::ComputeCall& call, renderer::ResourceManager& resources) override
    {
        FarPassDispatchSnapshot snapshot;
        if (const auto* shader = resources.Get(call.shader)) {
            snapshot.shaderPath = shader->GetPath();
        }
        if (const auto* buffer = resources.Get(call.constantBuffers[5])) {
            const auto found = constants.find(buffer);
            if (found != constants.end() && found->second->hasPostproc) {
                snapshot.postproc = found->second->postproc;
                snapshot.hasPostproc = true;
            }
        }
        snapshot.recorded = static_cast<int>(dispatchSnapshots.size()) != failDispatchIndex;
        snapshot.shadowTexture = call.srvInputs[8];
        dispatchSnapshots.push_back(std::move(snapshot));
        return dispatchSnapshots.back().recorded;
    }
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 64; }
    uint32_t GetHeight() const override { return 64; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
private:
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t size, uint32_t stride) override
    {
        return std::make_unique<FarPassBuffer>(size, stride);
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t count) override
    {
        return std::make_unique<FarPassBuffer>(static_cast<size_t>(count) * sizeof(uint32_t), 0);
    }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t size) override
    {
        auto buffer = std::make_unique<FarPassConstants>(size);
        constants.emplace(buffer.get(), buffer.get());
        return buffer;
    }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string& path) override
    {
        return std::make_unique<FarPassShader>(path);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t width, uint32_t height) override
    {
        return std::make_unique<FarPassTexture>(width, height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromDataMips(const renderer::TextureMipData* mips, uint32_t count) override
    {
        return mips && count ? std::make_unique<FarPassTexture>(mips[0].width, mips[0].height) : nullptr;
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t width, uint32_t height, uint32_t depth) override
    {
        return std::make_unique<FarPassTexture>(width, height, depth);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget& target, uint32_t, renderer::RenderTargetTextureKind) override
    {
        return std::make_unique<FarPassTexture>(target.GetWidth(), target.GetHeight());
    }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc& description) override
    {
        return std::make_unique<FarPassState>(description);
    }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height, const renderer::RenderTargetDesc&) override
    {
        return std::make_unique<FarPassTarget>(width, height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t width, uint32_t height) override
    {
        return std::make_unique<FarPassTexture>(width, height);
    }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t count, uint32_t stride) override
    {
        return std::make_unique<FarPassStructuredBuffer>(count, stride);
    }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t count, uint32_t stride) override
    {
        return supportsWritableBuffers ? std::make_unique<FarPassStructuredBuffer>(count, stride, true) : nullptr;
    }
};

/// @note GraphicsAuto has no Engine asset registration; this host supplies known explicit declarations and restores its empty service.
class WaterFarRenderPassTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        renderer::AssetPathService service;
        service.resolveAssetPath = [](const std::string& path) {
            const size_t hint = path.find('|');
            return path.starts_with("guid:") && hint != std::string::npos ? path.substr(hint + 1) : path;
        };
        service.resolveShaderCapabilities = [](std::string_view path) {
            renderer::ShaderCapabilities capabilities;
            if (path.ends_with("Water/Water.hlsl") || path.ends_with("ProjectAppearance.hlsl")) {
                capabilities.vertex = renderer::ShaderVertexContract::WATER_SURFACE;
                capabilities.surface = renderer::ShaderSurfaceContract::WATER;
                capabilities.preview = renderer::ShaderPreviewKind::WATER;
            }
            if (path.ends_with("WrongVertexWater.hlsl")) {
                capabilities.vertex = renderer::ShaderVertexContract::STANDARD_SURFACE;
                capabilities.surface = renderer::ShaderSurfaceContract::WATER;
            }
            if (path.ends_with("WrongSurfaceWater.hlsl")) {
                capabilities.vertex = renderer::ShaderVertexContract::WATER_SURFACE;
                capabilities.surface = renderer::ShaderSurfaceContract::UNLIT;
            }
            return capabilities;
        };
        renderer::SetAssetPathService(service);
    }
    void TearDown() override
    {
        renderer::SetAssetPathService({});
        testkit::Fixture::TearDown();
    }
};

class ForwardScratchPassTest : public WaterFarRenderPassTest {
protected:
    struct MeshSpec {
        bool skinned, transparent;
        float distance;
        int32_t queue;
    };

    void SetUp() override
    {
        WaterFarRenderPassTest::SetUp();
        m_settings.shadow.enabled = m_settings.geometry.gpuInstancing = false;
        m_resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().frameCB = m_resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        m_resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().objectCB = m_resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
        m_resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().lightCB = m_resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        m_resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB = m_resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
        m_viewRes.advancedGraphicsCB = m_resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        m_output = m_resources.RenderTargets().Create(8, 8, renderer::CameraDepthTargetDesc(1));
        const renderer::Vertex vertices[3]{};
        const uint32_t indices[]{0, 1, 2};
        m_vertex = m_resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(renderer::Vertex));
        m_index = m_resources.Buffers().CreateIndex(indices, 3);
        m_shader = m_resources.Shaders().Load("ForwardScratchFixture.hlsl");
    }

    std::shared_ptr<renderer::RenderInputs> Scene(std::initializer_list<MeshSpec> specs)
    {
        auto result = std::make_shared<renderer::RenderInputs>();
        for (const auto& spec : specs) {
            renderer::RenderObject object;
            object.sourceIndex = static_cast<uint32_t>(result->Objects().size());
            object.firstItem = static_cast<uint32_t>(result->items.size());
            object.itemCount = 1;
            object.colorEligible = true;
            object.skinned = spec.skinned;
            object.sortPosition = m_camera.m_position + math::Vector3{0, 0, spec.distance};
            renderer::RenderMeshItem item;
            item.EditGeometry().vertexBuffer = item.EditGeometry().skinningVertexBuffer = m_vertex;
            item.EditGeometry().indexBuffer = m_index;
            item.EditGeometry().indexCount = item.EditGeometry().vertexCount = 3;
            item.material.renderQueue = spec.queue;
            item.material.capabilities.blend = spec.transparent
                ? renderer::BlendMode::ALPHA_BLEND : renderer::BlendMode::OPAQUE_BLEND;
            item.material.valid = true;
            item.material.shader = m_shader;
            item.material.paramsBuffer = m_resources.Buffers().CreateConstant(64);
            result->geometry.EditObjects().push_back(object);
            result->items.push_back(item);
        }
        return result;
    }

    void Draw(std::shared_ptr<const renderer::RenderInputs> scene)
    {
        renderer::RenderViewInputs context{{}, {m_backend, m_resources, m_camera, m_settings, m_output, ~0u}};
        context.viewResources = &m_viewRes;
        renderer::RenderPassOutputs outputs;
        context.renderInputs = std::move(scene);
        context.frustumCullingEnabled = false;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, m_output);
        renderer::ForwardOpaquePass opaquePass;
        renderer_test::ExecutePassOutsideGraph(opaquePass, context, outputs);
        renderer::ForwardTransparentPass transparentPass;
        renderer_test::ExecutePassOutsideGraph(transparentPass, context, outputs);
    }

    void ExpectItems(size_t offset, const renderer::RenderInputs& scene, std::initializer_list<size_t> indices)
    {
        ASSERT_GE(m_backend.submittedCalls.size(), offset + indices.size());
        for (const auto index : indices)
            EXPECT_EQ(m_backend.submittedCalls[offset++].constantBuffers[2], scene.items[index].material.paramsBuffer);
    }

    FarPassRenderer m_backend;
    renderer::ResourceManager m_resources{m_backend};
    renderer::Camera m_camera;
    renderer::RenderSettings m_settings;
    renderer::RenderViewResources m_viewRes; ///< ビューごとの資源 (advancedGraphicsCB など)。
    renderer::ResourceHandle<renderer::RenderTargetTag> m_output;
    renderer::ResourceHandle<renderer::BufferTag> m_vertex, m_index;
    renderer::ResourceHandle<renderer::ShaderTag> m_shader;
};

/// @brief Nested execution preserves outer groups queue distance and transparent ties.
TEST_F(ForwardScratchPassTest, NestedExecutionPreservesOuterGroupsQueueDistanceAndTransparentTies)
{
    const auto outer = Scene({{true, true, 4, 3000}, {false, true, 4, 3000},
        {false, false, 5, 2000}, {true, false, 5, 2000}, {false, false, 1, 2000}, {true, false, 1, 2000},
        {false, true, 2, 3000}, {true, true, 3, 3000}, {false, true, 100, 4000},
        {false, false, 10, 1500}, {true, false, 10, 1500}});
    const auto inner = Scene({{true, true, 2, 3000}, {false, false, 1, 2000},
        {true, false, 1, 2000}, {false, true, 3, 3000}});
    bool nested = false;
    m_backend.afterSubmit = [&] {
        if (nested) {
            return;
        }
        nested = true;
        Draw(inner);
    };

    Draw(outer);
    m_backend.afterSubmit = {};

    EXPECT_TRUE(nested);
    ASSERT_EQ(m_backend.submittedCalls.size(), 15u);
    ExpectItems(0, *outer, {9});
    ExpectItems(1, *inner, {1, 2, 3, 0});
    ExpectItems(5, *outer, {4, 2, 10, 5, 3, 0, 1, 7, 6, 8});
    m_backend.submittedCalls.clear();
    Draw(outer);
    ASSERT_EQ(m_backend.submittedCalls.size(), 11u);
    ExpectItems(0, *outer, {9, 4, 2, 10, 5, 3, 0, 1, 7, 6, 8});
}

/// @brief Keeps snapshot alive when submit replaces the same context and drops the last external owner.
TEST_F(ForwardScratchPassTest, KeepsSnapshotAliveWhenSubmitReplacesTheSameContextAndDropsTheLastExternalOwner)
{
    for (const bool transparent : {false, true}) {
        SCOPED_TRACE(transparent);
        m_backend.submittedCalls.clear();
        auto original = Scene({{true, true, 2, 3000}, {false, false, 5, 2000}, {true, false, 3, 2000},
            {false, true, 4, 3000}, {false, false, 1, 2000}, {false, true, 3, 3000}});
        const std::weak_ptr<const renderer::RenderInputs> retired = original;
        std::vector<renderer::ResourceHandle<renderer::ConstantBufferTag>> expected;
        const auto indices = transparent ? std::initializer_list<size_t>{3, 5, 0}
                                        : std::initializer_list<size_t>{4, 1, 2};
        for (const auto index : indices)
            expected.push_back(original->items[index].material.paramsBuffer);
        const auto replacement = Scene({});
        renderer::RenderViewInputs context{{}, {m_backend, m_resources, m_camera, m_settings, m_output, ~0u}};
        context.viewResources = &m_viewRes;
        renderer::RenderPassOutputs outputs;
        context.renderInputs = original;
        context.frustumCullingEnabled = false;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, m_output);
        bool replaced = false;
        size_t observed = 0;
        m_backend.afterSubmit = [&] {
            if (!replaced) {
                replaced = true;
                context.renderInputs = replacement;
                original.reset();
            }
            EXPECT_FALSE(retired.expired());
            ++observed;
        };

        if (transparent) {
            renderer::ForwardTransparentPass transparentPass;
            renderer_test::ExecutePassOutsideGraph(transparentPass, context, outputs);
        } else {
            renderer::ForwardOpaquePass opaquePass;
            renderer_test::ExecutePassOutsideGraph(opaquePass, context, outputs);
        }
        m_backend.afterSubmit = {};

        EXPECT_TRUE(replaced);
        EXPECT_EQ(original, nullptr);
        EXPECT_EQ(context.renderInputs, replacement);
        EXPECT_TRUE(retired.expired());
        ASSERT_EQ(observed, expected.size());
        ASSERT_EQ(m_backend.submittedCalls.size(), expected.size());
        for (size_t index = 0; index < expected.size(); ++index)
            EXPECT_EQ(m_backend.submittedCalls[index].constantBuffers[2], expected[index]);
    }
}

/// @brief Oversized and empty scenes do not leak entries into later views or retained snapshots.
TEST_F(ForwardScratchPassTest, OversizedAndEmptyScenesDoNotLeakEntriesIntoLaterViewsOrRetainedSnapshots)
{
    const auto retained = Scene({{true, true, 2, 3000}, {false, false, 1, 2000},
        {true, false, 1, 2000}, {false, true, 3, 3000}});
    Draw(retained);
    ASSERT_EQ(m_backend.submittedCalls.size(), 4u);
    ExpectItems(0, *retained, {1, 2, 3, 0});
    m_backend.submittedCalls.clear();
    auto oversized = Scene({{false, false, 1, 2000}});
    const auto repeated = oversized->items.front();
    oversized->items.resize(4097, repeated);
    oversized->geometry.EditObjects().front().itemCount = 4097;
    const std::weak_ptr<const renderer::RenderInputs> retired = oversized;

    Draw(oversized);

    ASSERT_EQ(m_backend.submittedCalls.size(), 4097u);
    for (const auto& call : m_backend.submittedCalls)
        EXPECT_EQ(call.constantBuffers[2], repeated.material.paramsBuffer);
    oversized.reset();
    EXPECT_TRUE(retired.expired());
    m_backend.submittedCalls.clear();
    const auto next = Scene({{false, true, 1, 3000}});
    Draw(next);
    ASSERT_EQ(m_backend.submittedCalls.size(), 1u);
    ExpectItems(0, *next, {0});
    m_backend.submittedCalls.clear();
    Draw(Scene({}));
    EXPECT_TRUE(m_backend.submittedCalls.empty());
    Draw(retained);
    ASSERT_EQ(m_backend.submittedCalls.size(), 4u);
    ExpectItems(0, *retained, {1, 2, 3, 0});
}

/// @brief Null buffer lookup does not synchronize the render thread.
TEST_F(WaterFarRenderPassTest, NullBufferLookupDoesNotSynchronizeTheRenderThread)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    const uint32_t calls = backend.threadChecks;
    EXPECT_EQ(resources.Get(renderer::ResourceHandle<renderer::BufferTag>{}), nullptr);
    EXPECT_EQ(backend.threadChecks, calls);
}

/// @brief Rejects unproven occluders before resolving native mesh buffers.
TEST_F(WaterFarRenderPassTest, RejectsUnprovenOccludersBeforeResolvingNativeMeshBuffers)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    std::array<renderer::Vertex, 8> vertices{};
    const std::array<math::Vector3, 8> positions{{
        {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
        {-1,-1,1}, {1,-1,1}, {1,1,1}, {-1,1,1}}};
    for (size_t i = 0; i < vertices.size(); ++i) vertices[i].position = positions[i];
    const uint32_t indices[]{0,2,1,0,3,2,4,5,6,4,6,7,
        0,4,7,0,7,3,1,2,6,1,6,5,0,1,5,0,5,4,3,7,6,3,6,2};
    const auto vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::Vertex));
    const auto indexBuffer = resources.Buffers().CreateIndex(indices, uint32_t(std::size(indices)));
    resources.Lifetime().AcquireOwnedSystem<renderer::DeferredResources>().gbufferShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    const auto materialBuffer = resources.Buffers().CreateConstant(96);
    ASSERT_TRUE(vertexBuffer && indexBuffer && resources.Lifetime().AcquireOwnedSystem<renderer::DeferredResources>().gbufferShader && materialBuffer);
    renderer::Camera camera;
    camera.m_position = {};
    camera.LookAt({0, 0, 1});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    const auto frustum = math::Frustum::FromViewProjection(camera.GetViewProjection());
    renderer::OcclusionPasses passes;
    passes.terrainGBuffer = passes.terrainForward = false;
    renderer::RenderSettings warmupSettings;
    renderer::RenderViewInputs warmup{{}, {backend, resources, camera, warmupSettings, {}, UINT32_MAX}};
    auto warmupCuller = std::make_unique<renderer::OcclusionCuller>();
    warmup.renderInputs = std::make_shared<renderer::RenderInputs>();
    warmup.occlusionCuller = warmupCuller.get();
    warmup.occlusionCullingEnabled = true;
    warmup.cullingView = renderer::MakeRenderCullingView(warmup.camera, nullptr, warmup.taaJitterNdcX, warmup.taaJitterNdcY);
    warmup.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
    renderer::PrepareViewOcclusion(renderer::ViewVisibility{warmup}, warmup, passes);
    // Producer-side buffer resolution must expose its native-frame wait, while all input resources are already live.
    backend.renderThread = false;
    const std::array<const char*, 16> cases{{"opaque", "no-interior", "wind", "skinned", "alpha-cutout",
        "alpha-texture", "unknown-vertex", "unknown-opacity", "invalid-material", "lod-fade", "depth-bias",
        "transparent", "distance-culled", "frustum-culled", "disabled-pass", "hidden-item"}};
    for (bool deferred : {false, true}) for (size_t index = 0; index < cases.size(); ++index) {
        SCOPED_TRACE(std::string(deferred ? "deferred=" : "forward=") + cases[index]);
        renderer::RenderSettings settings;
        auto snapshot = std::make_shared<renderer::RenderInputs>();
        renderer::RenderObject object;
        object.itemCount = 1;
        object.colorEligible = true;
        object.boundsCenter = object.sortPosition = {0, 0, 10};
        object.boundsRadius = 2;
        object.world.m[2][3] = 10;
        renderer::RenderMeshItem item;
        item.EditGeometry().vertexBuffer = vertexBuffer;
        item.EditGeometry().indexBuffer = indexBuffer;
        item.EditGeometry().indexCount = uint32_t(std::size(indices));
        item.EditGeometry().vertexCount = uint32_t(vertices.size());
        item.EditGeometry().occluderRadius = 1;
        item.material.valid = true;
        item.material.shader = resources.Lifetime().AcquireOwnedSystem<renderer::DeferredResources>().gbufferShader;
        item.material.paramsBuffer = materialBuffer;
        item.material.capabilities.gbufferEquivalentShader = true;
        item.material.shaderCapabilities = {renderer::ShaderVertexContract::STANDARD_SURFACE,
            renderer::ShaderSurfaceContract::STANDARD_PBR, renderer::ShaderOpacityContract::ALPHA_CLIP,
            renderer::ShaderVariantSet::STANDARD_SURFACE};
        const auto set = [&](size_t offset, float value) {
            std::memcpy(item.material.gbufferParams.data() + offset, &value, sizeof(value));
        };
        set(12, 1);
        switch (index) {
        case 1:
            item.EditGeometry().occluderRadius = 0;
            break;
        case 2:
            set(68, 0.2f);
            break;
        case 3:
            object.skinned = true;
            break;
        case 4:
            set(64, 0.5f);
            break;
        case 5: {
            const uint32_t albedoBit = 1;
            std::memcpy(item.material.gbufferParams.data() + 80, &albedoBit, sizeof(albedoBit));
            break;
        }
        case 6:
            item.material.shaderCapabilities.vertex = renderer::ShaderVertexContract::UNKNOWN;
            break;
        case 7:
            item.material.shaderCapabilities.opacity = renderer::ShaderOpacityContract::UNKNOWN;
            break;
        case 8:
            item.material.valid = false;
            break;
        case 9:
            object.lodDither = 0.5f;
            break;
        case 10:
            item.material.depthBias = 1;
            break;
        case 11:
            item.material.capabilities.blend = renderer::BlendMode::ALPHA_BLEND;
            break;
        case 13:
            object.boundsCenter.x = object.sortPosition.x = object.world.m[0][3] = 100;
            break;
        case 15:
            item.visible = false;
            break;
        default:
            break;
        }
        snapshot->geometry.EditObjects().push_back(object);
        snapshot->items.push_back(item);
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        auto culler = std::make_unique<renderer::OcclusionCuller>();
        context.renderInputs = snapshot;
        context.occlusionCuller = culler.get();
        context.occlusionCullingEnabled = true;
        context.isDeferred = deferred;
        context.width = context.height = 128;
        context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
        context.cullingView.frustum = frustum;
        context.frustumCullingEnabled = index == 13;
        context.cullMaxDistance = index == 12 ? 5.0f : 0.0f;
        auto activePasses = passes;
        if (index == 14) {
            activePasses.meshGBuffer = activePasses.meshForward = false;
        }
        backend.cpuFrameWaits = backend.threadChecks = 0;

        renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context, activePasses);

        if (index == 0) {
            EXPECT_TRUE(renderer::IsViewOcclusionCurrent(renderer::ViewVisibility{context}));
            EXPECT_FALSE(culler->TestAndRaster({0,0,20}, 0.05f));
        } else {
            EXPECT_EQ(backend.threadChecks, 0u);
            EXPECT_EQ(backend.cpuFrameWaits, 0u);
            EXPECT_TRUE(culler->TestAndRaster({0,0,20}, 0.05f));
        }
    }
    // The inline fake has no worker to marshal shutdown resource operations to.
    backend.renderThread = true;
}

/// @brief Rejects same version culler replacement during native preparation.
TEST_F(WaterFarRenderPassTest, RejectsSameVersionCullerReplacementDuringNativePreparation)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    std::array<renderer::Vertex, 8> vertices{};
    const std::array<math::Vector3, 8> positions{{
        {-0.25f,-0.25f,-0.25f}, {0.25f,-0.25f,-0.25f}, {0.25f,0.25f,-0.25f}, {-0.25f,0.25f,-0.25f},
        {-0.25f,-0.25f,0.25f}, {0.25f,-0.25f,0.25f}, {0.25f,0.25f,0.25f}, {-0.25f,0.25f,0.25f}}};
    for (size_t i = 0; i < vertices.size(); ++i) vertices[i].position = positions[i];
    const uint32_t indices[]{0,2,1,0,3,2,4,5,6,4,6,7,
        0,4,7,0,7,3,1,2,6,1,6,5,0,1,5,0,5,4,3,7,6,3,6,2};
    const auto vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::Vertex));
    const auto indexBuffer = resources.Buffers().CreateIndex(indices, uint32_t(std::size(indices)));
    const auto materialBuffer = resources.Buffers().CreateConstant(96);
    resources.Lifetime().AcquireOwnedSystem<renderer::DeferredResources>().gbufferShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    ASSERT_TRUE(vertexBuffer && indexBuffer && materialBuffer && resources.Lifetime().AcquireOwnedSystem<renderer::DeferredResources>().gbufferShader);
    renderer::Camera camera;
    camera.m_position = {};
    camera.LookAt({0, 0, 1});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    renderer::RenderSettings settings;
    renderer::OcclusionPasses passes;
    passes.terrainGBuffer = passes.terrainForward = false;
    auto warmupCuller = std::make_unique<renderer::OcclusionCuller>();
    renderer::RenderViewInputs warmup{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    warmup.renderInputs = std::make_shared<renderer::RenderInputs>();
    warmup.occlusionCuller = warmupCuller.get();
    warmup.occlusionCullingEnabled = true;
    warmup.cullingView = renderer::MakeRenderCullingView(warmup.camera, nullptr, warmup.taaJitterNdcX, warmup.taaJitterNdcY);
    warmup.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
    renderer::PrepareViewOcclusion(renderer::ViewVisibility{warmup}, warmup, passes);
    auto snapshot = std::make_shared<renderer::RenderInputs>();
    renderer::RenderObject object;
    object.itemCount = 1;
    object.colorEligible = true;
    object.boundsCenter = object.sortPosition = {3, 0, 10};
    object.boundsRadius = 0.5f;
    object.world.m[0][3] = 3;
    object.world.m[2][3] = 10;
    renderer::RenderMeshItem item;
    item.EditGeometry().vertexBuffer = vertexBuffer;
    item.EditGeometry().indexBuffer = indexBuffer;
    item.EditGeometry().vertexCount = uint32_t(vertices.size());
    item.EditGeometry().indexCount = uint32_t(std::size(indices));
    item.EditGeometry().occluderRadius = 0.2f;
    item.material.valid = true;
    item.material.shader = resources.Lifetime().AcquireOwnedSystem<renderer::DeferredResources>().gbufferShader;
    item.material.paramsBuffer = materialBuffer;
    item.material.capabilities.gbufferEquivalentShader = true;
    item.material.shaderCapabilities = {renderer::ShaderVertexContract::STANDARD_SURFACE,
        renderer::ShaderSurfaceContract::STANDARD_PBR, renderer::ShaderOpacityContract::ALPHA_CLIP,
        renderer::ShaderVariantSet::STANDARD_SURFACE};
    const float alpha = 1;
    std::memcpy(item.material.gbufferParams.data() + 12, &alpha, sizeof(alpha));
    snapshot->geometry.EditObjects().push_back(object);
    snapshot->items.push_back(item);
    for (bool deferred : {false, true}) {
        SCOPED_TRACE(deferred);
        auto original = std::make_unique<renderer::OcclusionCuller>();
        auto replacement = std::make_unique<renderer::OcclusionCuller>();
        auto otherCamera = camera;
        otherCamera.m_position.x = 1;
        otherCamera.LookAt({1, 0, 1});
        replacement->Reset(otherCamera);
        replacement->TestAndRaster({0,0,5}, 2, 1);
        ASSERT_FALSE(replacement->TestAndRaster({0,0,20}, 0.01f));
        ASSERT_TRUE(replacement->TestAndRaster({3,0,20}, 0.01f));
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        context.renderInputs = snapshot;
        context.occlusionCuller = original.get();
        context.isDeferred = deferred;
        context.occlusionCullingEnabled = true;
        context.frustumCullingEnabled = false;
        context.width = context.height = 128;
        bool replaced = false;
        backend.renderThread = false;
        backend.afterCpuFrameWait = [&] {
            if (replaced) {
                return;
            }
            replaced = true;
            EXPECT_EQ(original->GetDepthResetCount(), replacement->GetDepthResetCount());
            context.occlusionCuller = replacement.get();
        };

        context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
        context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
        renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context, passes);

        backend.afterCpuFrameWait = {};
        backend.renderThread = true;
        ASSERT_TRUE(replaced);
        EXPECT_FALSE(renderer::IsViewOcclusionCurrent(renderer::ViewVisibility{context}));
        EXPECT_FALSE(renderer::IsViewOccluded(renderer::ViewVisibility{context}, {0,0,20}, 0.01f));
        EXPECT_TRUE(replacement->TestAndRaster({3,0,20}, 0.01f));
    }
}

/// @brief Late release after renderer detach never calls the expired renderer.
TEST_F(WaterFarRenderPassTest, LateReleaseAfterRendererDetachNeverCallsTheExpiredRenderer)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    const uint8_t pixel[] = {0, 0, 0, 255};
    const auto texture = resources.Textures().Create(pixel, 1, 1);
    const auto vertices = resources.Buffers().CreateVertex(pixel, sizeof(pixel), sizeof(pixel));
    const auto constants = resources.Buffers().CreateConstant(16);
    const auto structured = resources.Buffers().CreateStructured(pixel, 1, sizeof(pixel));
    const auto target = resources.RenderTargets().Create(1, 1, renderer::CameraDepthTargetDesc(1));
    const auto state = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
    ASSERT_TRUE(texture && vertices && constants && structured && target && state);
    resources.Lifetime().PrepareRendererShutdown();
    const uint32_t checksBeforeLateDestructors = backend.threadChecks;
    resources.Release(texture);
    resources.Release(vertices);
    resources.Release(constants);
    resources.Release(structured);
    resources.Release(target);
    resources.Release(state);
    resources.Release(renderer::ResourceHandle<renderer::ShaderTag>{});
    resources.Release(renderer::ResourceHandle<renderer::AccelerationStructureTag>{});
    resources.Lifetime().PrepareRendererShutdown();
    EXPECT_EQ(backend.threadChecks, checksBeforeLateDestructors);
}

/// @brief Gives production post-process passes valid fake resources and resolved water inputs.
void ConfigureUnderwaterPassContext(renderer::ResourceManager& resources, renderer::RenderViewInputs& context,
                                    bool optical, float lightStrength)
{
    // 各パスが読む資源は、持ち主 (共通・ポスト・雲・影) とビューごとの資源へ分かれて置かれている。
    auto& shared = fbzz::renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
    shared.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
    shared.lightCB = resources.Buffers().CreateConstant(256);
    resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB = resources.Buffers().CreateConstant(256);
    postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
    fbzz::renderer_test::AcquireEmptyOwner<renderer::VolumetricCloudResources>(resources).volumetricCloudCB
        = resources.Buffers().CreateConstant(sizeof(renderer::RenderCloudConstants));
    postProcessRes.volumetricShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Lighting/VolumetricLight.cs.hlsl");
    postProcessRes.compositeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/Composite.hlsl");
    shared.postprocPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });

    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    const auto shadow = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    const auto raw = resources.RenderTargets().CreateComputeTexture(32, 32);
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, shadow);
    context.resourceRegistry.BindTexture(renderer::resname::VOLUMETRIC_RAW, raw);
    const auto atlas = resources.RenderTargets().Create(64, 64,
        renderer::RenderTargetDesc{1, renderer::Format::RGBA32F, false});
    const auto interfaceMask = resources.RenderTargets().Create(64, 64,
        renderer::RenderTargetDesc{1, renderer::Format::RGBA32F, false});
    const math::Vector4 mediumRows[] = {{22349, 1, 0, 5}, {}, {}, {}, {64, 64, 1024, 0}};
    if (!context.viewResources) {
        // ビューごとの資源を自分で用意していない呼び出し元のために、水媒質の表だけを置く共有の入れ物を使う。毎回空にしてから使う。
        static renderer::RenderViewResources fallbackView;
        fallbackView.waterMedium.ClearAll();
        context.viewResources = &fallbackView;
    }
    context.viewResources->advancedGraphicsCB = resources.Buffers().CreateConstant(256);
    // 体積光の結果はグラフの一時資源でビューには無い。このテストはグラフを通さないので、論理名へ束縛する実体を自前で作る。
    context.resourceRegistry.BindTexture(renderer::resname::VOLUMETRIC_RESULT, resources.RenderTargets().CreateComputeTexture(64, 64));
    context.viewResources->waterMedium.table = resources.Buffers().CreateStructured(mediumRows, 5, sizeof(math::Vector4));
    context.resourceRegistry.BindTarget(renderer::resname::WATER_MEDIUM_ATLAS, atlas);
    context.resourceRegistry.BindTarget(renderer::resname::WATER_INTERFACE, interfaceMask);
    context.waterMediumPlanned = context.waterInterfacePlanned = true;
    context.width = context.height = 64;
    context.time = 3.0f;
    auto inputs = std::make_shared<renderer::RenderInputs>();
    auto& underwater = inputs->EditView().environment.underwater;
    underwater.enabled = true;
    underwater.opticalEnabled = optical;
    underwater.strength = 1.0f;
    underwater.depth = 1.0f;
    underwater.absorption = {0.2f, 0.1f, 0.05f};
    underwater.scattering = {0.01f, 0.02f, 0.03f};
    underwater.phaseG = 0.4f;
    underwater.surfaceY = 0.0f;
    underwater.bottomY = -8.0f;
    underwater.maxDistance = 120.0f;
    underwater.lightStrength = lightStrength;
    underwater.lightSteps = 48;
    context.renderInputs = std::move(inputs);
}

/// @brief Runs Composite with only the resources it declares for underwater light.
void ExecuteUnderwaterComposite(renderer::ResourceManager& resources, renderer::RenderViewInputs& context)
{
    // 合成の出力先はパスの引数の論理名で渡し、登録簿へ束ねる。申告 (Setup) は実際のパスのものをそのまま使う。
    const auto compositeOutput = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    constexpr renderer::GraphTargetId COMPOSITE_OUTPUT{"CompositeOutput"};
    context.resourceRegistry.BindTarget(COMPOSITE_OUTPUT, compositeOutput);
    renderer::CompositePass compositePass{COMPOSITE_OUTPUT};
    renderer::IRenderPass& pass = compositePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), "Composite", context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    renderer::RenderPassOutputs outputs;
    pass.Execute(passResources, context, outputs);
    context.passResources = nullptr;
}

/// @brief Runs the production volumetric pass with its declared graph resources.
void ExecuteVolumetricLight(renderer::RenderViewInputs& context)
{
    renderer::RenderPassOutputs outputs;
    renderer::VolumetricLightPass volumetricPass;
    renderer::IRenderPass& pass = volumetricPass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    pass.Execute(passResources, context, outputs);
    context.passResources = nullptr;
}

/// @brief Persistent horizon plan keeps fresh time and survives same context callback eviction.
TEST_F(WaterFarRenderPassTest, PersistentHorizonPlanKeepsFreshTimeAndSurvivesSameContextCallbackEviction)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0, 5, -20};
    camera.LookAt({0, 0, 0});
    camera.m_far = 200;
    renderer::RenderSettings settings;
    settings.geometry.drawMode = renderer::GeometryDrawMode::CPU;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    auto scene = std::make_shared<renderer::RenderInputs>();
    scene->sceneGeneration = 7;
    renderer::RenderWaterInput water;
    water.aabbMin = {-50, 0, -50};
    water.aabbMax = {50, 0, 50};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.constants.normalParams = {100, 100, 1, 1};
    water.constants.surfaceParams = {0.85f, 0.5f, 0.02f, 5};
    water.constants.timeParams = {1, 1, 1, 2};
    water.adaptivePatchLod = water.farOceanEnabled = true;
    // Seven leaves force mixed stitch groups so the first Submit runs during traversal.
    water.patchLod.cellsPerPatch = 4;
    water.patchLod.maxDepth = 2;
    water.patchLod.maxPatches = 7;
    std::array<renderer::WaterVertex, 25> vertices{};
    for (uint32_t z = 0; z <= 4; ++z)
        for (uint32_t x = 0; x <= 4; ++x) {
            const math::Vector2 uv{static_cast<float>(x) / 4, static_cast<float>(z) / 4};
            vertices[z * 5 + x] = {{uv.x, 0, uv.y}, uv};
        }
    water.patchVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
    backend.watchedVertices = water.patchVertexBuffer;
    for (uint32_t mask = 0; mask < water.patchIndexBuffers.size(); ++mask) {
        std::vector<uint32_t> indices;
        ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, mask, indices));
        water.patchIndexBuffers[mask] = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        water.patchIndexCounts[mask] = static_cast<uint32_t>(indices.size());
    }
    scene->EditView().water.push_back(water);
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    renderer::SurfacePatchSelectionCache selectionCache;
    context.surfacePatchSelectionCache = &selectionCache;
    context.renderInputs = scene;
    context.width = context.height = 64;
    context.frustumCullingEnabled = false;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    renderer::SurfacePatchSurface surface;
    surface.minHeight = -water.margin.vertical;
    surface.maxHeight = water.margin.vertical;
    surface.horizontalDisplacement = water.margin.horizontal;
    renderer::SurfacePatchView view;
    view.cameraPosition = camera.m_position;
    view.cameraForward = camera.GetForward().Normalized();
    view.projectionScalePixels = std::abs(camera.GetProjectionMatrix().m[1][1]) * context.height * 0.5f;
    view.viewportHeight = context.height;
    view.minProjectionDistance = (std::max)(camera.m_near, 0.001f);
    view.orthographic = camera.m_projection == renderer::ProjectionMode::Orthographic;
    view.includeCulledPatches = true;
    renderer::SurfacePatchSelectionCacheOwner owner;
    renderer::SurfacePatchSelectionCacheOwner::ViewKey key{
        resources.GetInstanceId(), resources.Lifetime().CurrentEpoch(), scene->sceneGeneration, 1, hdr.id, hdr.gen};
    std::weak_ptr<const renderer::SurfacePatchSelection> nearPlan;
    {
        const auto lease = owner.Borrow(key, selectionCache);
        pass.Execute(passResources, context, outputs);
        ASSERT_GT(backend.draws.size(), 1u);
        const auto domain = backend.draws.front().horizonPatchDomain;
        ASSERT_GT(domain.z, 0.0f);
        ASSERT_GT(domain.w, 0.0f);
        surface.localMin = {domain.x, domain.y};
        surface.localMax = {domain.x + domain.z, domain.y + domain.w};
        const auto selected = selectionCache.FindOwned(surface, water.patchLod, view);
        ASSERT_NE(selected, nullptr);
        nearPlan = selected;
    }
    scene->EditView().water.front().constants.timeParams.w = 7;
    backend.draws.clear();
    backend.submittedCalls.clear();
    bool evicted = false;
    const std::weak_ptr<const renderer::RenderInputs> replacedScene = scene;
    backend.afterSubmit = [&] {
        if (evicted || backend.submittedCalls.back().vertexBuffer != water.patchVertexBuffer) {
            return;
        }
        evicted = true;
        selectionCache.Clear();
        renderer::SurfacePatchSelectionCache nested;
        const auto nestedLease = owner.Borrow(key, nested);
        EXPECT_EQ(nested.FindOwned(surface, water.patchLod, view), nullptr);
        EXPECT_FALSE(nearPlan.expired());
        context.renderInputs = std::make_shared<renderer::RenderInputs>();
        scene.reset();
        EXPECT_FALSE(replacedScene.expired());
    };

    {
        const auto lease = owner.Borrow(key, selectionCache);
        EXPECT_EQ(selectionCache.FindOwned(surface, water.patchLod, view), nearPlan.lock());
        pass.Execute(passResources, context, outputs);
    }
    backend.afterSubmit = {};

    EXPECT_TRUE(evicted);
    EXPECT_TRUE(nearPlan.expired());
    EXPECT_TRUE(replacedScene.expired());
    ASSERT_GT(backend.draws.size(), 1u);
    for (const auto& draw : backend.draws) {
        EXPECT_FLOAT_EQ(draw.farOceanParams.y, 1);
        EXPECT_FLOAT_EQ(draw.timeParams.w, 7);
    }
    scene = std::make_shared<renderer::RenderInputs>();
    scene->sceneGeneration = key.sceneGeneration;
    scene->EditView().water.push_back(water);
    context.renderInputs = scene;
    {
        const auto lease = owner.Borrow(key, selectionCache);
        pass.Execute(passResources, context, outputs);
        ASSERT_NE(selectionCache.FindOwned(surface, water.patchLod, view), nullptr);
    }
    const std::weak_ptr<const renderer::RenderInputs> retiredScene = scene;
    context.renderInputs.reset();
    scene.reset();
    EXPECT_TRUE(retiredScene.expired());
    ++key.sceneGeneration;
    {
        const auto lease = owner.Borrow(key, selectionCache);
        EXPECT_EQ(selectionCache.FindOwned(surface, water.patchLod, view), nullptr);
    }
    colorCopy.Release(resources);
    depthCopy.Release(resources);
    resources.Lifetime().Reset();
    key.resourceEpoch = resources.Lifetime().CurrentEpoch();
    {
        const auto lease = owner.Borrow(key, selectionCache);
        EXPECT_EQ(selectionCache.FindOwned(surface, water.patchLod, view), nullptr);
    }
}

/// @brief Auxiliary passes pin their water inputs across snapshot replacement.
TEST_F(WaterFarRenderPassTest, AuxiliaryPassesPinTheirWaterInputsAcrossSnapshotReplacement)
{
    for (uint32_t mode = 0; mode < 3; ++mode) {
        SCOPED_TRACE(mode);
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        camera.m_position = {0, 5, -20};
        camera.LookAt({0, 0, 0});
        camera.m_far = 200;
        renderer::RenderSettings settings;
        settings.geometry.drawMode = renderer::GeometryDrawMode::CPU;
        auto& outlineMask = renderer_test::AcquireEmptyOwner<renderer::OutlineMaskResources>(resources);
        renderer::RenderViewResources viewTargets;
        auto& atlas = viewTargets.waterMediumAtlasRT;
        auto& interfaceMask = viewTargets.waterInterfaceRT;
        (void)atlas.Ensure(resources, 64, 64, renderer::RenderTargetDesc{1, renderer::Format::RGBA32F, true, true});
        (void)interfaceMask.Ensure(resources, 64, 64, renderer::RenderTargetDesc{1, renderer::Format::RGBA32F, true, true});
        ASSERT_TRUE(atlas.IsValid() && interfaceMask.IsValid());
        viewTargets.waterMedium.bodies = {{0, 0, 0, {-50, -50, 50, 50}}, {1, 0, 0, {-50, -50, 50, 50}}};
        viewTargets.waterMedium.tileResolution = 32;
        viewTargets.waterMedium.bodyCount = 2;
        const std::array<math::Vector4, 5> rows{};
        viewTargets.waterMedium.table = resources.Buffers().CreateStructured(rows.data(), rows.size(), sizeof(math::Vector4));
        outlineMask.selectionMaskPso = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        ASSERT_TRUE(viewTargets.waterMedium.table.IsValid() && outlineMask.selectionMaskPso.IsValid());
        auto scene = std::make_shared<renderer::RenderInputs>();
        renderer::RenderWaterInput water;
        water.aabbMin = {-50, 0, -50};
        water.aabbMax = {50, 0, 50};
        water.constants.worldMatrix = math::Matrix4::Identity();
        water.constants.timeParams.w = 13;
        water.selected = water.adaptivePatchLod = true;
        water.patchLod.cellsPerPatch = 4;
        water.patchLod.maxDepth = 0;
        water.patchLod.maxPatches = 1;
        std::array<renderer::WaterVertex, 25> vertices{};
        water.patchVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
        backend.watchedVertices = water.patchVertexBuffer;
        std::vector<uint32_t> indices;
        ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, 0, indices));
        water.patchIndexBuffers[0] = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        water.patchIndexCounts[0] = static_cast<uint32_t>(indices.size());
        scene->EditView().water = {water, water};
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        context.viewResources = &viewTargets;
        renderer::RenderPassOutputs outputs;
        renderer::SurfacePatchSelectionCache selectionCache;
        context.surfacePatchSelectionCache = &selectionCache;
        context.renderInputs = scene;
        context.width = context.height = 64;
        context.frustumCullingEnabled = false;
        context.waterMediumPlanned = context.waterInterfacePlanned = context.selectionOutlineEnabled = true;
        const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
        context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
        context.resourceRegistry.BindTarget(renderer::resname::WATER_MEDIUM_ATLAS, atlas.Handle());
        context.resourceRegistry.BindTarget(renderer::resname::WATER_INTERFACE, interfaceMask.Handle());
        const std::weak_ptr<const renderer::RenderInputs> retired = scene;
        bool replaced = false;
        backend.afterSubmit = [&] {
            if (replaced || backend.submittedCalls.back().vertexBuffer != water.patchVertexBuffer) {
                return;
            }
            replaced = true;
            context.renderInputs = std::make_shared<renderer::RenderInputs>();
            scene.reset();
            selectionCache.Clear();
            EXPECT_FALSE(retired.expired());
        };
        renderer::PassBuilder builder;
        renderer::WaterMediumAtlasPass atlasPass;
        renderer::WaterInterfacePass interfacePass;
        if (mode == 0) {
            static_cast<renderer::IRenderPass&>(atlasPass).Setup(builder, context);
        }
        if (mode == 1) {
            static_cast<renderer::IRenderPass&>(interfacePass).Setup(builder, context);
        }
        if (mode == 2) {
            builder.Read(renderer::resname::WATER_MEDIUM_ATLAS);
        }
        renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), "WaterSnapshotLifetime", context.outsideGraphBlackboard.get());
        context.passResources = &passResources;
        if (mode == 0) {
            atlasPass.Execute(passResources, context, outputs);
        }
        if (mode == 1) {
            interfacePass.Execute(passResources, context, outputs);
        }
        if (mode == 2) {
            renderer::WaterSelectionMaskSystem(renderer::GeometryDrawParts{renderer::PartReader{context}}, context, context.settings.ssr, outputs);
        }
        backend.afterSubmit = {};
        EXPECT_TRUE(replaced);
        EXPECT_TRUE(retired.expired());
        ASSERT_EQ(backend.draws.size(), 2u);
        for (const auto& draw : backend.draws) EXPECT_FLOAT_EQ(draw.timeParams.w, 13);
        atlas.Release(resources);
        interfaceMask.Release(resources);
    }
}

/// @brief Continuous height field columns cull across tiles without closing holes or underground views.
TEST_F(WaterFarRenderPassTest, ContinuousHeightFieldColumnsCullAcrossTilesWithoutClosingHolesOrUndergroundViews)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    const auto makeTile = [&](bool mountain) {
        renderer::RenderTerrainInput terrain;
        auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
        std::vector<renderer::Vertex> vertices;
        for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
            const float height = mountain ? float(z * 2) : 0;
            geometry->heights.push_back(height);
            renderer::Vertex vertex;
            vertex.position = {float(x * 2), height, float(z * 2)};
            vertices.push_back(vertex);
        }
        for (uint16_t z = 0; z < 4; ++z) for (uint16_t x = 0; x < 4; ++x) {
            const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
            geometry->indices[0].insert(geometry->indices[0].end(),{a,b,c,c,b,d});
        }
        geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
        geometry->columns.push_back({{0,mountain ? 4.0f : 0.0f,8,8},mountain ? 4.0f : 0.0f});
        renderer::RenderTerrainPatch patch;
        patch.gpuPatch = {0, 0, 5, 5, 5, 5, 2, 0};
        patch.aabbMax = {8, mountain ? 8.0f : 0.0f, 8};
        patch.occlusion = geometry;
        patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(),vertices.size() * sizeof(renderer::Vertex),sizeof(renderer::Vertex));
        for (size_t lod = 0; lod < 3; ++lod) {
            const std::vector<uint32_t> indices(geometry->indices[lod].begin(),geometry->indices[lod].end());
            patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(),uint32_t(indices.size()));
            patch.indexCountLOD[lod] = uint32_t(indices.size());
        }
        terrain.chunkWorldSize = 8;
        terrain.constants.worldMatrix = math::Matrix4::Identity();
        terrain.constants.worldMatrix.m[0][3] = -4;
        terrain.constants.worldMatrix.m[2][3] = mountain ? 0.0f : -8.0f;
        terrain.patches.push_back(patch);
        return std::pair{terrain,geometry};
    };
    auto foreground = makeTile(false), mountain = makeTile(true);
    auto scene = std::make_shared<renderer::RenderInputs>();
    scene->EditView().terrains = {foreground.first, mountain.first};
    renderer::Camera camera;
    camera.m_position = {0, 2, -4};
    camera.LookAt({0, 2, 10});
    camera.m_projection = renderer::ProjectionMode::Perspective;
    camera.m_orthoHeight = 20;
    camera.m_far = 100;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{},{backend,resources,camera,settings,{},UINT32_MAX}};
    context.renderInputs = scene;
    context.occlusionCullingEnabled = true;
    renderer::OcclusionCuller culler;
    context.occlusionCuller = &culler;
    backend.cpuFrameWaits = 0;
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_EQ(backend.cpuFrameWaits, 0u);
    EXPECT_FALSE(culler.TestAndRaster({-1,3,20},0.05f));
    EXPECT_TRUE(culler.TestAndRaster({-1,10,20},0.05f));
    camera.m_position.y = -1;
    camera.LookAt({0, -1, 10});
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_TRUE(culler.TestAndRaster({-1,3,20},0.05f));
    camera.m_position.y = 2;
    camera.LookAt({0, 2, 10});
    for (size_t lod = 0; lod < 3; ++lod) {
        auto& indices = mountain.second->indices[lod];
        indices.erase(indices.begin() + 30, indices.begin() + 36);
        auto& patch = scene->EditView().terrains[1].patches[0];
        patch.indexCountLOD[lod] = uint32_t(indices.size());
        const std::vector<uint32_t> gpu(indices.begin(),indices.end());
        patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(gpu.data(),uint32_t(gpu.size()));
    }
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_TRUE(culler.TestAndRaster({-1,3,20},0.05f));
    // 視点を平地に置き、遠景の二本の遮蔽列の間から見える配置を確認する。
    auto distantScene = std::make_shared<renderer::RenderInputs>();
    for (int tile = -6; tile < 0; ++tile) {
        auto flat = foreground.first;
        flat.constants.worldMatrix.m[2][3] = static_cast<float>(tile * 8);
        distantScene->EditView().terrains.push_back(std::move(flat));
    }
    auto distantHill = makeTile(true);
    distantHill.second->columns = {{{0, 4, 2, 8}, 4}, {{6, 4, 8, 8}, 4}};
    distantScene->EditView().terrains.push_back(std::move(distantHill.first));
    context.renderInputs = distantScene;
    camera.m_position = {0, 2, -40};
    camera.m_fovY = 18;
    camera.m_aspect = 1;
    camera.LookAt({0, 2, 10});
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_FALSE(culler.TestAndRaster({-3.9f, 2, 20}, 0.02f));
    EXPECT_TRUE(culler.TestAndRaster({0, 2, 20}, 0.02f));
}
/// @brief Reuses immutable height field proof across view masks and LOD choices.
TEST_F(WaterFarRenderPassTest, ReusesImmutableHeightFieldProofAcrossViewMasksAndLodChoices)
{
    struct RestoreProfiler {
        bool m_enabled = profiler::Profiler::IsEnabled();
        bool m_requested = profiler::Profiler::IsRecordingRequested();
        profiler::PerformanceCaptureFilter m_filter = profiler::Profiler::GetRequestedCaptureFilter();
        ~RestoreProfiler()
        {
            profiler::Profiler::RequestCaptureFilter(m_filter);
            profiler::Profiler::SetEnabled(false);
            profiler::Profiler::SetEnabled(m_enabled);
            profiler::Profiler::RequestRecording(m_requested);
        }
    } restore;
    ASSERT_TRUE(profiler::Profiler::RequestCaptureFilter({"General", "ViewOcclusion::Terrain"}));
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    const auto makeTile = [&](bool mountain) {
        renderer::RenderTerrainInput terrain;
        auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
        std::vector<renderer::Vertex> vertices;
        for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
            const float height = mountain ? float(z * 2) : 0;
            geometry->heights.push_back(height);
            renderer::Vertex vertex;
            vertex.position = {float(x * 2), height, float(z * 2)};
            vertices.push_back(vertex);
        }
        for (uint16_t z = 0; z < 4; ++z) for (uint16_t x = 0; x < 4; ++x) {
            const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
            geometry->indices[0].insert(geometry->indices[0].end(), {a,b,c,c,b,d});
        }
        geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
        geometry->columns.assign(5, {{0, mountain ? 4.0f : 0.0f, 8, 8}, mountain ? 4.0f : 0.0f});
        renderer::RenderTerrainPatch patch;
        patch.gpuPatch = {0, 0, 5, 5, 5, 5, 2, 0};
        patch.aabbMax = {8, mountain ? 8.0f : 0.0f, 8};
        patch.occlusion = geometry;
        patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
        for (size_t lod = 0; lod < 3; ++lod) {
            const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
            patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
            patch.indexCountLOD[lod] = uint32_t(indices.size());
        }
        terrain.chunkWorldSize = 8;
        terrain.constants.worldMatrix = math::Matrix4::Identity();
        terrain.constants.worldMatrix.m[0][3] = -4;
        terrain.constants.worldMatrix.m[2][3] = mountain ? 0.0f : -8.0f;
        terrain.patches.push_back(patch);
        return terrain;
    };
    auto snapshot = std::make_shared<renderer::RenderInputs>();
    snapshot->EditView().terrains = {makeTile(false), makeTile(true)};
    renderer::Camera camera;
    camera.m_position = {0, 2, -4};
    camera.LookAt({0, 2, 10});
    camera.m_far = 100;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    renderer::OcclusionCuller culler;
    context.renderInputs = snapshot;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    const auto capture = [&](uint32_t mask, float chunkSize) {
        context.cullingMask = mask;
        for (auto& terrain : snapshot->EditView().terrains) terrain.chunkWorldSize = chunkSize;
        resources.Lifetime().AdvanceFrame();
        culler.Reset(camera);
        profiler::Profiler::BeginFrame();
        renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
        profiler::Profiler::EndFrame();
        EXPECT_TRUE(profiler::Profiler::GetSnapshot().complete);
        const auto& records = profiler::Profiler::GetLastFrameRecords();
        const auto count = [&records](const char* scope) {
            return size_t(std::count_if(records.begin(), records.end(), [scope](const auto& record) {
                return std::strcmp(record.name, scope) == 0;
            }));
        };
        return std::array{count("ViewOcclusion::TerrainProofBuild"), count("ViewOcclusion::TerrainPatchTopology"),
            count("ViewOcclusion::TerrainSeamLayout"), count("ViewOcclusion::TerrainSeamPatch"),
            count("ViewOcclusion::TerrainVolumeTree"), count("ViewOcclusion::TerrainVolumeRefit")};
    };
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 2, 1, 2, 1, 0}));
    ASSERT_FALSE(culler.TestAndRaster({-1,3,20}, 0.05f));
    EXPECT_EQ(capture(0, 8), (std::array<size_t, 6>{0, 0, 0, 0, 0, 0}));
    EXPECT_TRUE(culler.TestAndRaster({-1,3,20}, 0.05f));
    // Layer zero remains included; only unused mask bits and the viewing LOD threshold change across these frames.
    constexpr std::array<std::pair<uint32_t, float>, 6> VIEWS{{
        {1u,8.0f}, {UINT32_MAX,8.0f}, {UINT32_MAX,1.0f}, {UINT32_MAX,8.0f}, {1u,1.0f}, {UINT32_MAX,8.0f}}};
    for (const auto& [mask, chunkSize] : VIEWS) {
        SCOPED_TRACE("mask=" + std::to_string(mask) + " chunkSize=" + std::to_string(chunkSize));
        EXPECT_EQ(capture(mask, chunkSize), (std::array<size_t, 6>{0, 0, 0, 0, 0, 0}));
        EXPECT_FALSE(culler.TestAndRaster({-1,3,20}, 0.05f));
    }
    auto& mountain = snapshot->EditView().terrains[1].patches[0];
    auto changed = std::make_shared<renderer::TerrainOcclusionGeometry>(*mountain.occlusion);
    changed->heights[12] += 0.25f;
    for (auto& column : changed->columns) column.minimumHeight -= 0.25f;
    mountain.occlusion = std::move(changed);
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 1, 0, 1, 1, 1}));
    std::vector<math::Vector4> refitted(renderer::OcclusionCuller::kGpuRows);
    culler.CopyGpuRows(refitted);
    EXPECT_FALSE(culler.TestAndRaster({-1,3,20}, 0.05f));
    const auto edited = mountain.occlusion;
    changed = std::make_shared<renderer::TerrainOcclusionGeometry>(*mountain.occlusion);
    changed->heights[2] += 0.25f;
    mountain.occlusion = std::move(changed);
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 1, 0, 1, 0, 0}));
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{0, 0, 0, 0, 0, 0}));
    // A new proof request also rejects the crack while its two patch owners stay unchanged.
    mountain.aabbMax.y += 0.25f;
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 0, 0, 1, 0, 0}));
    mountain.aabbMax.y -= 0.25f;
    mountain.occlusion = edited;
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 1, 0, 0, 1, 1}));

    changed = std::make_shared<renderer::TerrainOcclusionGeometry>(*edited);
    changed->columns[2].rectangle.x += 0.25f;
    mountain.occlusion = std::move(changed);
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 1, 0, 1, 1, 0}));
    mountain.occlusion = edited;
    EXPECT_EQ(capture(UINT32_MAX, 8), (std::array<size_t, 6>{1, 1, 0, 1, 1, 0}));
    std::vector<math::Vector4> rebuilt(renderer::OcclusionCuller::kGpuRows);
    culler.CopyGpuRows(rebuilt);
    EXPECT_EQ(std::memcmp(refitted.data(), rebuilt.data(), rebuilt.size() * sizeof(math::Vector4)), 0);
}

/// @brief Height field box faces preserve the six face depth reference across eye boundaries.
TEST_F(WaterFarRenderPassTest, HeightFieldBoxFacesPreserveTheSixFaceDepthReferenceAcrossEyeBoundaries)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    auto& terrainRasterRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::TerrainRasterResources>(resources);
    terrainRasterRes.terrainShader = resources.Shaders().Load("Assets/Shaders/Terrain/Terrain.hlsl");
    ASSERT_TRUE(terrainRasterRes.terrainShader);
    renderer::RenderSettings settings;
    renderer::Camera camera;
    camera.m_fovY = 60;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    auto actual = std::make_unique<renderer::OcclusionCuller>();
    auto reference = std::make_unique<renderer::OcclusionCuller>();
    std::vector<math::Vector4> actualRows(renderer::OcclusionCuller::kGpuRows);
    std::vector<math::Vector4> referenceRows(renderer::OcclusionCuller::kGpuRows);
    constexpr std::array<std::array<int,4>,6> BOX_FACES{{
        {0,3,2,1}, {4,5,6,7}, {0,4,7,3}, {1,2,6,5}, {0,1,5,4}, {3,7,6,2}}};
    constexpr std::array<math::Vector2,3> JITTERS{{{0,0}, {0.5f/128,-0.25f/128}, {-0.25f/128,0.5f/128}}};
    const float POSITIVE_INFINITY = std::numeric_limits<float>::infinity();
    for (float offset : {0.0f, 4096.0f}) {
        SCOPED_TRACE("world offset=" + std::to_string(offset));
        const auto makeTile = [&](bool mountain) {
            renderer::RenderTerrainInput terrain;
            auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
            std::vector<renderer::Vertex> vertices;
            for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
                const float height = mountain ? float(z * 2) : 0;
                geometry->heights.push_back(height);
                renderer::Vertex vertex;
                vertex.position = {float(x * 2), height, float(z * 2)};
                vertices.push_back(vertex);
            }
            for (uint16_t z = 0; z < 4; ++z) for (uint16_t x = 0; x < 4; ++x) {
                const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
                geometry->indices[0].insert(geometry->indices[0].end(), {a,b,c,c,b,d});
            }
            geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
            geometry->columns.push_back(mountain
                ? renderer::TerrainOcclusionColumn{{2,4,6,6},4}
                : renderer::TerrainOcclusionColumn{{0,0,8,8},0});
            renderer::RenderTerrainPatch patch;
            patch.gpuPatch = {0,0,5,5,5,5,2,0};
            patch.aabbMax = {8, mountain ? 8.0f : 0.0f, 8};
            patch.occlusion = geometry;
            patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
            for (size_t lod = 0; lod < 3; ++lod) {
                const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
                patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
                patch.indexCountLOD[lod] = uint32_t(indices.size());
            }
            terrain.chunkWorldSize = 8;
            terrain.constants.worldMatrix = math::Matrix4::Identity();
            terrain.constants.worldMatrix.m[0][3] = offset - 4;
            terrain.constants.worldMatrix.m[2][3] = offset + (mountain ? 0.0f : -8.0f);
            terrain.patches.push_back(patch);
            return terrain;
        };
        auto snapshot = std::make_shared<renderer::RenderInputs>();
        snapshot->EditView().terrains = {makeTile(false), makeTile(true)};
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        context.renderInputs = snapshot;
        context.occlusionCuller = actual.get();
        context.occlusionCullingEnabled = true;
        context.frustumCullingEnabled = false;
        context.width = context.height = 128;
        const math::Vector3 low{offset - 2, 0, offset + 4}, high{offset + 2, 4.0f - 0.01f, offset + 6};
        const math::Vector3 center{offset, high.y * 0.5f, offset + 5};
        const std::array<math::Vector3,8> vertices{{{low.x,low.y,low.z}, {high.x,low.y,low.z},
            {high.x,high.y,low.z}, {low.x,high.y,low.z}, {low.x,low.y,high.z},
            {high.x,low.y,high.z}, {high.x,high.y,high.z}, {low.x,high.y,high.z}}};
        const std::array<math::Vector3,8> eyes{{
            {low.x,2,offset - 4}, {high.x,2,offset - 4},
            {offset,6,low.z}, {offset,8.5f,high.z}, {offset,high.y,offset - 4},
            {offset - 3,2,offset - 4}, {offset + 3,2,offset - 4}, {offset,8.5f,offset + 7}}};
        for (size_t plane = 0; plane < eyes.size(); ++plane) {
            SCOPED_TRACE("plane=" + std::to_string(plane));
            const int extent = plane < 5 ? 1 : 0;
            for (int side = -extent; side <= extent; ++side) {
                SCOPED_TRACE("eye side=" + std::to_string(side));
                camera.m_position = eyes[plane];
                float& coordinate = plane < 2 ? camera.m_position.x : plane < 4 ? camera.m_position.z : camera.m_position.y;
                if (side) {
                    coordinate = std::nextafter(coordinate, side < 0 ? -POSITIVE_INFINITY : POSITIVE_INFINITY);
                }
                camera.LookAt(center);
                // Every eye stays inside the continuous tile footprint and above its near-plane surface, so no outside-camera column clipping is needed.
                const auto hidden = camera.m_position + (center - camera.m_position) * 3.0f;
                for (size_t jitter = 0; jitter < JITTERS.size(); ++jitter) {
                    SCOPED_TRACE("jitter=" + std::to_string(jitter));
                    context.taaJitterNdcX = JITTERS[jitter].x;
                    context.taaJitterNdcY = JITTERS[jitter].y;
                    context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
                    context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
                    renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context);
                    ASSERT_TRUE(renderer::IsViewOcclusionCurrent(renderer::ViewVisibility{context}));
                    reference->Reset(camera, context.taaJitterNdcX, context.taaJitterNdcY);
                    // The independent reference submits all six fixed box faces and deliberately performs no facing optimization.
                    for (const auto& face : BOX_FACES)
                        reference->RasterQuad(vertices[face[0]], vertices[face[1]], vertices[face[2]], vertices[face[3]]);
                    ASSERT_FALSE(reference->TestAndRaster(hidden, 0.01f));
                    EXPECT_FALSE(actual->TestAndRaster(hidden, 0.01f));
                    actual->CopyGpuRows(actualRows);
                    reference->CopyGpuRows(referenceRows);
                    // Compare the GPU payload bitwise so even one altered depth cell fails the reference contract.
                    const auto mismatch = std::mismatch(actualRows.begin() + 9, actualRows.end(), referenceRows.begin() + 9,
                        [](const math::Vector4& current, const math::Vector4& expected) {
                            return std::memcmp(&current, &expected, sizeof(current)) == 0;
                        });
                    EXPECT_EQ(mismatch.first, actualRows.end()) << "GPU depth row=" << std::distance(actualRows.begin(), mismatch.first);
                }
            }
        }
    }
}

/// @brief Overlapping height field columns preserve the six face depth reference.
TEST_F(WaterFarRenderPassTest, OverlappingHeightFieldColumnsPreserveTheSixFaceDepthReference)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    auto& terrainRasterRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::TerrainRasterResources>(resources);
    terrainRasterRes.terrainShader = resources.Shaders().Load("Assets/Shaders/Terrain/Terrain.hlsl");
    ASSERT_TRUE(terrainRasterRes.terrainShader);
    renderer::RenderSettings settings;
    renderer::Camera camera;
    camera.m_fovY = 60;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    auto actual = std::make_unique<renderer::OcclusionCuller>();
    auto reference = std::make_unique<renderer::OcclusionCuller>();
    std::vector<math::Vector4> actualRows(renderer::OcclusionCuller::kGpuRows);
    std::vector<math::Vector4> referenceRows(renderer::OcclusionCuller::kGpuRows);
    constexpr std::array<std::array<int,4>,6> BOX_FACES{{
        {0,3,2,1}, {4,5,6,7}, {0,4,7,3}, {1,2,6,5}, {0,1,5,4}, {3,7,6,2}}};
    const std::array<renderer::TerrainOcclusionColumn,3> columns{{
        {{1,4,7,6},4}, {{3.5f,6.5f,4.5f,7.5f},3}, {{5,6.25f,6,7.75f},3.5f}}};
    constexpr std::array<math::Vector2,3> JITTERS{{{0,0}, {0.5f/128,-0.25f/128}, {-0.25f/128,0.5f/128}}};
    for (float offset : {0.0f, 4096.0f}) {
        SCOPED_TRACE("world offset=" + std::to_string(offset));
        const auto makeTile = [&](bool mountain) {
            renderer::RenderTerrainInput terrain;
            auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
            std::vector<renderer::Vertex> vertices;
            for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
                const float height = mountain ? float(z * 2) : 0;
                geometry->heights.push_back(height);
                renderer::Vertex vertex;
                vertex.position = {float(x * 2),height,float(z * 2)};
                vertices.push_back(vertex);
            }
            for (uint16_t z = 0; z < 4; ++z) for (uint16_t x = 0; x < 4; ++x) {
                const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
                geometry->indices[0].insert(geometry->indices[0].end(),{a,b,c,c,b,d});
            }
            geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
            if (mountain) {
                geometry->columns.assign(columns.begin(), columns.end());
            } else {
                geometry->columns.push_back({{0, 0, 8, 8}, 0});
            }
            renderer::RenderTerrainPatch patch;
            patch.gpuPatch = {0, 0, 5, 5, 5, 5, 2, 0};
            patch.aabbMax = {8, mountain ? 8.0f : 0.0f, 8};
            patch.occlusion = geometry;
            patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(),vertices.size() * sizeof(renderer::Vertex),sizeof(renderer::Vertex));
            for (size_t lod = 0; lod < 3; ++lod) {
                const std::vector<uint32_t> indices(geometry->indices[lod].begin(),geometry->indices[lod].end());
                patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(),uint32_t(indices.size()));
                patch.indexCountLOD[lod] = uint32_t(indices.size());
            }
            terrain.chunkWorldSize = 8;
            terrain.constants.worldMatrix = math::Matrix4::Identity();
            terrain.constants.worldMatrix.m[0][3] = offset - 4;
            terrain.constants.worldMatrix.m[2][3] = offset + (mountain ? 0.0f : -8.0f);
            terrain.patches.push_back(patch);
            return terrain;
        };
        auto snapshot = std::make_shared<renderer::RenderInputs>();
        snapshot->EditView().terrains = {makeTile(false),makeTile(true)};
        renderer::RenderViewInputs context{{},{backend,resources,camera,settings,{},UINT32_MAX}};
        context.renderInputs = snapshot;
        context.occlusionCuller = actual.get();
        context.occlusionCullingEnabled = true;
        context.frustumCullingEnabled = false;
        context.width = context.height = 128;
        // Four columns fit in one unsplit BVH leaf; both rear columns stay below the sloped surface and behind the first column.
        for (float eyeShift : {-0.25f,0.0f,0.25f}) {
            SCOPED_TRACE("eye shift=" + std::to_string(eyeShift));
            camera.m_position = {offset + eyeShift,2 + eyeShift,offset - 4};
            camera.LookAt({offset,2,offset + 5});
            for (const auto jitter : JITTERS) {
                SCOPED_TRACE("jitter=" + std::to_string(jitter.x) + "," + std::to_string(jitter.y));
                context.taaJitterNdcX = jitter.x;
                context.taaJitterNdcY = jitter.y;
                context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
                context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
                renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context);
                ASSERT_TRUE(renderer::IsViewOcclusionCurrent(renderer::ViewVisibility{context}));
                reference->Reset(camera,jitter.x,jitter.y);
                for (size_t column = 0; column < columns.size(); ++column) {
                    SCOPED_TRACE("column=" + std::to_string(column));
                    const auto& item = columns[column];
                    const math::Vector3 low{item.rectangle.x + offset - 4,0,item.rectangle.y + offset};
                    const math::Vector3 high{item.rectangle.z + offset - 4,item.minimumHeight - 0.01f,item.rectangle.w + offset};
                    if (column != 0) {
                        ASSERT_FALSE(reference->TestAabb(low, high));
                    }
                    const std::array<math::Vector3,8> vertices{{{low.x,low.y,low.z}, {high.x,low.y,low.z},
                        {high.x,high.y,low.z}, {low.x,high.y,low.z}, {low.x,low.y,high.z},
                        {high.x,low.y,high.z}, {high.x,high.y,high.z}, {low.x,high.y,high.z}}};
                    // The reference always submits all faces, including boxes whose visibility query already rejects them.
                    for (const auto& face : BOX_FACES)
                        reference->RasterQuad(vertices[face[0]],vertices[face[1]],vertices[face[2]],vertices[face[3]]);
                }
                ASSERT_FALSE(reference->TestAndRaster({offset,2,offset + 20},0.05f));
                EXPECT_FALSE(actual->TestAndRaster({offset,2,offset + 20},0.05f));
                EXPECT_TRUE(actual->TestAndRaster({offset,12,offset + 20},0.05f));
                actual->CopyGpuRows(actualRows);
                reference->CopyGpuRows(referenceRows);
                const auto mismatch = std::mismatch(actualRows.begin() + 9,actualRows.end(),referenceRows.begin() + 9,
                    [](const math::Vector4& current,const math::Vector4& expected) {
                        return std::memcmp(&current,&expected,sizeof(current)) == 0;
                    });
                EXPECT_EQ(mismatch.first,actualRows.end()) << "GPU depth row=" << std::distance(actualRows.begin(),mismatch.first);
            }
        }
    }
}

/// @brief Height field cache rejects internal chunk cracks and recovers after repair.
TEST_F(WaterFarRenderPassTest, HeightFieldCacheRejectsInternalChunkCracksAndRecoversAfterRepair)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    auto snapshot = std::make_shared<renderer::RenderInputs>();
    renderer::RenderTerrainInput terrain;
    terrain.constants.worldMatrix = math::Matrix4::Identity();
    terrain.chunkWorldSize = 100;
    std::array<std::shared_ptr<renderer::TerrainOcclusionGeometry>, 2> geometries;
    std::array<std::vector<renderer::Vertex>, 2> vertices;
    for (uint32_t chunk = 0; chunk < 2; ++chunk) {
        auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
        for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
            const float height = chunk && x > 0 && z > 0 && z < 4 ? 8.0f : 0.0f;
            geometry->heights.push_back(height);
            renderer::Vertex vertex;
            vertex.position = {float(chunk * 4 + x), height, float(z)};
            vertices[chunk].push_back(vertex);
        }
        for (uint16_t z = 0; z < 4; ++z) for (uint16_t x = 0; x < 4; ++x) {
            const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
            geometry->indices[0].insert(geometry->indices[0].end(), {a,b,c,c,b,d});
        }
        geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
        geometry->columns.push_back(chunk
            ? renderer::TerrainOcclusionColumn{{5,1,8,3},8}
            : renderer::TerrainOcclusionColumn{{0,0,4,4},0});
        renderer::RenderTerrainPatch patch;
        patch.gpuPatch = {chunk * 4,0,5,5,9,5,1,0};
        patch.aabbMin = {float(chunk * 4),0,0};
        patch.aabbMax = {float(chunk * 4 + 4),chunk ? 8.0f : 0.0f,4};
        patch.vertexBuffer = resources.Buffers().CreateVertex(vertices[chunk].data(), vertices[chunk].size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
        for (size_t lod = 0; lod < 3; ++lod) {
            const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
            patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
            patch.indexCountLOD[lod] = uint32_t(indices.size());
        }
        patch.occlusion = geometry;
        geometries[chunk] = geometry;
        terrain.patches.push_back(patch);
    }
    snapshot->EditView().terrains.push_back(std::move(terrain));
    renderer::Camera camera;
    camera.m_position = {2, 4, 2};
    camera.LookAt({12, 4, 2});
    camera.m_near = 0.1f;
    camera.m_far = 100;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    renderer::OcclusionCuller culler;
    context.renderInputs = snapshot;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    const auto visible = [&] {
        culler.Reset(camera);
        renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
        return culler.TestAndRaster({12,4,2}, 0.01f);
    };
    ASSERT_FALSE(visible());
    EXPECT_FALSE(visible());

    // Both outer endpoints stay identical; only the shared chunk edge's inner samples jump above the horizontal sightline.
    auto cracked = std::make_shared<renderer::TerrainOcclusionGeometry>(*geometries[1]);
    auto changedVertices = vertices[1];
    for (uint32_t z = 1; z < 4; ++z) {
        cracked->heights[z * 5] = 8;
        changedVertices[z * 5].position.y = 8;
    }
    auto& rightPatch = snapshot->EditView().terrains[0].patches[1];
    rightPatch.occlusion = cracked;
    resources.Update(rightPatch.vertexBuffer, changedVertices.data(), changedVertices.size() * sizeof(renderer::Vertex));
    EXPECT_TRUE(visible());
    EXPECT_TRUE(visible());
    rightPatch.occlusion = geometries[1];
    resources.Update(rightPatch.vertexBuffer, vertices[1].data(), vertices[1].size() * sizeof(renderer::Vertex));
    EXPECT_FALSE(visible());
}

/// @brief Height field columns respect selected LOD draw counts and topology.
TEST_F(WaterFarRenderPassTest, HeightFieldColumnsRespectSelectedLodDrawCountsAndTopology)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    const auto makeTile = [&](bool mountain) {
        renderer::RenderTerrainInput terrain;
        auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
        std::vector<renderer::Vertex> vertices;
        for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
            const float height = mountain ? float(z * 2) : 0;
            geometry->heights.push_back(height);
            renderer::Vertex vertex;
            vertex.position = {float(x * 2), height, float(z * 2)};
            vertices.push_back(vertex);
        }
        for (uint16_t z = 0; z < 4; ++z) for (uint16_t x = 0; x < 4; ++x) {
            const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
            geometry->indices[0].insert(geometry->indices[0].end(), {a,b,c,c,b,d});
        }
        geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
        geometry->columns.push_back({{0, mountain ? 4.0f : 0.0f, 8, 8}, mountain ? 4.0f : 0.0f});
        renderer::RenderTerrainPatch patch;
        patch.gpuPatch = {0,0,5,5,5,5,2,0};
        patch.aabbMax = {8, mountain ? 8.0f : 0.0f, 8};
        patch.occlusion = geometry;
        patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
        for (size_t lod = 0; lod < 3; ++lod) {
            const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
            patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
            patch.indexCountLOD[lod] = uint32_t(indices.size());
        }
        terrain.chunkWorldSize = 8;
        terrain.constants.worldMatrix = math::Matrix4::Identity();
        terrain.constants.worldMatrix.m[0][3] = -4;
        terrain.constants.worldMatrix.m[2][3] = mountain ? 0.0f : -8.0f;
        terrain.patches.push_back(patch);
        return std::pair{terrain, geometry};
    };
    auto foreground = makeTile(false), mountain = makeTile(true);
    const auto originalIndices = mountain.second->indices[2];
    mountain.second->indices[2].clear();
    mountain.first.patches[0].indexCountLOD[2] = 0;
    auto snapshot = std::make_shared<renderer::RenderInputs>();
    snapshot->EditView().terrains = {foreground.first, mountain.first};
    renderer::Camera camera;
    camera.m_position = {0, 2, -4};
    camera.LookAt({0, 2, 10});
    camera.m_far = 100;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    renderer::OcclusionCuller culler;
    context.renderInputs = snapshot;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    const auto visible = [&] {
        culler.Reset(camera);
        renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
        return culler.TestAndRaster({-1,3,20}, 0.05f);
    };
    ASSERT_FALSE(visible());
    // Changing only the LOD threshold must not reuse a proof for a level whose actual draw count is zero.
    snapshot->EditView().terrains[1].chunkWorldSize = 1;
    EXPECT_TRUE(visible());
    mountain.second->indices[2] = originalIndices;
    snapshot->EditView().terrains[1].patches[0].indexCountLOD[2] = uint32_t(originalIndices.size());
    ASSERT_FALSE(visible());
    const auto publish = [&](const std::shared_ptr<renderer::TerrainOcclusionGeometry>& geometry) {
        auto& patch = snapshot->EditView().terrains[1].patches[0];
        patch.occlusion = geometry;
        std::vector<renderer::Vertex> vertices;
        for (uint32_t z = 0; z < 5; ++z) for (uint32_t x = 0; x < 5; ++x) {
            renderer::Vertex vertex;
            vertex.position = {float(x * 2), geometry->heights[z * 5 + x], float(z * 2)};
            vertices.push_back(vertex);
        }
        patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
        const std::vector<uint32_t> indices(geometry->indices[2].begin(), geometry->indices[2].end());
        patch.indexBufferLOD[2] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
        patch.indexCountLOD[2] = uint32_t(indices.size());
    };
    auto duplicate = std::make_shared<renderer::TerrainOcclusionGeometry>(*mountain.second);
    std::copy(originalIndices.begin(), originalIndices.begin() + 6, duplicate->indices[2].begin() + 30);
    publish(duplicate);
    EXPECT_TRUE(visible());
    auto nonfinite = std::make_shared<renderer::TerrainOcclusionGeometry>(*mountain.second);
    nonfinite->heights[7] = std::numeric_limits<float>::quiet_NaN();
    publish(nonfinite);
    EXPECT_TRUE(visible());
    publish(mountain.second);
    EXPECT_FALSE(visible());
    auto& terrain = snapshot->EditView().terrains[1];
    auto& patch = terrain.patches[0];
    terrain.chunkWorldSize = 8;
    ASSERT_FALSE(visible());
    // Keep the stale handle and CPU geometry unchanged so only a view-selected live-resource check can reject the expired LOD.
    const auto retiredLod = patch.indexBufferLOD[2];
    resources.Release(retiredLod);
    EXPECT_EQ(patch.indexBufferLOD[2],retiredLod);
    EXPECT_FALSE(visible());
    terrain.chunkWorldSize = 1;
    EXPECT_TRUE(visible());
    terrain.chunkWorldSize = 8;
    EXPECT_FALSE(visible());
    const std::vector<uint32_t> replacementIndices(originalIndices.begin(),originalIndices.end());
    patch.indexBufferLOD[2] = resources.Buffers().CreateIndex(replacementIndices.data(),uint32_t(replacementIndices.size()));
    ASSERT_TRUE(patch.indexBufferLOD[2]);
    EXPECT_EQ(patch.indexBufferLOD[2].id,retiredLod.id);
    EXPECT_NE(patch.indexBufferLOD[2].gen,retiredLod.gen);
    terrain.chunkWorldSize = 1;
    EXPECT_FALSE(visible());
}

/// @brief Orthographic parallel rays do not use perspective height field columns.
TEST_F(WaterFarRenderPassTest, OrthographicParallelRaysDoNotUsePerspectiveHeightFieldColumns)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    auto snapshot = std::make_shared<renderer::RenderInputs>();
    renderer::RenderTerrainInput terrain;
    terrain.constants.worldMatrix = math::Matrix4::Identity();
    terrain.chunkWorldSize = 100;
    auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
    std::vector<renderer::Vertex> vertices;
    constexpr uint32_t COLUMNS = 5, ROWS = 49;
    for (uint32_t z = 0; z < ROWS; ++z) {
        const float height = z <= 36 ? 1.0f : std::max(0.0f, 1.0f - float(z - 36) * 0.25f);
        for (uint32_t x = 0; x < COLUMNS; ++x) {
            geometry->heights.push_back(height);
            renderer::Vertex vertex;
            vertex.position = {float(x), height, float(z)};
            vertices.push_back(vertex);
        }
    }
    for (uint16_t z = 0; z + 1 < ROWS; ++z) for (uint16_t x = 0; x + 1 < COLUMNS; ++x) {
        const auto a = static_cast<uint16_t>(uint32_t(z) * COLUMNS + x);
        const auto b = static_cast<uint16_t>(a + COLUMNS), c = static_cast<uint16_t>(a + 1), d = static_cast<uint16_t>(b + 1);
        geometry->indices[0].insert(geometry->indices[0].end(), {a,b,c,c,b,d});
    }
    geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
    geometry->columns.push_back({{0,12,4,36},1});
    renderer::RenderTerrainPatch patch;
    patch.gpuPatch = {0,0,COLUMNS,ROWS,COLUMNS,ROWS,1,0};
    patch.aabbMin = {};
    patch.aabbMax = {4, 1, 48};
    patch.occlusion = geometry;
    patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
    for (size_t lod = 0; lod < 3; ++lod) {
        const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
        patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
        patch.indexCountLOD[lod] = uint32_t(indices.size());
    }
    terrain.patches.push_back(patch);
    snapshot->EditView().terrains.push_back(std::move(terrain));
    renderer::Camera camera;
    camera.m_position = {2, 2, -16};
    camera.LookAt({2, 1.75f, -6});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 1.6f;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    const math::Vector3 visible{2,0.5f,16};
    const auto clip = camera.GetViewProjection() * math::Vector4{visible,1};
    ASSERT_GT(clip.x / clip.w, -1.0f);
    ASSERT_LT(clip.x / clip.w, 1.0f);
    ASSERT_GT(clip.y / clip.w, -1.0f);
    ASSERT_LT(clip.y / clip.w, 1.0f);
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    renderer::OcclusionCuller culler;
    context.renderInputs = snapshot;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;

    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});

    // This parallel ray enters the terrain at (2,0.9,0), below the plateau; it crosses no front-facing terrain before the target.
    EXPECT_TRUE(culler.TestAndRaster(visible, 0.01f));
}

/// @brief Terrain occlusion bridges internal tessellation but preserves a real hole.
TEST_F(WaterFarRenderPassTest, TerrainOcclusionBridgesInternalTessellationButPreservesARealHole)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0, 2, -10};
    camera.LookAt({0, 2, 10});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 20;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    renderer::RenderSettings settings;
    auto scene = std::make_shared<renderer::RenderInputs>();
    auto geometry = std::make_shared<renderer::TerrainOcclusionGeometry>();
    for (uint32_t z = 0; z < 5; ++z)
        for (uint32_t x = 0; x < 5; ++x) geometry->heights.push_back(float(z * 2));
    for (uint16_t z = 0; z < 4; ++z) {
        for (uint16_t x = 0; x < 4; ++x) {
            const uint16_t a = z * 5 + x, b = a + 5, c = a + 1, d = b + 1;
            geometry->indices[0].insert(geometry->indices[0].end(), {a,b,c,c,b,d});
        }
    }
    geometry->indices[1] = geometry->indices[2] = geometry->indices[0];
    renderer::RenderTerrainPatch patch;
    patch.gpuPatch = {0, 0, 5, 5, 5, 5, 2, 0};
    patch.aabbMin = {};
    patch.aabbMax = {8, 8, 8};
    patch.occlusion = geometry;
    patch.indexCountLOD.fill(uint32_t(geometry->indices[0].size()));
    std::vector<renderer::Vertex> vertices;
    for (uint32_t z = 0; z < 5; ++z) {
        for (uint32_t x = 0; x < 5; ++x) {
            renderer::Vertex vertex;
            vertex.position = {float(x * 2), geometry->heights[z * 5 + x], float(z * 2)};
            vertices.push_back(vertex);
        }
    }
    patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
    for (size_t lod = 0; lod < 3; ++lod) {
        const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
        patch.indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
    }
    renderer::RenderTerrainInput terrain;
    terrain.constants.worldMatrix = math::Matrix4::Identity();
    terrain.constants.worldMatrix.m[0][3] = -4;
    terrain.chunkWorldSize = 8;
    terrain.patches.push_back(patch);
    scene->EditView().terrains.push_back(terrain);
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.renderInputs = scene;
    renderer::OcclusionCuller culler;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_FALSE(culler.TestAndRaster({-1,3,40},0.05f));
    EXPECT_TRUE(culler.TestAndRaster({-1,12,40},0.05f));
    EXPECT_TRUE(culler.TestAndRaster({-1,3,-2},0.05f));
    const auto savedCamera = camera;
    const auto savedWorld = scene->EditView().terrains[0].constants.worldMatrix;
    camera.m_projection = renderer::ProjectionMode::Perspective;
    camera.m_position = {0, 2, 0};
    camera.LookAt({0, 2, 10});
    camera.m_far = 16000;
    auto& world = scene->EditView().terrains[0].constants.worldMatrix;
    world.m[0][0] = world.m[1][1] = world.m[2][2] = 128;
    world.m[0][3] = -512;
    world.m[2][3] = 3000;
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_FALSE(culler.TestAndRaster({0,450,6000},3));
    EXPECT_TRUE(culler.TestAndRaster({0,2000,6000},3));
    camera = savedCamera;
    world = savedWorld;
    for (size_t lod = 0; lod < terrain.LODCount(); ++lod) {
        auto& indices = geometry->indices[lod];
        indices.erase(indices.begin() + 30, indices.begin() + 36);
    }
    scene->EditView().terrains[0].patches[0].indexCountLOD.fill(uint32_t(geometry->indices[0].size()));
    for (size_t lod = 0; lod < 3; ++lod) {
        const std::vector<uint32_t> indices(geometry->indices[lod].begin(), geometry->indices[lod].end());
        scene->EditView().terrains[0].patches[0].indexBufferLOD[lod] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
    }
    culler.Reset(camera);
    renderer::RasterTerrainOccluders(renderer::ViewVisibility{context});
    EXPECT_TRUE(culler.TestAndRaster({-1,3,40},0.05f));
}

/// @brief River handoff uses the ocean only when its view draws it.
TEST_F(WaterFarRenderPassTest, RiverHandoffUsesTheOceanOnlyWhenItsViewDrawsIt)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    const std::array<renderer::WaterVertex, 4> vertices{};
    const std::array<uint32_t, 6> indices{0, 2, 1, 1, 2, 3};
    renderer::RenderWaterPatch patch;
    patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
    patch.indexBuffer = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    patch.indexCount = static_cast<uint32_t>(indices.size());
    patch.aabbMin = {-2.0f, 0.0f, 2.0f};
    patch.aabbMax = {2.0f, 0.0f, 6.0f};
    backend.watchedVertices = patch.vertexBuffer;
    renderer::RenderWaterInput river;
    river.aabbMin = patch.aabbMin;
    river.aabbMax = patch.aabbMax;
    river.constants.worldMatrix = math::Matrix4::Identity();
    river.constants.normalParams = {4.0f, 4.0f, 1.0f, 1.0f};
    river.constants.riverHorizonCaps[0] = {0.0f, 4.0f, 12.0f, 0.0f};
    river.patches.push_back(patch);
    auto sea = river;
    sea.layer = 1;
    sea.farOceanEnabled = true;
    sea.constants.riverHorizonCaps[0] = {};
    sea.constants.normalParams.x = 8.0f;
    auto scene = std::make_shared<renderer::RenderInputs>();
    scene->EditView().water = {river, sea};
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    context.frustumCullingEnabled = false;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    pass.Execute(passResources, context, outputs);
    ASSERT_EQ(backend.draws.size(), 2u);
    EXPECT_FLOAT_EQ(backend.draws[0].normalParams.x, 8.0f);
    EXPECT_FLOAT_EQ(backend.draws[1].riverHorizonCaps[0].z, 12.0f);

    context.cullingMask = 1;
    backend.draws.clear();
    pass.Execute(passResources, context, outputs);
    ASSERT_EQ(backend.draws.size(), 1u);
    EXPECT_FLOAT_EQ(backend.draws[0].riverHorizonCaps[0].z, 0.0f);
    EXPECT_FLOAT_EQ(scene->EditView().water[0].constants.riverHorizonCaps[0].z, 12.0f);
}

/// @brief Occluded river patches skip submission and keep displaced waves and a reset view.
TEST_F(WaterFarRenderPassTest, OccludedRiverPatchesSkipSubmissionAndKeepDisplacedWavesAndAResetView)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0, 1, 0};
    camera.LookAt({0, 1, 10});
    camera.m_near = 0.1f;
    camera.m_far = 100;
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    auto scene = std::make_shared<renderer::RenderInputs>();
    renderer::RenderWaterInput water;
    water.aabbMin = {-1, 0, 10};
    water.aabbMax = {1, 0, 12};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.constants.normalParams = {2, 2, 1, 1};
    water.constants.surfaceParams = {0.85f, 0.5f, 0.02f, 5};
    const std::array<renderer::WaterVertex, 4> vertices{};
    const std::array<uint32_t, 6> indices{0, 2, 1, 1, 2, 3};
    renderer::RenderWaterPatch patch;
    patch.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
    patch.indexBuffer = resources.Buffers().CreateIndex(indices.data(), 6);
    patch.indexCount = 6;
    patch.aabbMin = water.aabbMin;
    patch.aabbMax = water.aabbMax;
    backend.watchedVertices = patch.vertexBuffer;
    water.patches.push_back(patch);
    scene->EditView().water.push_back(water);
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    context.frustumCullingEnabled = false;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    pass.Execute(passResources, context, outputs);
    ASSERT_FALSE(backend.draws.empty());
    renderer::OcclusionCuller culler;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
    context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
    renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context);
    culler.RasterQuad({-10, -10, 2}, {-10, 10, 2}, {10, 10, 2}, {10, -10, 2});
    backend.draws.clear();
    pass.Execute(passResources, context, outputs);
    EXPECT_TRUE(backend.draws.empty());
    EXPECT_EQ(outputs.stats.occlusionCulled, 1);
    scene->EditView().water.front().margin.vertical = 20;
    pass.Execute(passResources, context, outputs);
    EXPECT_FALSE(backend.draws.empty());
    scene->EditView().water.front().margin = {};
    backend.draws.clear();
    culler.Reset(camera);
    pass.Execute(passResources, context, outputs);
    EXPECT_FALSE(backend.draws.empty());
}

/// @brief Adaptive ocean and horizon patches use occlusion and reappear for the next view.
TEST_F(WaterFarRenderPassTest, AdaptiveOceanAndHorizonPatchesUseOcclusionAndReappearForTheNextView)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0, 1, 0};
    camera.LookAt({0, 1, 10});
    camera.m_near = 0.1f;
    camera.m_far = 100;
    renderer::RenderSettings settings;
    settings.geometry.drawMode = renderer::GeometryDrawMode::CPU;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    auto scene = std::make_shared<renderer::RenderInputs>();
    renderer::RenderWaterInput water;
    water.aabbMin = {-1, 0, 10};
    water.aabbMax = {1, 0, 12};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.constants.normalParams = {2, 2, 1, 1};
    water.constants.surfaceParams = {0.85f, 0.5f, 0.02f, 5};
    water.adaptivePatchLod = true;
    water.patchLod.cellsPerPatch = 4;
    water.patchLod.maxDepth = 4;
    water.patchLod.maxPatches = 64;
    const std::array<renderer::WaterVertex,25> vertices{};
    water.patchVertexBuffer = resources.Buffers().CreateVertex(vertices.data(),sizeof(vertices),sizeof(renderer::WaterVertex));
    backend.watchedVertices = water.patchVertexBuffer;
    for (uint32_t mask = 0; mask < water.patchIndexBuffers.size(); ++mask) {
        std::vector<uint32_t> indices;
        ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, mask, indices));
        water.patchIndexBuffers[mask] = resources.Buffers().CreateIndex(indices.data(), uint32_t(indices.size()));
        water.patchIndexCounts[mask] = uint32_t(indices.size());
    }
    scene->EditView().water.push_back(water);
    renderer::RenderViewInputs context{{},{backend,resources,camera,settings,{},UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    context.frustumCullingEnabled = false;
    const auto hdr = resources.RenderTargets().Create(64,64,renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry,builder.Accesses(),pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    renderer::OcclusionCuller culler;
    context.occlusionCuller = &culler;
    for (bool farOcean : {false,true}) {
        SCOPED_TRACE(farOcean);
        scene->EditView().water.front().farOceanEnabled = farOcean;
        context.occlusionCullingEnabled = false;
        backend.draws.clear();
        backend.drawSnapshots.clear();
        pass.Execute(passResources,context, outputs);
        const auto candidates = outputs.stats.totalObjects;
        ASSERT_GT(candidates,0);
        if (farOcean) {
            ASSERT_TRUE(std::any_of(backend.draws.begin(), backend.draws.end(), [](const auto& cb) { return cb.farOceanParams.y > 0.5f; }));
        }
        context.occlusionCullingEnabled = true;
        context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
        context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
        renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context);
        culler.RasterQuad({-10000,-10000,2},{-10000,10000,2},{10000,10000,2},{10000,-10000,2});
        outputs.stats.totalObjects = outputs.stats.occlusionCulled = 0;
        backend.draws.clear();
        pass.Execute(passResources, context, outputs);
        EXPECT_GT(outputs.stats.occlusionCulled, 0);
        if (!farOcean) {
            EXPECT_TRUE(backend.draws.empty());
        }
        culler.Reset(camera);
        outputs.stats.totalObjects = outputs.stats.occlusionCulled = 0;
        pass.Execute(passResources,context, outputs);
        EXPECT_EQ(outputs.stats.occlusionCulled,0);
        EXPECT_EQ(outputs.stats.totalObjects,candidates);
        outputs.stats.totalObjects = 0;
    }
}

/// @brief GPU candidates outside the CPU view do not increase occlusion statistics.
TEST_F(WaterFarRenderPassTest, GpuCandidatesOutsideTheCpuViewDoNotIncreaseOcclusionStatistics)
{
    FarPassRenderer backend;
    backend.supportsIndirect = true;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0, 1, 0};
    camera.LookAt({0, 1, 10});
    camera.m_near = 0.1f;
    camera.m_far = 10;
    renderer::RenderSettings settings;
    settings.geometry.drawMode = renderer::GeometryDrawMode::GPU_INDIRECT;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    auto scene=std::make_shared<renderer::RenderInputs>();
    renderer::RenderWaterInput water;
    water.aabbMin = {-1, 0, 20};
    water.aabbMax = {1, 0, 22};
    water.constants.worldMatrix=math::Matrix4::Identity();
    water.constants.normalParams = {2, 2, 1, 1};
    water.constants.surfaceParams = {0.85f, 0.5f, 0.02f, 5};
    water.adaptivePatchLod=true;
    water.patchLod.cellsPerPatch = 4;
    water.patchLod.maxDepth = 0;
    water.patchLod.maxPatches = 1;
    std::array<renderer::WaterVertex,25> vertices{};
    water.patchVertexBuffer=resources.Buffers().CreateVertex(vertices.data(),sizeof(vertices),sizeof(renderer::WaterVertex));
    backend.watchedVertices=water.patchVertexBuffer;
    std::vector<uint32_t> indices;
    ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, 0, indices));
    water.patchIndexBuffers[0]=resources.Buffers().CreateIndex(indices.data(),static_cast<uint32_t>(indices.size()));
    water.patchIndexCounts[0]=static_cast<uint32_t>(indices.size());
    scene->EditView().water.push_back(water);
    renderer::RenderViewInputs context{{},{backend,resources,camera,settings,{},~0u}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    const auto hdr=resources.RenderTargets().Create(64,64,renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::OcclusionCuller culler;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
    context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
    renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context);
    culler.RasterQuad({-10,-10,2},{-10,10,2},{10,10,2},{10,-10,2});
    ASSERT_FALSE(culler.TestAabb(water.aabbMin,water.aabbMax));
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry,builder.Accesses(),pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources=&passResources;
    pass.Execute(passResources,context, outputs);
    EXPECT_TRUE(backend.draws.empty());
    EXPECT_EQ(outputs.stats.totalObjects,0);
    EXPECT_EQ(outputs.stats.frustumCulled,0);
    EXPECT_EQ(outputs.stats.occlusionCulled,0);
}

/// @brief Rejected water cull draw keeps the original draw and following group constants.
TEST_F(WaterFarRenderPassTest, RejectedWaterCullDrawKeepsTheOriginalDrawAndFollowingGroupConstants)
{
    FarPassRenderer backend;
    backend.supportsIndirect = backend.supportsWritableBuffers = true;
    backend.failDispatchIndex = 0;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0, 5, -5};
    camera.LookAt({0, 0, 5});
    camera.m_far = 100;
    renderer::RenderSettings settings;
    settings.geometry.drawMode = renderer::GeometryDrawMode::GPU_INDIRECT;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    auto scene = std::make_shared<renderer::RenderInputs>();
    renderer::RenderWaterInput water;
    water.aabbMin = {-1, 0, 4};
    water.aabbMax = {1, 0, 6};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.constants.normalParams = {2, 2, 1, 1};
    water.constants.surfaceParams = {0.85f, 0.5f, 0.02f, 5};
    water.adaptivePatchLod = true;
    water.patchLod.cellsPerPatch = 4;
    water.patchLod.maxDepth = 0;
    water.patchLod.maxPatches = 1;
    std::array<renderer::WaterVertex, 25> vertices{};
    water.patchVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
    backend.watchedVertices = water.patchVertexBuffer;
    std::vector<uint32_t> indices;
    ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, 0, indices));
    water.patchIndexBuffers[0] = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    water.patchIndexCounts[0] = static_cast<uint32_t>(indices.size());
    for (float time : {1.0f, 2.0f}) {
        water.constants.timeParams.w = time;
        scene->EditView().water.push_back(water);
    }
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, ~0u}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    pass.Execute(passResources, context, outputs);

    ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
    EXPECT_FALSE(backend.dispatchSnapshots[0].recorded);
    EXPECT_TRUE(backend.dispatchSnapshots[1].recorded);
    ASSERT_EQ(backend.draws.size(), 2u);
    EXPECT_FLOAT_EQ(backend.draws[0].timeParams.w, 1.0f);
    EXPECT_FLOAT_EQ(backend.draws[1].timeParams.w, 2.0f);
    std::vector<renderer::DrawCall> waterDraws;
    for (const auto& draw : backend.submittedCalls)
        if (draw.vertexBuffer == water.patchVertexBuffer) {
            waterDraws.push_back(draw);
        }
    ASSERT_EQ(waterDraws.size(), 2u);
    EXPECT_FALSE(waterDraws[0].indirectArguments.IsValid());
    EXPECT_TRUE(waterDraws[1].indirectArguments.IsValid());
}

/// @brief Crest spray reads depth after every standard horizon surface.
TEST_F(WaterFarRenderPassTest, CrestSprayReadsDepthAfterEveryStandardHorizonSurface)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0.0f, 5.0f, -10.0f};
    camera.LookAt({0.0f, 0.0f, 0.0f});
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    renderer::RenderWaterInput water;
    water.aabbMin = {-50.0f, 0.0f, -50.0f};
    water.aabbMax = {50.0f, 0.0f, 50.0f};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.constants.normalParams = {100.0f, 100.0f, 1.0f, 1.0f};
    water.constants.opticalParams.x = 1.0f;
    water.constants.crestFoamParams = {0.5f, 0.15f, 1.0f, 1.2f};
    water.constants.reflectParams.w = 2.0f;
    water.constants.waveControls = {2.0f, 0.0f, 0.0f, 1.0f};
    water.constants.waveDir[0] = {1.0f, 0.0f, 0.6f, 1.0f};
    water.constants.waveDir[1] = {0.0f, 1.0f, 0.6f, 1.0f};
    water.constants.waveParams[0] = water.constants.waveParams[1] = {1.0f, 8.0f, 2.77f, 0.79f};
    water.adaptivePatchLod = water.farOceanEnabled = true;
    water.patchLod.cellsPerPatch = 4;
    water.patchLod.maxDepth = 0;
    water.patchLod.maxPatches = 1;
    const std::array<renderer::WaterVertex, 25> vertices{};
    water.patchVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
    backend.watchedVertices = water.patchVertexBuffer;
    std::vector<uint32_t> indices;
    ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, 0, indices));
    water.patchIndexBuffers[0] = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    water.patchIndexCounts[0] = static_cast<uint32_t>(indices.size());
    const uint8_t depthTexel[4]{};
    water.foam = resources.Textures().Create(depthTexel, 1, 1);

    auto scene = std::make_shared<renderer::RenderInputs>();
    scene->EditView().water = {water, water};
    scene->EditView().water[1].shader = resources.Shaders().Load("guid:c496f8e37c024b17aac1fce28730e300|Assets/Shaders/Water/Water.hlsl");
    ASSERT_TRUE(scene->EditView().water[1].shader.IsValid());
    ASSERT_NE(scene->EditView().water[1].shader, resources.Shaders().Load("Assets/Shaders/Water/Water.hlsl"));
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    context.frustumCullingEnabled = false;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;

    const auto isSpray = [](const FarPassDrawSnapshot& draw) {
        return draw.shaderPath.ends_with("/WaterCrestSpray.hlsl");
    };
    const auto render = [&] {
        backend.drawSnapshots.clear();
        backend.submittedCalls.clear();
        backend.draws.clear();
        pass.Execute(passResources, context, outputs);
        return std::count_if(backend.drawSnapshots.begin(), backend.drawSnapshots.end(), isSpray);
    };
    ASSERT_EQ(render(), 2);
    ASSERT_EQ(backend.draws.size(), 2u);
    ASSERT_EQ(backend.drawSnapshots.size(), backend.submittedCalls.size());
    for (size_t index = backend.drawSnapshots.size() - 2; index < backend.drawSnapshots.size(); ++index) {
        EXPECT_TRUE(isSpray(backend.drawSnapshots[index]));
        const auto& spray = backend.submittedCalls[index];
        EXPECT_FALSE(spray.vertexBuffer.IsValid());
        EXPECT_EQ(spray.vertexCount, 3u);
        EXPECT_EQ(spray.instanceCount, 21u * 21u);
        EXPECT_EQ(spray.textures[3], water.foam);
        const auto* state = resources.Get(spray.pipelineState);
        ASSERT_NE(state, nullptr);
        EXPECT_EQ(state->GetDesc().depth, renderer::DepthMode::DEPTH_READ);
        EXPECT_EQ(state->GetDesc().blend, renderer::BlendMode::ALPHA_BLEND);
    }

    const auto litMode = settings.plan.viewMode;
    settings.plan.viewMode = renderer::ViewMode::WireframeLit;
    EXPECT_EQ(render(), 0);
    settings.plan.viewMode = litMode;
    scene->EditView().water[0].constants.waveDir[1].w = 0.0f;
    EXPECT_EQ(render(), 1);
    scene->EditView().water[1].constants.crestFoamParams.z = 0.0f;
    EXPECT_EQ(render(), 0);
    scene->EditView().water[1].constants.crestFoamParams.z = 1.0f;
    scene->EditView().water[1].shader = resources.Shaders().Load("Assets/Shaders/Arbitrary/ProjectAppearance.hlsl");
    EXPECT_EQ(render(), 0);
    colorCopy.Release(resources);
    depthCopy.Release(resources);
}

/// @brief A visible far ocean is submitted when the finite water body is outside the view.
TEST_F(WaterFarRenderPassTest, AVisibleFarOceanIsSubmittedWhenTheFiniteWaterBodyIsOutsideTheView)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {0.0f, 5.0f, 300.0f};
    camera.m_near = 0.1f;
    camera.m_far = 1000.0f;
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    auto scene = std::make_shared<renderer::RenderInputs>();
    renderer::RenderWaterInput water;
    water.aabbMin = {-50.0f, 0.0f, -50.0f};
    water.aabbMax = {50.0f, 0.0f, 50.0f};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.constants.normalParams = {100.0f, 100.0f, 1.0f, 1.0f};
    water.constants.surfaceParams = {0.85f, 0.5f, 0.02f, 5.0f};
    water.adaptivePatchLod = true;
    water.patchLod.cellsPerPatch = 4;
    water.patchLod.maxDepth = 0;
    water.patchLod.maxPatches = 1;
    std::array<renderer::WaterVertex, 25> vertices{};
    for (uint32_t z = 0; z <= 4; ++z) {
        for (uint32_t x = 0; x <= 4; ++x) {
            const math::Vector2 uv{static_cast<float>(x) / 4.0f, static_cast<float>(z) / 4.0f};
            vertices[z * 5u + x] = {{uv.x, 0.0f, uv.y}, uv};
        }
    }
    water.patchVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::WaterVertex));
    backend.watchedVertices = water.patchVertexBuffer;
    std::vector<uint32_t> indices;
    ASSERT_TRUE(renderer::BuildSurfacePatchIndices(4, 0, indices));
    water.patchIndexBuffers[0] = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    water.patchIndexCounts[0] = static_cast<uint32_t>(indices.size());
    const std::filesystem::path shaderRoot = FBZZ_GRAPHICS_SHADER_ROOT;
    water.shader = resources.Shaders().Load((shaderRoot / "Water/Water.hlsl").generic_string());
    ASSERT_TRUE(water.shader.IsValid());
    scene->EditView().water.push_back(water);
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    pass.Execute(passResources, context, outputs);
    EXPECT_TRUE(backend.draws.empty());
    scene->EditView().water.front().farOceanEnabled = true;
    pass.Execute(passResources, context, outputs);
    ASSERT_FALSE(backend.draws.empty());
    for (const auto& draw : backend.draws) {
        EXPECT_FLOAT_EQ(draw.farOceanParams.x, 1.0f);
        EXPECT_FLOAT_EQ(draw.farOceanParams.y, 1.0f);
        EXPECT_GT(draw.horizonPatchDomain.y + draw.horizonPatchDomain.w, camera.m_position.z);
        EXPECT_GT(draw.horizonPatchDomain.z, water.aabbMax.x - water.aabbMin.x);
    }
    // Statistics include instances; shared source-path shaders may batch several patches into one draw.
    size_t farTriangles = 0;
    for (const auto& draw : backend.drawSnapshots)
        farTriangles += static_cast<size_t>(draw.indexCount) * draw.instanceCount / 3u;
    EXPECT_EQ(outputs.stats.triangleCount, farTriangles);
    // Four equal-LOD patches share one batch and each view retains its own instance buffer.
    scene->EditView().water.front().shader = {};
    scene->EditView().water.front().patchLod.maxDepth = 1;
    scene->EditView().water.front().patchLod.maxPatches = 4;
    context.frustumCullingEnabled = false;
    backend.draws.clear();
    backend.drawSnapshots.clear();
    outputs.stats.triangleCount = 0;
    pass.Execute(passResources, context, outputs);
    std::vector<renderer::ResourceHandle<renderer::StructuredBufferTag>> firstViewBuffers;
    size_t triangles = 0;
    for (const auto& draw : backend.drawSnapshots) {
        triangles += static_cast<size_t>(draw.indexCount) * draw.instanceCount / 3u;
        if (draw.instanceCount > 1u) {
            EXPECT_TRUE(draw.instanceBuffer.IsValid());
            firstViewBuffers.push_back(draw.instanceBuffer);
        }
    }
    ASSERT_FALSE(firstViewBuffers.empty());
    ASSERT_EQ(backend.draws.size(), 1u);
    EXPECT_FLOAT_EQ(backend.draws[0].farOceanParams.y, 1.0f);
    EXPECT_EQ(outputs.stats.triangleCount, triangles);
    backend.drawSnapshots.clear();
    pass.Execute(passResources, context, outputs);
    size_t secondViewBatches = 0;
    for (const auto& draw : backend.drawSnapshots) {
        if (!draw.instanceBuffer.IsValid()) {
            continue;
        }
        ++secondViewBatches;
        EXPECT_TRUE(std::none_of(firstViewBuffers.begin(), firstViewBuffers.end(),
            [&](const auto buffer) { return buffer == draw.instanceBuffer; }));
    }
    EXPECT_EQ(secondViewBatches, firstViewBuffers.size());
    // A project appearance retains its own shader/b2/texture in every mode; geometry eligibility comes from the host declaration.
    const auto projectShader = resources.Shaders().Load("Assets/Shaders/Arbitrary/ProjectAppearance.hlsl");
    ASSERT_TRUE(resources.Shaders().GetCapabilities(projectShader).SupportsWaterGeometry());
    const auto projectParameters = resources.Buffers().CreateConstant(128);
    const uint8_t white[] = {255, 255, 255, 255};
    const auto projectTexture = resources.Textures().Create(white, 1, 1);
    scene->EditView().water.front().shader = projectShader;
    scene->EditView().water.front().appearanceParameters = projectParameters;
    scene->EditView().water.front().appearanceTextures[0] = projectTexture;
    // An unsupported backend must retain the Horizon draw in indexed fallback mode.
    for (const auto mode : {renderer::GeometryDrawMode::CPU, renderer::GeometryDrawMode::GPU_INDIRECT, renderer::GeometryDrawMode::MESH_SHADER}) {
        settings.geometry.drawMode = mode;
        backend.draws.clear();
        backend.drawSnapshots.clear();
        outputs.stats.triangleCount = 0;
        pass.Execute(passResources, context, outputs);
        ASSERT_EQ(backend.draws.size(), 1u);
        size_t projectDraws = 0;
        for (const auto& draw : backend.drawSnapshots) {
            if (draw.indexCount == 0) {
                continue;
            }
            ++projectDraws;
            EXPECT_EQ(draw.shaderPath, "Assets/Shaders/Arbitrary/ProjectAppearance.hlsl");
            EXPECT_EQ(draw.appearance, projectParameters);
            EXPECT_EQ(draw.projectTexture, projectTexture);
            EXPECT_EQ(draw.meshGroupCountX, 0u);
        }
        EXPECT_EQ(projectDraws, 1u);
        EXPECT_FLOAT_EQ(backend.draws[0].farOceanParams.y, 1.0f);
        EXPECT_EQ(outputs.stats.triangleCount, triangles);
        for (const auto& draw : backend.drawSnapshots) {
            EXPECT_FALSE(draw.indirectArguments.IsValid());
            EXPECT_EQ(draw.meshGroupCountX, 0u);
        }
    }
    // Missing or incompatible declarations must never execute a different surface from the CPU query/selection geometry.
    for (const char* path : {"Assets/Shaders/Arbitrary/UnsharedWater.hlsl",
                            "Assets/Shaders/Arbitrary/WrongVertexWater.hlsl",
                            "Assets/Shaders/Arbitrary/WrongSurfaceWater.hlsl"}) {
        SCOPED_TRACE(path);
        const auto unsupported = resources.Shaders().Load(path);
        ASSERT_FALSE(resources.Shaders().GetCapabilities(unsupported).SupportsWaterGeometry());
        scene->EditView().water.front().shader = unsupported;
        backend.draws.clear();
        backend.drawSnapshots.clear();
        outputs.stats.triangleCount = 0;
        pass.Execute(passResources, context, outputs);
        ASSERT_EQ(backend.draws.size(), 1u);
        size_t fallbackDraws = 0;
        for (const auto& draw : backend.drawSnapshots) {
            if (draw.indexCount == 0) {
                continue;
            }
            ++fallbackDraws;
            EXPECT_NE(draw.shaderPath.find("Water/Water.hlsl"), std::string::npos);
            EXPECT_TRUE(draw.appearance.IsValid());
            EXPECT_NE(draw.appearance, projectParameters);
            EXPECT_FALSE(draw.projectTexture.IsValid());
            EXPECT_EQ(draw.meshGroupCountX, 0u);
        }
        EXPECT_EQ(fallbackDraws, 1u);
        EXPECT_EQ(outputs.stats.triangleCount, triangles);
    }
    colorCopy.Release(resources);
    depthCopy.Release(resources);
}

/// @brief Spline clusters reduce distant triangles and match the selection mask.
TEST_F(WaterFarRenderPassTest, SplineClustersReduceDistantTrianglesAndMatchTheSelectionMask)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    camera.m_position = {8.0f, 4.0f, -16.0f};
    camera.m_far = 20000.0f;
    renderer::RenderSettings settings;
    auto& outlineMask = renderer_test::AcquireEmptyOwner<renderer::OutlineMaskResources>(resources);
    renderer::RenderViewResources viewTargets;
    auto& colorCopy = viewTargets.waterSceneColorRT;
    auto& depthCopy = viewTargets.waterSceneDepthRT;
    outlineMask.selectionMaskPso = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
    auto scene = std::make_shared<renderer::RenderInputs>();
    auto& water = scene->EditView().water.emplace_back();
    water.selected = true;
    water.aabbMax = {16.0f, 0.0f, 16.0f};
    water.constants.worldMatrix = math::Matrix4::Identity();
    water.margin = {0.5f, 0.5f};
    water.shader = resources.Shaders().Load("Assets/Shaders/Arbitrary/ProjectAppearance.hlsl");
    ASSERT_TRUE(resources.Shaders().GetCapabilities(water.shader).SupportsWaterGeometry());

    constexpr uint32_t cells = 16;
    std::vector<renderer::WaterVertex> vertices;
    for (uint32_t z = 0; z <= cells; ++z)
        for (uint32_t x = 0; x <= cells; ++x)
            vertices.push_back({{static_cast<float>(x), 0.0f, static_cast<float>(z)}, {},
                {3.0f, 0.0f, 1.5f, 1.0f}});
    std::vector<uint32_t> indices;
    ASSERT_TRUE(renderer::BuildSurfacePatchIndices(cells, 0, indices));
    auto clusters = std::make_shared<std::vector<renderer::WaterSurfaceCluster>>();
    std::vector<uint32_t> clusterIndices;
    ASSERT_TRUE(renderer::BuildWaterSurfaceClusters(vertices, indices, {}, *clusters, clusterIndices));
    ASSERT_GT(clusters->back().error, 0.0f);
    const auto vb = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::WaterVertex),
        sizeof(renderer::WaterVertex));
    const auto ib = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    water.patches.push_back({vb, ib, static_cast<uint32_t>(indices.size()), {}, water.aabbMax});
    water.surfaceClusters = clusters;
    water.surfaceClusterIndices = resources.Buffers().CreateIndex(clusterIndices.data(),
        static_cast<uint32_t>(clusterIndices.size()));
    ASSERT_TRUE(water.surfaceClusterIndices.IsValid());

    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    renderer::RenderPassOutputs outputs;
    context.renderInputs = scene;
    context.width = context.height = 64;
    context.frustumCullingEnabled = false;
    context.selectionOutlineEnabled = true;
    const auto hdr = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
    context.resourceRegistry.BindTarget(renderer::resname::HDR, hdr);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, hdr);
    renderer::WaterRenderPass concretePass;
    renderer::IRenderPass& pass = concretePass;
    renderer::PassBuilder builder;
    pass.Setup(builder, context);
    renderer::PassResources passResources(context.resourceRegistry, builder.Accesses(), pass.Name(), context.outsideGraphBlackboard.get());
    context.passResources = &passResources;
    const auto colorRanges = [&] {
        backend.submittedCalls.clear();
        pass.Execute(passResources, context, outputs);
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (const auto& draw : backend.submittedCalls)
            if (draw.shader == water.shader) {
                ranges.emplace_back(draw.startIndex, draw.indexCount);
            }
        return ranges;
    };
    const std::vector<std::pair<uint32_t, uint32_t>> full{{0u, static_cast<uint32_t>(indices.size())}};
    EXPECT_EQ(colorRanges(), full);
    settings.geometry.drawMode = renderer::GeometryDrawMode::MESH_SHADER;
    EXPECT_EQ(colorRanges(), full);
    camera.m_position.z = -12000.0f;
    const auto distant = colorRanges();
    ASSERT_FALSE(distant.empty());
    size_t distantIndexCount = 0;
    for (const auto& range : distant) distantIndexCount += range.second;
    EXPECT_LT(distantIndexCount, indices.size());
    backend.submittedCalls.clear();
    renderer::WaterSelectionMaskSystem(renderer::GeometryDrawParts{renderer::PartReader{context}}, context, context.settings.ssr, outputs);
    std::vector<std::pair<uint32_t, uint32_t>> selection;
    for (const auto& draw : backend.submittedCalls)
        if (draw.indexBuffer == water.surfaceClusterIndices) {
            selection.emplace_back(draw.startIndex, draw.indexCount);
        }
    EXPECT_EQ(selection, distant);
    // スプラインに用意した LOD は通常のインデックス描画でも同じ範囲を選ぶ。
    settings.geometry.drawMode = renderer::GeometryDrawMode{};
    EXPECT_EQ(colorRanges(), distant);
    colorCopy.Release(resources);
    depthCopy.Release(resources);
}

/// @brief Composite は空の描画に依存せず、当該ビューの大気フォグ定数を束縛する。
TEST_F(WaterFarRenderPassTest, CompositeInitializesAtmosphereOnlyForAtmosphericFog)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
    auto& skyRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::SkyResources>(resources);
    postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
    skyRes.atmCB = resources.Buffers().CreateConstant(sizeof(renderer::AtmosphereCB));
    postProcessRes.compositeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/Composite.hlsl");
    context.width = context.height = 64;
    context.resourceRegistry.BindTarget(renderer::resname::HDR,
        resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1)));

    // 固定色の霧では、用意された定数バッファを更新せず、描画にも渡さない。
    settings.postProcess.fog.enabled = true;
    ExecuteUnderwaterComposite(resources, context);
    ASSERT_EQ(backend.submittedCalls.size(), 1u);
    EXPECT_FALSE(backend.submittedCalls.back().constantBuffers[renderer::cb::ATMOSPHERE].IsValid());
    EXPECT_FALSE(backend.constants.at(resources.Get(skyRes.atmCB))->hasAtmosphere);

    // SkyPass を実行できないビューでも、解決済みの空の係数が Composite に届く。
    settings.postProcess.fog.source = 1;
    auto skyInputs = std::make_shared<renderer::RenderInputs>();
    skyInputs->EditView().environment.sky = renderer::RenderSkyInput{{0.1f, 0.2f, 0.3f}, 0.4f, 900.0f, 1000.0f, 2.0f, 0.6f};
    context.renderInputs = skyInputs;
    ExecuteUnderwaterComposite(resources, context);
    ASSERT_EQ(backend.drawSnapshots.size(), 2u);
    const auto& active = backend.drawSnapshots.back();
    ASSERT_TRUE(active.hasAtmosphere);
    const auto& atmosphere = active.atmosphere;
    EXPECT_FLOAT_EQ(atmosphere.rayleighScattering[0], 0.1f);
    EXPECT_FLOAT_EQ(atmosphere.rayleighScattering[1], 0.2f);
    EXPECT_FLOAT_EQ(atmosphere.rayleighScattering[2], 0.3f);
    EXPECT_FLOAT_EQ(atmosphere.mieScattering, 0.4f);
    EXPECT_FLOAT_EQ(atmosphere.sunIntensity, 2.0f);
    EXPECT_FLOAT_EQ(atmosphere.mieG, 0.6f);

    // 同じバッファを次のビューで使っても、空がなければ前の散乱係数を引き継がない。
    context.renderInputs = std::make_shared<renderer::RenderInputs>();
    ExecuteUnderwaterComposite(resources, context);
    ASSERT_EQ(backend.drawSnapshots.size(), 3u);
    const auto& empty = backend.drawSnapshots.back();
    ASSERT_TRUE(empty.hasAtmosphere);
    EXPECT_FLOAT_EQ(empty.atmosphere.rayleighScattering[0], 0.0f);
    EXPECT_FLOAT_EQ(empty.atmosphere.rayleighScattering[1], 0.0f);
    EXPECT_FLOAT_EQ(empty.atmosphere.rayleighScattering[2], 0.0f);
    EXPECT_FLOAT_EQ(empty.atmosphere.mieScattering, 0.0f);
    EXPECT_FLOAT_EQ(empty.atmosphere.sunIntensity, 0.0f);

    settings.postProcess.fog.enabled = false;
    ExecuteUnderwaterComposite(resources, context);
    ASSERT_EQ(backend.submittedCalls.size(), 4u);
    EXPECT_FALSE(backend.submittedCalls.back().constantBuffers[renderer::cb::ATMOSPHERE].IsValid());
}

/// @brief Underwater volume is recorded before composite and bound only after success.
TEST_F(WaterFarRenderPassTest, UnderwaterVolumeIsRecordedBeforeCompositeAndBoundOnlyAfterSuccess)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    settings.volumetricLight.enabled = true;
    settings.volumetricLight.intensity = 1.0f;
    ConfigureUnderwaterPassContext(resources, context, true, 1.0f);
    backend.resourceOperationCount = 0;

    renderer::VolumetricLightPass volumetricPass;
    const renderer::IRenderPass& pass = volumetricPass;
    EXPECT_TRUE(pass.IsEnabled(context));
    ExecuteVolumetricLight(context);
    ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
    EXPECT_EQ(backend.resourceOperationCount, 1u);
    EXPECT_TRUE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    EXPECT_NE(backend.dispatchSnapshots[0].shaderPath.find("VolumetricLight.cs.hlsl"), std::string::npos);
    EXPECT_TRUE(backend.dispatchSnapshots[0].recorded);
    EXPECT_TRUE(backend.dispatchSnapshots[0].hasPostproc);
    EXPECT_FLOAT_EQ(backend.dispatchSnapshots[0].postproc.underwaterOpticalMode, 1.0f);
    EXPECT_FLOAT_EQ(backend.dispatchSnapshots[0].postproc.underwaterLightStrength, 1.0f);
    EXPECT_FLOAT_EQ(backend.dispatchSnapshots[0].postproc.underwaterAbsorption[0], 0.2f);
    EXPECT_TRUE(backend.drawSnapshots.empty());

    ExecuteUnderwaterComposite(resources, context);
    ASSERT_EQ(backend.drawSnapshots.size(), 1u);
    const auto& composite = backend.drawSnapshots.back();
    EXPECT_NE(composite.shaderPath.find("Composite.hlsl"), std::string::npos);
    ASSERT_TRUE(composite.hasPostproc);
    EXPECT_FLOAT_EQ(composite.postproc.underwaterLightReady, 1.0f);
    EXPECT_EQ(composite.texture21, context.resourceRegistry.Texture(renderer::resname::VOLUMETRIC_RESULT));
}

/// @brief Missing directional shadow does not stop optical local light dispatch.
TEST_F(WaterFarRenderPassTest, MissingDirectionalShadowDoesNotStopOpticalLocalLightDispatch)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    settings.volumetricLight.enabled = true;
    settings.volumetricLight.intensity = 1.0f;
    ConfigureUnderwaterPassContext(resources, context, true, 1);
    context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, {});
    ExecuteVolumetricLight(context);
    ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
    EXPECT_TRUE(backend.dispatchSnapshots[0].recorded);
    EXPECT_FALSE(backend.dispatchSnapshots[0].shadowTexture.IsValid());
    EXPECT_TRUE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    backend.dispatchSnapshots.clear();
    auto legacyInputs = std::make_shared<renderer::RenderInputs>(*context.renderInputs);
    legacyInputs->EditView().environment.underwater.opticalEnabled = false;
    context.renderInputs = std::move(legacyInputs);
    settings.volumetricLight.enabled = true;
    ExecuteVolumetricLight(context);
    EXPECT_TRUE(backend.dispatchSnapshots.empty());
    EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
}

/// @brief Rectangle composite specialization requires the current views single uniform owner.
TEST_F(WaterFarRenderPassTest, RectangleCompositeSpecializationRequiresTheCurrentViewsSingleUniformOwner)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    ConfigureUnderwaterPassContext(resources, context, true, 1);
    auto scene = std::make_shared<renderer::RenderInputs>(*context.renderInputs);
    renderer::RenderWaterInput original;
    original.aabbMin = {-10, 0, -10};
    original.aabbMax = {10, 0, 10};
    original.margin = {0.5f, 0.5f};
    original.medium.opticalEnabled = original.medium.analyticRectangle = true;
    original.medium.depthLimit = 10;
    original.medium.maxDistance = 20;
    original.medium.localHalfExtent = {10, 10};
    original.medium.worldToLocalRows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
    scene->EditView().water.push_back(original);
    context.renderInputs = scene;
    viewTargets.waterMedium.tileResolution = 512;
    for (uint32_t condition = 0; condition < 10; ++condition) {
        SCOPED_TRACE(condition);
        scene->EditView().water.front() = original;
        camera.m_projection = renderer::ProjectionMode::Perspective;
        camera.m_position = {0, -4, 0};
        viewTargets.waterMedium.bodies = {{0, 0, 0, {-20, -20, 20, 20}}};
        auto& input = scene->EditView().water.front();
        switch (condition) {
        case 1:
            camera.m_projection = renderer::ProjectionMode::Orthographic;
            break;
        case 2:
            camera.m_position.y = -0.25f;
            break;
        case 3:
            camera.m_position.y = -9.75f;
            break;
        case 4:
            camera.m_position.x = 9.75f;
            break;
        case 5:
            input.constants.terrainInfoParams.x = 1;
            break;
        case 6:
            input.medium.exclusions.push_back({});
            break;
        case 7:
            input.medium.plumes.push_back({});
            break;
        case 8:
            viewTargets.waterMedium.bodies.push_back(viewTargets.waterMedium.bodies.front());
            break;
        case 9:
            input.medium.analyticRectangle = false;
            break;
        default:
            break;
        }
        backend.drawSnapshots.clear();
        ExecuteUnderwaterComposite(resources, context);
        const bool expectedSpecialization = condition <= 4 || condition == 6 || condition == 8;
        ASSERT_EQ(backend.drawSnapshots.size(), expectedSpecialization ? 2u : 1u);
        const bool specialized = backend.drawSnapshots.front().shaderPath.find("CompositeWaterRectangle.hlsl") != std::string::npos;
        EXPECT_EQ(specialized, expectedSpecialization);
        if (expectedSpecialization) {
            EXPECT_FLOAT_EQ(backend.drawSnapshots.back().postproc.underwaterOpticalMode, 3);
        }
    }
}

/// @brief 水域を重ねるビューだけ、水域の計算を持つシェーダーで合成する。矩形の水域に合わない残りの画素も、そのシェーダーで描く。
TEST_F(WaterFarRenderPassTest, CompositeUsesTheWaterShaderOnlyInViewsThatOverlayWater)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    ConfigureUnderwaterPassContext(resources, context, true, 1);
    auto& postProcessRes = resources.Lifetime().AcquireOwnedSystem<renderer::PostProcessResources>();
    postProcessRes.compositeWaterShader = postProcessRes.compositeShader;
    postProcessRes.compositeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CompositePlain.hlsl");
    const auto drawnShaders = [&] {
        backend.drawSnapshots.clear();
        ExecuteUnderwaterComposite(resources, context);
        std::vector<std::string> names;
        for (const auto& draw : backend.drawSnapshots) {
            names.push_back(std::filesystem::path(draw.shaderPath).filename().string());
        }
        return names;
    };
    // 解決済みの水中の値だけを使うビューは、水域の表を読まない。
    EXPECT_THAT(drawnShaders(), testing::ElementsAre("CompositePlain.hlsl"));

    auto scene = std::make_shared<renderer::RenderInputs>(*context.renderInputs);
    auto& water = scene->EditView().water.emplace_back();
    water.aabbMin = {-10, 0, -10};
    water.aabbMax = {10, 0, 10};
    water.margin = {0.5f, 0.5f};
    water.medium.opticalEnabled = true;
    water.medium.depthLimit = 10;
    water.medium.maxDistance = 20;
    water.medium.localHalfExtent = {10, 10};
    water.medium.worldToLocalRows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
    context.renderInputs = scene;
    viewTargets.waterMedium.tileResolution = 512;
    viewTargets.waterMedium.bodies = {{0, 0, 0, {-20, -20, 20, 20}}};
    camera.m_position = {0, -4, 0};
    EXPECT_THAT(drawnShaders(), testing::ElementsAre("Composite.hlsl"));

    water.medium.analyticRectangle = true;
    EXPECT_THAT(drawnShaders(), testing::ElementsAre("CompositeWaterRectangle.hlsl", "Composite.hlsl"));
}

/// @brief Numeric optical medium runs from a dry camera and requires both current frame receipts.
TEST_F(WaterFarRenderPassTest, NumericOpticalMediumRunsFromADryCameraAndRequiresBothCurrentFrameReceipts)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::RenderViewResources viewTargets;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    context.viewResources = &viewTargets;
    settings.volumetricLight.enabled = true;
    settings.volumetricLight.intensity = 1.0f;
    ConfigureUnderwaterPassContext(resources, context, true, 1);
    auto scene = std::make_shared<renderer::RenderInputs>();
    renderer::RenderWaterInput body;
    body.medium.opticalEnabled = true;
    body.medium.depthLimit = 8;
    body.medium.maxDistance = 20;
    body.medium.scatteringLight = {0.1f, 0.2f, 0.3f, 0.5f};
    scene->EditView().water.push_back(body);
    context.renderInputs = scene;
    viewTargets.waterMedium.bodies.push_back({0, 0, 0, {-20, -20, 20, 20}});
    renderer::VolumetricLightPass volumetricPass;
    const renderer::IRenderPass& pass = volumetricPass;
    EXPECT_TRUE(pass.IsEnabled(context));
    backend.afterSubmit = [&] {
        EXPECT_EQ(backend.dispatchSnapshots.size(), 2u);
    };
    ExecuteVolumetricLight(context);
    ASSERT_EQ(backend.dispatchSnapshots.size(), 4u);
    ASSERT_EQ(backend.drawSnapshots.size(), 1u);
    EXPECT_NE(backend.drawSnapshots.front().shaderPath.find("CopyColor.hlsl"), std::string::npos);
    EXPECT_EQ(backend.drawSnapshots.front().texture5, context.resourceRegistry.Texture(renderer::resname::VOLUMETRIC_RESULT));
    const auto& air = backend.dispatchSnapshots[0];
    const auto& water = backend.dispatchSnapshots[2];
    ASSERT_TRUE(air.hasPostproc);
    ASSERT_TRUE(water.hasPostproc);
    EXPECT_FLOAT_EQ(air.postproc.underwaterOpticalMode, -1.0f);
    EXPECT_FLOAT_EQ(water.postproc.underwaterOpticalMode, 1.0f);
    EXPECT_FLOAT_EQ(water.postproc.underwaterLightStrength, 1.0f);
    EXPECT_FLOAT_EQ(water.postproc.underwaterMaxDistance, 20.0f);
    EXPECT_TRUE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    for (bool missingAtlas : {true, false}) {
        SCOPED_TRACE(missingAtlas);
        backend.dispatchSnapshots.clear();
        context.waterMediumPlanned = !missingAtlas;
        context.waterInterfacePlanned = missingAtlas;
        ExecuteVolumetricLight(context);
        ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
        EXPECT_FLOAT_EQ(backend.dispatchSnapshots.front().postproc.underwaterOpticalMode, 0.0f);
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    }
    scene->EditView().water.front().medium.scatteringLight.w = 0;
    context.waterMediumPlanned = context.waterInterfacePlanned = true;
    backend.dispatchSnapshots.clear();
    EXPECT_TRUE(pass.IsEnabled(context));
    ExecuteVolumetricLight(context);
    ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
    EXPECT_FLOAT_EQ(backend.dispatchSnapshots.front().postproc.underwaterOpticalMode, -1.0f);
    EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
}

/// @brief Disabled or failed underwater light never publishes the persistent volume.
TEST_F(WaterFarRenderPassTest, DisabledOrFailedUnderwaterLightNeverPublishesThePersistentVolume)
{
    {
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        settings.volumetricLight.enabled = true;
        settings.volumetricLight.intensity = 1.0f;
        ConfigureUnderwaterPassContext(resources, context, true, 0.0f);
        renderer::VolumetricLightPass volumetricPass;
        const renderer::IRenderPass& pass = volumetricPass;
        EXPECT_FALSE(pass.IsEnabled(context));
        ExecuteVolumetricLight(context);
        EXPECT_TRUE(backend.dispatchSnapshots.empty());
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
        ExecuteUnderwaterComposite(resources, context);
        ASSERT_EQ(backend.drawSnapshots.size(), 1u);
        EXPECT_TRUE(backend.drawSnapshots.back().hasPostproc);
        EXPECT_FLOAT_EQ(backend.drawSnapshots.back().postproc.underwaterLightReady, 0.0f);
        EXPECT_FALSE(backend.drawSnapshots.back().texture21.IsValid());
    }

    {
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        settings.volumetricLight.enabled = true;
        settings.volumetricLight.intensity = 1.0f;
        ConfigureUnderwaterPassContext(resources, context, true, 1.0f);

        ExecuteVolumetricLight(context);
        ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
        ASSERT_TRUE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
        ExecuteUnderwaterComposite(resources, context);
        ASSERT_EQ(backend.drawSnapshots.size(), 1u);
        ASSERT_TRUE(backend.drawSnapshots.back().texture21.IsValid());
        EXPECT_FLOAT_EQ(backend.drawSnapshots.back().postproc.underwaterLightReady, 1.0f);
        EXPECT_NE(resources.Get(context.resourceRegistry.Texture(renderer::resname::VOLUMETRIC_RESULT)), nullptr);

        backend.drawSnapshots.clear();
        backend.failDispatchIndex = 3;
        const uint32_t operationsBeforeFailure = backend.resourceOperationCount;
        ExecuteVolumetricLight(context);
        ASSERT_EQ(backend.dispatchSnapshots.size(), 4u);
        EXPECT_EQ(backend.resourceOperationCount, operationsBeforeFailure + 1u);
        EXPECT_TRUE(backend.dispatchSnapshots[2].recorded);
        EXPECT_FALSE(backend.dispatchSnapshots[3].recorded);
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
        ExecuteUnderwaterComposite(resources, context);
        ASSERT_EQ(backend.drawSnapshots.size(), 1u);
        EXPECT_TRUE(backend.drawSnapshots.back().hasPostproc);
        EXPECT_FLOAT_EQ(backend.drawSnapshots.back().postproc.underwaterLightReady, 0.0f);
        EXPECT_FALSE(backend.drawSnapshots.back().texture21.IsValid());
    }

    {
        FarPassRenderer backend;
        backend.failDispatchIndex = 0;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        settings.volumetricLight.enabled = true;
        settings.volumetricLight.intensity = 1.0f;
        ConfigureUnderwaterPassContext(resources, context, true, 1.0f);
        backend.resourceOperationCount = 0;
        ExecuteVolumetricLight(context);
        ASSERT_EQ(backend.dispatchSnapshots.size(), 1u);
        EXPECT_EQ(backend.resourceOperationCount, 1u);
        EXPECT_FALSE(backend.dispatchSnapshots.front().recorded);
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
        ExecuteUnderwaterComposite(resources, context);
        ASSERT_EQ(backend.drawSnapshots.size(), 1u);
        EXPECT_FLOAT_EQ(backend.drawSnapshots.back().postproc.underwaterLightReady, 0.0f);
        EXPECT_FALSE(backend.drawSnapshots.back().texture21.IsValid());
    }
}

/// @brief Failed air upsample does not submit the HDR additive copy.
TEST_F(WaterFarRenderPassTest, FailedAirUpsampleDoesNotSubmitTheHdrAdditiveCopy)
{
    FarPassRenderer backend;
    backend.failDispatchIndex = 1;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    settings.volumetricLight.enabled = true;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    ConfigureUnderwaterPassContext(resources, context, false, 1.0f);
    backend.resourceOperationCount = 0;

    ExecuteVolumetricLight(context);

    ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
    EXPECT_EQ(backend.resourceOperationCount, 1u);
    EXPECT_TRUE(backend.dispatchSnapshots[0].recorded);
    EXPECT_FALSE(backend.dispatchSnapshots[1].recorded);
    EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    EXPECT_TRUE(backend.drawSnapshots.empty());
}

/// @brief Non bindless volumetric dispatch keeps the legacy two call path.
TEST_F(WaterFarRenderPassTest, NonBindlessVolumetricDispatchKeepsTheLegacyTwoCallPath)
{
    FarPassRenderer backend;
    backend.capabilities.bindless = false;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    settings.volumetricLight.enabled = true;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    ConfigureUnderwaterPassContext(resources, context, true, 1.0f);
    backend.resourceOperationCount = 0;

    ExecuteVolumetricLight(context);

    EXPECT_EQ(backend.legacyDispatchCount, 2u);
    EXPECT_EQ(backend.resourceOperationCount, 0u);
    EXPECT_TRUE(backend.dispatchSnapshots.empty());
    EXPECT_TRUE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
}

/// @brief Composite omits optical volume read when post process or its writer is disabled.
TEST_F(WaterFarRenderPassTest, CompositeOmitsOpticalVolumeReadWhenPostProcessOrItsWriterIsDisabled)
{
    for (bool overrideOff : {false, true}) {
        SCOPED_TRACE(overrideOff);
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::RenderSettings settings;
        settings.volumetricLight.enabled = overrideOff;
        if (overrideOff) {
            settings.graph.passOverrides.push_back({"VolumetricLight", false});
        }
        renderer::Camera camera;

        auto& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
        auto& view = rendering.View(1);
        const auto output = resources.RenderTargets().Create(64, 64, renderer::CameraDepthTargetDesc(1));
        ASSERT_TRUE(output.IsValid());
        ASSERT_TRUE(rendering.PrepareView(view, backend, output, settings));

        auto& shared = fbzz::renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
        auto& postProcessRes = fbzz::renderer_test::AcquireEmptyOwner<renderer::PostProcessResources>(resources);
        const auto baseState = resources.Pipelines().Create({
            renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND,
            renderer::DepthMode::DEPTH_OFF
        });
        ASSERT_TRUE(baseState.IsValid());
        shared.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        shared.objectCB = resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
        shared.lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        postProcessRes.postprocCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
        shared.defaultPSO = baseState;
        shared.postprocPSO = baseState;
        postProcessRes.compositeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/Composite.hlsl");
        ASSERT_TRUE(shared.frameCB.IsValid() && shared.objectCB.IsValid()
            && shared.lightCB.IsValid() && postProcessRes.postprocCB.IsValid() && postProcessRes.compositeShader.IsValid());

        rendering.PrepareViewResources(view);
        const auto plan = renderer::PrepareViewRenderPlan(resources, backend, settings, view, {shared});
        ASSERT_TRUE(plan.IsValid());

        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, output, UINT32_MAX}};
        renderer::RenderPassOutputs outputs;
        context.width = view.width;
        context.height = view.height;
        context.outputWidth = view.nativeWidth;
        context.outputHeight = view.nativeHeight;
        context.chainOutputRT = output;
        auto inputs = std::make_shared<renderer::RenderInputs>();
        auto& underwater = inputs->EditView().environment.underwater;
        underwater.enabled = true;
        underwater.opticalEnabled = true;
        underwater.strength = 1.0f;
        underwater.depth = 8.0f;
        underwater.lightStrength = 1.0f;
        context.renderInputs = std::move(inputs);

        renderer::BuildViewPipeline(view.pipeline, context, view, shared, {});
        ASSERT_TRUE(view.pipeline.Execute(context, outputs));
        const auto graphPlan = view.pipeline.LastPlanDescription();
        EXPECT_NE(graphPlan.find(" Composite\n"), std::string::npos);
        EXPECT_EQ(graphPlan.find("VolumetricLight\n"), std::string::npos);
    }
}

/// @brief Legacy underwater mode keeps the air volumetric HDR additive path.
TEST_F(WaterFarRenderPassTest, LegacyUnderwaterModeKeepsTheAirVolumetricHdrAdditivePath)
{
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    settings.volumetricLight.enabled = true;
    renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
    ConfigureUnderwaterPassContext(resources, context, false, 1.0f);
    backend.resourceOperationCount = 0;

    ExecuteVolumetricLight(context);
    ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
    EXPECT_EQ(backend.resourceOperationCount, 1u);
    EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    const auto copy = std::find_if(backend.drawSnapshots.begin(), backend.drawSnapshots.end(),
        [](const FarPassDrawSnapshot& draw) {
            return draw.shaderPath.find("CopyColor.hlsl") != std::string::npos;
        });
    ASSERT_NE(copy, backend.drawSnapshots.end());
    EXPECT_EQ(copy->texture5, context.resourceRegistry.Texture(renderer::resname::VOLUMETRIC_RESULT));

    ExecuteUnderwaterComposite(resources, context);
    const auto composite = std::find_if(backend.drawSnapshots.begin(), backend.drawSnapshots.end(),
        [](const FarPassDrawSnapshot& draw) {
            return draw.shaderPath.find("Composite.hlsl") != std::string::npos;
        });
    ASSERT_NE(composite, backend.drawSnapshots.end());
    ASSERT_TRUE(composite->hasPostproc);
    EXPECT_FLOAT_EQ(composite->postproc.underwaterOpticalMode, 0.0f);
    EXPECT_FLOAT_EQ(composite->postproc.underwaterStrength, 1.0f);
    EXPECT_FLOAT_EQ(composite->postproc.underwaterLightReady, 0.0f);
    EXPECT_FALSE(composite->texture21.IsValid());
}

/// @brief Post process opt in is required for air and both optical water inputs.
TEST_F(WaterFarRenderPassTest, PostProcessOptInIsRequiredForAirAndBothOpticalWaterInputs)
{
    for (int mode = 0; mode < 3; ++mode) {
        SCOPED_TRACE(mode);
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        renderer::RenderViewResources viewTargets;
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        context.viewResources = &viewTargets;
        const bool sharedDryView = mode == 2;
        ConfigureUnderwaterPassContext(resources, context, mode != 0, 1);
        if (sharedDryView) {
            auto scene = std::make_shared<renderer::RenderInputs>();
            renderer::RenderWaterInput water;
            water.medium.opticalEnabled = true;
            water.medium.depthLimit = 8;
            water.medium.scatteringLight.w = 1;
            scene->EditView().water.push_back(water);
            context.renderInputs = scene;
            viewTargets.waterMedium.bodies.push_back({0, 0, 0, {-20, -20, 20, 20}});
        }
        renderer::VolumetricLightPass volumetricPass;
        const renderer::IRenderPass& pass = volumetricPass;
        EXPECT_FALSE(pass.IsEnabled(context));
        context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE) = true;
        ExecuteVolumetricLight(context);
        EXPECT_TRUE(backend.dispatchSnapshots.empty());
        EXPECT_TRUE(backend.drawSnapshots.empty());
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
        settings.volumetricLight.enabled = true;
        EXPECT_TRUE(pass.IsEnabled(context));
        ExecuteVolumetricLight(context);
        ASSERT_EQ(backend.dispatchSnapshots.size(), sharedDryView ? 4u : 2u);
        EXPECT_EQ(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE), mode != 0);
        settings.volumetricLight.enabled = false;
        backend.drawSnapshots.clear();
        ExecuteUnderwaterComposite(resources, context);
        ASSERT_EQ(backend.drawSnapshots.size(), 1u);
        EXPECT_FLOAT_EQ(backend.drawSnapshots.back().postproc.underwaterLightReady, 0);
        EXPECT_FALSE(backend.drawSnapshots.back().texture21.IsValid());
    }
}

/// @brief Optical volume respects the post process budget and gain.
TEST_F(WaterFarRenderPassTest, OpticalVolumeRespectsThePostProcessBudgetAndGain)
{
    for (bool shared : {false, true}) {
        SCOPED_TRACE(shared);
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        settings.volumetricLight.enabled = true;
        settings.volumetricLight.steps = 20;
        settings.volumetricLight.maxDist = 12;
        settings.volumetricLight.intensity = 0.25f;
        renderer::RenderViewResources viewTargets;
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        context.viewResources = &viewTargets;
        ConfigureUnderwaterPassContext(resources, context, true, 2);
        if (shared) {
            auto scene = std::make_shared<renderer::RenderInputs>(*context.renderInputs);
            renderer::RenderWaterInput water;
            water.medium.opticalEnabled = true;
            water.medium.depthLimit = 8;
            water.medium.maxDistance = 120;
            water.medium.lightSteps = 48;
            water.medium.scatteringLight.w = 2;
            scene->EditView().water.push_back(water);
            context.renderInputs = scene;
            viewTargets.waterMedium.bodies.push_back({0, 0, 0, {-20, -20, 20, 20}});
        }
        ExecuteVolumetricLight(context);
        ASSERT_EQ(backend.dispatchSnapshots.size(), 2u);
        const auto& constants = backend.dispatchSnapshots[0].postproc;
        EXPECT_FLOAT_EQ(constants.underwaterMaxDistance, 12);
        EXPECT_FLOAT_EQ(constants.underwaterLightSteps, 20);
        EXPECT_FLOAT_EQ(constants.underwaterLightStrength, shared ? 0.25f : 0.5f);
    }
}

/// @brief Empty or invalid post process budgets never dispatch or publish.
TEST_F(WaterFarRenderPassTest, EmptyOrInvalidPostProcessBudgetsNeverDispatchOrPublish)
{
    for (int mode = 0; mode < 6; ++mode) {
        SCOPED_TRACE(mode);
        FarPassRenderer backend;
        renderer::ResourceManager resources(backend);
        renderer::Camera camera;
        renderer::RenderSettings settings;
        settings.volumetricLight.enabled = true;
        if (mode == 0) {
            settings.volumetricLight.intensity = 0;
        }
        if (mode == 1) {
            settings.volumetricLight.steps = 0;
        }
        if (mode == 2) {
            settings.volumetricLight.maxDist = 0;
        }
        if (mode == 3) {
            settings.volumetricLight.intensity = std::numeric_limits<float>::quiet_NaN();
        }
        if (mode == 4) {
            settings.volumetricLight.maxDist = std::numeric_limits<float>::infinity();
        }
        if (mode == 5) {
            settings.graph.passOverrides.push_back({"VolumetricLight", false});
        }
        renderer::RenderViewInputs context{{}, {backend, resources, camera, settings, {}, UINT32_MAX}};
        ConfigureUnderwaterPassContext(resources, context, true, 1);
        renderer::VolumetricLightPass volumetricPass;
        const renderer::IRenderPass& pass = volumetricPass;
        EXPECT_FALSE(pass.IsEnabled(context));
        context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE) = true;
        ExecuteVolumetricLight(context);
        EXPECT_TRUE(backend.dispatchSnapshots.empty());
        EXPECT_FALSE(context.Res().Blackboard(fbzz::renderer::bbkey::UNDERWATER_LIGHT_ACTIVE));
    }
}

/// @brief Volume textures follow explicit enable: they are declared as graph-owned transients only while volumetric light is active.
TEST_F(WaterFarRenderPassTest, VolumeTexturesFollowExplicitEnableAndRetireAtTheSameOutputSize)
{
    // 体積光の中間資源 (VolumetricRaw / VolumetricResult) はグラフが所有する。計画の申告は設定が有効なときだけ行われ、実体は計画のあとに作られる。
    FarPassRenderer backend;
    renderer::ResourceManager resources(backend);
    renderer::RenderSettings settings;
    auto& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& view = rendering.View(73);
    const auto output = resources.RenderTargets().Create(65, 63, renderer::CameraDepthTargetDesc(1));
    ASSERT_TRUE(rendering.PrepareView(view, backend, output, settings));
    EXPECT_FALSE(settings.IsVolumetricLightActive());
    EXPECT_FALSE(view.pipeline.Transients().FindTexture(renderer::resname::VOLUMETRIC_RAW).IsValid());
    EXPECT_FALSE(view.pipeline.Transients().FindTexture(renderer::resname::VOLUMETRIC_RESULT).IsValid());
    settings.volumetricLight.enabled = true;
    ASSERT_TRUE(rendering.PrepareView(view, backend, output, settings));
    EXPECT_TRUE(settings.IsVolumetricLightActive());
    EXPECT_GT(view.width, 0u);
    EXPECT_GT(view.height, 0u);
}

} /// @note namespace
} /// @note namespace fbzz::tests
