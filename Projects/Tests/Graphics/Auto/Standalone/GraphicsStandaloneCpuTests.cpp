/// @file    GraphicsStandaloneCpuTests.cpp
/// @brief   GPU を作らず Graphics の実行時パッケージ・空キャッシュ・パイプライン契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <TestKit/TestKit.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include "Features/Pipeline/View/TaaDepthWitness.hpp"
#include "Features/Geometry/RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Platform/RuntimePackageValidation.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <string>
#include <system_error>

namespace fbzz::tests {
namespace {
class GraphicsStandaloneTest : public testkit::Fixture {};

/// @brief 内容署名が確定した静止光の深度は周期を越えて使い、余白を越えたときは捨てる。
TEST_F(GraphicsStandaloneTest, CachedShadowSignatureRetainsStableProjectionUntilCoverageChanges)
{
    namespace r = renderer;
    r::RenderSettings settings;
    settings.shadow.cascadeCount = 2;
    const r::ShadowBounds bounds{{}, 500.0f, true};
    const math::Vector3 direction{0.0f, -1.0f, 0.0f};
    r::Camera camera;
    r::ShadowCascadeCache cache;
    const auto prepare = [&](uint64_t frame) {
        auto shadows = r::PrepareShadows(camera, settings, bounds, direction, {150.0f, 1.0f, true});
        return r::PrepareShadowCascadeCache(cache, shadows, camera, direction, {}, {frame, 1});
    };
    EXPECT_FALSE(prepare(7));
    cache.valid = true;
    cache.contentKey = 123u;
    for (uint64_t frame = 8; frame < 25; ++frame) {
        camera.m_position.x += 0.02f;
        EXPECT_TRUE(prepare(frame)) << frame;
    }
    EXPECT_EQ(cache.updateFrame, 7u);
    camera.m_position.x += 80.0f;
    EXPECT_FALSE(prepare(25));
}

/// @brief 手前のタイル外へしか影を落とせない物体を除き、画面外の遮蔽物とブレンド域を残す。
TEST_F(GraphicsStandaloneTest, ShadowReceiverFootprintKeepsOffscreenCastersAndFilterBorder)
{
    namespace r = renderer;
    r::RenderSettings settings;
    settings.shadow.cascadeCount = 2;
    settings.shadow.pcssEnabled = true;
    settings.shadow.pcssLightRadius = 5.0f;
    const r::ShadowBounds bounds{{}, 500.0f, true};
    r::Camera camera;
    camera.m_position = {};
    const auto shadows = r::PrepareShadows(camera, settings, bounds, {0, -1, 0}, {150.0f, 1.0f, true});
    const auto& nearTile = shadows.cascades[0];
    const auto& farTile = shadows.cascades[1];
    const float split = nearTile.splitFar;
    const math::Vector3 farOnly{0, 0, split * 1.5f};
    EXPECT_TRUE(math::Frustum::FromViewProjection(nearTile.viewProjection).IntersectsSphere(farOnly, 0.1f));
    EXPECT_FALSE(nearTile.frustum.IntersectsSphere(farOnly, 0.1f));
    EXPECT_TRUE(farTile.frustum.IntersectsSphere(farOnly, 0.1f));
    EXPECT_TRUE(nearTile.frustum.IntersectsSphere({0, 90, split * 0.95f}, 0.1f));
    EXPECT_TRUE(farTile.frustum.IntersectsSphere({0, 90, split * 0.95f}, 0.1f));
    EXPECT_TRUE(nearTile.frustum.IntersectsSphere({0, 0, split + 49.0f * nearTile.texelWorldSize}, 0.1f));
}

/// @brief Cached far shadow keeps its projection and refreshes on the eighth frame.
TEST_F(GraphicsStandaloneTest, CachedFarShadowKeepsItsProjectionAndRefreshesOnTheEighthFrame)
{
    namespace r = renderer;
    r::RenderSettings settings;
    settings.shadow.cascadeCount = 4;
    const r::ShadowBounds bounds{{}, 500.0f, true};
    const math::Vector3 lightDirection{0.0f, -1.0f, 0.0f};
    r::ShadowCascadeCache cache;
    r::Camera camera;
    const r::FarShadowCacheKey key{};
    auto initial = r::PrepareShadows(camera, settings, bounds, lightDirection, {150.0f, 1.0f, true});
    ASSERT_FALSE(r::PrepareShadowCascadeCache(cache, initial, camera, lightDirection, key, {16, 3}));
    cache.valid = true;
    camera.m_position.x += 2.0f;
    for (uint64_t frame = 17; frame < 24; ++frame) {
        auto current = r::PrepareShadows(camera, settings, bounds, lightDirection, {150.0f, 1.0f, true});
        ASSERT_TRUE(r::PrepareShadowCascadeCache(cache, current, camera, lightDirection, key, {frame, 3}));
        EXPECT_FLOAT_EQ(current.lightVP.m[0][3], initial.lightVP.m[0][3]);
        EXPECT_FLOAT_EQ(current.lightVP.m[1][3], initial.lightVP.m[1][3]);
        EXPECT_FLOAT_EQ(current.cascades[3].eyePos.x, initial.cascades[3].eyePos.x);
    }
    auto next = r::PrepareShadows(camera, settings, bounds, lightDirection, {150.0f, 1.0f, true});
    EXPECT_FALSE(r::PrepareShadowCascadeCache(cache, next, camera, lightDirection, key, {24, 3}));
    EXPECT_FALSE(cache.valid);
    EXPECT_EQ(cache.updateFrame, 24u);
}

/// @brief Cached far shadow refreshes when the view or terrain changes.
TEST_F(GraphicsStandaloneTest, CachedFarShadowRefreshesWhenTheViewOrTerrainChanges)
{
    namespace r = renderer;
    r::RenderSettings settings;
    settings.shadow.cascadeCount = 4;
    const r::ShadowBounds bounds{{}, 500.0f, true};
    const math::Vector3 lightDirection{0.0f, -1.0f, 0.0f};
    r::ShadowCascadeCache cache;
    r::Camera camera;
    r::FarShadowCacheKey key{};
    auto prepare = [&](uint64_t frame) {
        auto shadows = r::PrepareShadows(camera, settings, bounds, lightDirection, {150.0f, 1.0f, true});
        const bool reuse = r::PrepareShadowCascadeCache(cache, shadows, camera, lightDirection, key, {frame, 3});
        cache.valid = true;
        return reuse;
    };
    EXPECT_FALSE(prepare(1));
    EXPECT_TRUE(prepare(2));
    ++key.terrainRevision;
    EXPECT_FALSE(prepare(3));
    camera.m_position.x += 100.0f;
    EXPECT_FALSE(prepare(4));
    EXPECT_FALSE(prepare(6));
    EXPECT_TRUE(prepare(7));
}

/// @brief Middle and far shadow tiles have separate refresh phases.
TEST_F(GraphicsStandaloneTest, MiddleAndFarShadowTilesHaveSeparateRefreshPhases)
{
    namespace r = renderer;
    r::RenderSettings settings;
    settings.shadow.cascadeCount = 4;
    const r::ShadowBounds bounds{{}, 500.0f, true};
    const math::Vector3 lightDirection{0.0f, -1.0f, 0.0f};
    std::array<r::ShadowCascadeCache, 4> cache;
    r::Camera camera;
    for (uint64_t frame = 0; frame <= 16; ++frame) {
        auto shadows = r::PrepareShadows(camera, settings, bounds, lightDirection, {150.0f, 1.0f, true});
        const bool reuseMiddle = r::PrepareShadowCascadeCache(cache[2], shadows, camera, lightDirection, {}, {frame, 2});
        const bool reuseFar = r::PrepareShadowCascadeCache(cache[3], shadows, camera, lightDirection, {}, {frame, 3});
        EXPECT_EQ(reuseMiddle, frame != 0 && frame % 4 != 2) << frame;
        EXPECT_EQ(reuseFar, frame % 8 != 0) << frame;
        cache[2].valid = cache[3].valid = true;
    }
}

class DepthWitnessRenderer final : public renderer::IRenderer {
public:
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t,uint32_t) override {}
    uint32_t GetWidth() const override { return 8; }
    uint32_t GetHeight() const override { return 8; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>,renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t,uint32_t,uint32_t,uint32_t) override {}
private:
    class Buffer final : public renderer::IBuffer {
    public:
        Buffer(size_t size,uint32_t stride) : m_size(size),m_stride(stride) {}
        void Update(const void*, size_t) override { ++m_version; }
        size_t GetSize() const override { return m_size; }
        uint32_t GetStride() const override { return m_stride; }
        uint64_t GetContentVersion() const override { return m_version; }

    private:
        size_t m_size;
        uint32_t m_stride;
        uint64_t m_version=1;
    };
    class Shader final : public renderer::IShader {
    public:
        explicit Shader(std::string path) : m_path(std::move(path)) {}
        const std::string& GetPath() const override { return m_path; }
        const renderer::ShaderDescriptor& GetDescriptor() const override { return m_descriptor; }

    private:
        std::string m_path;
        renderer::ShaderDescriptor m_descriptor;
    };
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*,size_t size,uint32_t stride) override
    {
        return std::make_unique<Buffer>(size, stride);
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*,uint32_t count) override
    {
        return std::make_unique<Buffer>(count * sizeof(uint32_t), 0);
    }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string& path) override
    {
        return std::make_unique<Shader>(path);
    }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*,uint32_t,uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*,uint32_t,uint32_t,uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&,uint32_t,renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t,uint32_t,const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t,uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*,uint32_t,uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*,uint32_t,uint32_t) override { return {}; }
};

class TaaDepthWitnessTest : public testkit::Fixture {
protected:
    std::shared_ptr<renderer::RenderInputs> Scene()
    {
        auto scene=std::make_shared<renderer::RenderInputs>();
        scene->sceneGeneration = 1;
        scene->snapshotSerial = 1;
        renderer::RenderObject object;
        object.colorEligible = true;
        object.itemCount = 1;
        object.boundsRadius = 2;
        scene->geometry.EditObjects().push_back(object);
        const std::array<renderer::Vertex,3> vertices{};
        const uint32_t indices[]{0,1,2};
        renderer::RenderMeshItem item;
        item.EditGeometry().vertexBuffer=m_resources.Buffers().CreateVertex(vertices.data(),sizeof(vertices),sizeof(renderer::Vertex));
        item.EditGeometry().indexBuffer=m_resources.Buffers().CreateIndex(indices,3);
        item.EditGeometry().vertexCount=item.EditGeometry().indexCount=3;
        item.EditGeometry().vertexStride = sizeof(renderer::Vertex);
        item.EditGeometry().boundsRadius = 2;
        item.EditGeometry().occluderRadius = 0.5f;
        item.material.valid=true;
        item.material.shader=m_resources.Shaders().Load("TaaDepthWitnessFixture.hlsl");
        item.material.capabilities.gbufferEquivalentShader=true;
        item.material.shaderCapabilities={renderer::ShaderVertexContract::STANDARD_SURFACE,
            renderer::ShaderSurfaceContract::STANDARD_PBR,renderer::ShaderOpacityContract::ALPHA_CLIP,
            renderer::ShaderVariantSet::STANDARD_SURFACE};
        scene->items.push_back(item);
        return scene;
    }
    bool Build(const std::shared_ptr<renderer::RenderInputs>& scene,std::vector<uint64_t>& witness)
    {
        renderer::RenderViewInputs context{{},{m_renderer,m_resources,m_camera,m_settings,{},~0u}};
        context.renderInputs = scene;
        context.width = context.height = 8;
        // 証明が読む部品は、パスの Inputs と同じ書き方の構造体を入力から詰めて渡す。
        const renderer::ViewCore core{context};
        renderer::pass_part_detail::NoSnapshot none;
        const auto in = renderer::MakeParts<renderer::taa_depth_detail::DepthWitnessInputs>(context, core, none);
        return renderer::taa_depth_detail::BuildDepthWitness(in, witness);
    }
    DepthWitnessRenderer m_renderer;
    renderer::ResourceManager m_resources{m_renderer};
    renderer::RenderSettings m_settings;
    renderer::Camera m_camera;
};

/// @brief Occluder interior changes invalidate depth while unchanged inputs reuse the witness.
TEST_F(TaaDepthWitnessTest, OccluderInteriorChangesInvalidateDepthWhileUnchangedInputsReuseTheWitness)
{
    const auto scene=Scene();
    m_settings.plan.pipeline=renderer::RenderingPipeline::Deferred;
    std::vector<uint64_t> original,unchanged,changed;
    ASSERT_TRUE(Build(scene, original));
    ASSERT_FALSE(original.empty());
    ASSERT_TRUE(Build(scene, unchanged));
    EXPECT_EQ(original, unchanged);
    scene->items[0].EditGeometry().occluderRadius=0.25f;
    ASSERT_TRUE(Build(scene, changed));
    EXPECT_NE(original, changed);
    scene->items[0].EditGeometry().occluderRadius=0.5f;
    ASSERT_TRUE(Build(scene, unchanged));
    EXPECT_EQ(original, unchanged);
    scene->geometry.EditObjects()[0].leafWindBoundsPadding=0.5f;
    EXPECT_FALSE(Build(scene,changed));
    scene->geometry.EditObjects()[0].leafWindBoundsPadding=-1;
    EXPECT_FALSE(Build(scene,changed));
}

/// @brief Leaf motion cannot prove static depth even when material and bounds stay unchanged.
TEST_F(TaaDepthWitnessTest, LeafMotionCannotProveStaticDepthEvenWhenMaterialAndBoundsStayUnchanged)
{
    const auto scene=Scene();
    std::vector<uint64_t> witness;
    for (const auto pipeline : {renderer::RenderingPipeline::Forward,renderer::RenderingPipeline::Deferred}) {
        m_settings.plan.pipeline=pipeline;
        const float strength=0.5f;
        std::memcpy(scene->items[0].material.gbufferParams.data()+68,&strength,sizeof(strength));
        EXPECT_FALSE(Build(scene,witness));
        EXPECT_FALSE(Build(scene,witness));
        const float invalid=std::numeric_limits<float>::quiet_NaN();
        std::memcpy(scene->items[0].material.gbufferParams.data()+68,&invalid,sizeof(invalid));
        EXPECT_FALSE(Build(scene,witness));
        const float rigid=0;
        std::memcpy(scene->items[0].material.gbufferParams.data()+68,&rigid,sizeof(rigid));
        EXPECT_TRUE(Build(scene,witness));
    }
}

/// @brief Opacity contracts and coverage parameters invalidate the depth proof.
TEST_F(TaaDepthWitnessTest, OpacityContractsAndCoverageParametersInvalidateTheDepthProof)
{
    const auto scene=Scene();
    m_settings.plan.pipeline=renderer::RenderingPipeline::Deferred;
    const auto originalMaterial=scene->items[0].material;
    std::vector<uint64_t> original,changed;
    ASSERT_TRUE(Build(scene,original));
    scene->items[0].material.shaderCapabilities.opacity=renderer::ShaderOpacityContract::OPAQUE_OUTPUT;
    ASSERT_TRUE(Build(scene, changed));
    EXPECT_NE(original, changed);
    scene->items[0].material=originalMaterial;
    scene->items[0].material.shaderCapabilities.opacity=renderer::ShaderOpacityContract::UNKNOWN;
    EXPECT_FALSE(Build(scene,changed));
    scene->items[0].material=originalMaterial;
    const float cutoff=0.5f;
    std::memcpy(scene->items[0].material.gbufferParams.data()+64,&cutoff,sizeof(cutoff));
    ASSERT_TRUE(Build(scene, changed));
    EXPECT_NE(original, changed);
    scene->items[0].material=originalMaterial;
    scene->items[0].material.depthBias=1;
    ASSERT_TRUE(Build(scene, changed));
    EXPECT_NE(original, changed);
    scene->items[0].material=originalMaterial;
    scene->items[0].material.shaderCapabilities.variants=renderer::ShaderVariantSet::NONE;
    EXPECT_FALSE(Build(scene,changed));
}

/// @brief GPU frustum estimate keeps the first culling reason when occlusion also rejects.
TEST_F(TaaDepthWitnessTest, GpuFrustumEstimateKeepsTheFirstCullingReasonWhenOcclusionAlsoRejects)
{
    m_camera.m_projection=renderer::ProjectionMode::Orthographic;
    m_camera.m_orthoHeight = 10;
    m_camera.m_aspect = 1;
    m_camera.m_position = {0, 0, 0};
    m_camera.LookAt({0, 0, 1});
    m_camera.m_near = 0.1f;
    m_camera.m_far = 10;
    const auto frustum=math::Frustum::FromViewProjection(m_camera.GetViewProjection());
    renderer::OcclusionCuller culler;
    renderer::RenderViewInputs context{{},{m_renderer,m_resources,m_camera,m_settings,{},~0u}};
    renderer::RenderPassOutputs outputs;
    context.cullingView = renderer::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
    context.cullingView.frustum = frustum;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    context.renderInputs=Scene();
    renderer::PrepareViewOcclusion(renderer::ViewVisibility{context}, context);
    culler.RasterQuad({-3,-3,2},{-3,3,2},{3,3,2},{3,-3,2});
    ASSERT_FALSE(culler.TestAndRaster({0,0,20},0.5f));
    outputs.stats.totalObjects=1;
    renderer::RenderObject object;
    object.boundsCenter = {0, 0, 20};
    object.boundsRadius = 0.5f;
    EXPECT_FALSE(renderer::IsRenderObjectVisible(renderer::ViewVisibility{context}, outputs,object,true));
    EXPECT_EQ(outputs.stats.frustumCulled,1);
    EXPECT_EQ(outputs.stats.occlusionCulled,0);
    EXPECT_EQ(outputs.stats.totalObjects-outputs.stats.frustumCulled-outputs.stats.occlusionCulled,0);
}

/// @brief Agility package accepts host exports and pinned runtime.
TEST_F(GraphicsStandaloneTest, AgilityPackageAcceptsHostExportsAndPinnedRuntime)
{
    wchar_t host[32768]{};
    ASSERT_GT(GetModuleFileNameW(nullptr, host, static_cast<DWORD>(std::size(host))), 0u);
    std::string reason;
    EXPECT_TRUE(renderer::ValidateGraphicsRuntimePackage(std::filesystem::path(host), reason)) << reason;
}

/// @brief Agility package rejects missing core even on newer operating system.
TEST_F(GraphicsStandaloneTest, AgilityPackageRejectsMissingCoreEvenOnNewerOperatingSystem)
{
    wchar_t host[32768]{};
    ASSERT_GT(GetModuleFileNameW(nullptr, host, static_cast<DWORD>(std::size(host))), 0u);
    const auto executable = std::filesystem::path(host);
    if (!std::filesystem::exists(executable.parent_path() / "D3D12/D3D12Core.dll")) {
        GTEST_SKIP() << "DX12-disabled configuration";
    }
    testkit::TempDir isolated("agility-missing-core");
    ASSERT_TRUE(isolated.IsValid());
    std::error_code error;
    const auto copiedHost = isolated.File("Host.exe");
    ASSERT_TRUE(std::filesystem::copy_file(executable, copiedHost, error)) << error.message();
    std::string reason;
    EXPECT_FALSE(renderer::ValidateGraphicsRuntimePackage(copiedHost, reason));
    EXPECT_NE(reason.find("D3D12Core.dll"), std::string::npos) << reason;
}

/// @brief Sky cache captures first signature and reuses unchanged sky.
TEST_F(GraphicsStandaloneTest, SkyCacheCapturesFirstSignatureAndReusesUnchangedSky)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    EXPECT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
    EXPECT_FALSE(environment.ConsumeDirty(signature, 0.5f, 2));
    EXPECT_FALSE(environment.ConsumeDirty(signature, 100.0f, 3));
    environment.MarkDirty();
    EXPECT_TRUE(environment.ConsumeDirty(signature, 100.0f, 4));
    EXPECT_FALSE(environment.ConsumeDirty(signature, 101.0f, 5));
}

/// @brief Sky cache captures only once across cameras in one frame.
TEST_F(GraphicsStandaloneTest, SkyCacheCapturesOnlyOnceAcrossCamerasInOneFrame)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    signature.cloudEnabled = true;
    ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
    signature.capturePosition = {100.0f, 0.0f, 0.0f};
    EXPECT_FALSE(environment.ConsumeDirty(signature, 1.0f, 1));
    EXPECT_TRUE(environment.ConsumeDirty(signature, 1.0f, 2));
    signature.capturePosition = {200.0f, 0.0f, 0.0f};
    EXPECT_FALSE(environment.ConsumeDirty(signature, 2.0f, 2));
    EXPECT_TRUE(environment.ConsumeDirty(signature, 2.0f, 3));
}

/// @brief Sky cache cloud configuration changes capture without waiting.
TEST_F(GraphicsStandaloneTest, SkyCacheCloudConfigurationChangesCaptureWithoutWaiting)
{
    using CloudVectorMember = math::Vector4 renderer::RenderCloudConstants::*;
    using VectorScalarMember = float math::Vector4::*;
    const std::array<CloudVectorMember, 11> vectorMembers{{
        &renderer::RenderCloudConstants::cloudLayer,
        &renderer::RenderCloudConstants::cloudNoise,
        &renderer::RenderCloudConstants::cloudWind,
        &renderer::RenderCloudConstants::cloudLighting,
        &renderer::RenderCloudConstants::cloudAlbedo,
        &renderer::RenderCloudConstants::cloudWeather,
        &renderer::RenderCloudConstants::cloudShading,
        &renderer::RenderCloudConstants::cloudProfile,
        &renderer::RenderCloudConstants::cloudRange,
        &renderer::RenderCloudConstants::cloudSunTint,
        &renderer::RenderCloudConstants::cloudAmbTint
    }};
    const std::array<VectorScalarMember, 4> scalarMembers{{
        &math::Vector4::x, &math::Vector4::y, &math::Vector4::z, &math::Vector4::w
    }};
    size_t checkedCount = 0;
    for (size_t vectorIndex = 0; vectorIndex < vectorMembers.size(); ++vectorIndex) {
        for (size_t scalarIndex = 0; scalarIndex < scalarMembers.size(); ++scalarIndex) {
            // cloudNoise.z はシミュレーション時刻で、即時更新する編集パラメータではない。
            if (vectorMembers[vectorIndex] == &renderer::RenderCloudConstants::cloudNoise
                && scalarMembers[scalarIndex] == &math::Vector4::z) continue;
            SCOPED_TRACE("cloud vector=" + std::to_string(vectorIndex)
                + " scalar=" + std::to_string(scalarIndex));
            renderer::EnvironmentResources environment;
            renderer::EnvironmentResources::SkySignature signature;
            signature.cloudEnabled = true;
            ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
            (signature.cloud.*vectorMembers[vectorIndex]).*scalarMembers[scalarIndex] = 0.01f;
            EXPECT_TRUE(environment.ConsumeDirty(signature, 0.001f, 2));
            EXPECT_FALSE(environment.ConsumeDirty(signature, 1.0f, 3));
            ++checkedCount;
        }
    }
    EXPECT_EQ(checkedCount, 43u);
}

/// @brief Sky cache cloud enable and disable capture immediately.
TEST_F(GraphicsStandaloneTest, SkyCacheCloudEnableAndDisableCaptureImmediately)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
    signature.cloudEnabled = true;
    EXPECT_TRUE(environment.ConsumeDirty(signature, 0.001f, 2));
    signature.cloudEnabled = false;
    EXPECT_TRUE(environment.ConsumeDirty(signature, 0.002f, 3));
    signature.cloud.cloudLayer.x = 10.0f;
    signature.cloud.cloudNoise.z = 10.0f;
    signature.capturePosition.x = 100.0f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 1.0f, 4));
}

/// @brief Sky cache coalesces animated cloud density and coverage.
TEST_F(GraphicsStandaloneTest, SkyCacheCoalescesAnimatedCloudDensityAndCoverage)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    signature.cloudEnabled = true;
    ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1, true));
    signature.cloud.cloudLayer.z = 0.4f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 0.016f, 2, true));
    signature.cloud.cloudLayer.w = 0.6f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 0.032f, 3, true));
    EXPECT_TRUE(environment.ConsumeDirty(signature, 0.033f, 4, true));
    EXPECT_FALSE(environment.ConsumeDirty(signature, 0.034f, 5, true));
    signature.cloudEnabled = false;
    EXPECT_TRUE(environment.ConsumeDirty(signature, 0.035f, 6, true));
}

/// @brief Sky cache moving clouds wait half a second for wind or evolution.
TEST_F(GraphicsStandaloneTest, SkyCacheMovingCloudsWaitHalfASecondForWindOrEvolution)
{
    for (const bool useWind : {false, true}) {
        SCOPED_TRACE(useWind);
        renderer::EnvironmentResources environment;
        renderer::EnvironmentResources::SkySignature signature;
        signature.cloudEnabled = true;
        if (useWind) {
            signature.cloud.cloudWind.y = 1.0f;
        } else {
            signature.cloud.cloudWeather.w = 1.0f;
        }
        ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
        signature.cloud.cloudNoise.z = 1.0f;
        EXPECT_FALSE(environment.ConsumeDirty(signature, 0.499f, 2));
        EXPECT_TRUE(environment.ConsumeDirty(signature, 0.5f, 3));
        EXPECT_FALSE(environment.ConsumeDirty(signature, 0.75f, 4));
        signature.cloud.cloudNoise.z = 2.0f;
        EXPECT_FALSE(environment.ConsumeDirty(signature, 0.999f, 5));
        EXPECT_TRUE(environment.ConsumeDirty(signature, 1.0f, 6));
    }
}

/// @brief Sky cache paused cloud time uses real elapsed seconds and capture anchor.
TEST_F(GraphicsStandaloneTest, SkyCachePausedCloudTimeUsesRealElapsedSecondsAndCaptureAnchor)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    signature.cloudEnabled = true;
    signature.cloud.cloudWind.y = 1.0f;
    signature.cloud.cloudNoise.z = 8.0f;
    ASSERT_TRUE(environment.ConsumeDirty(signature, 10.0f, 1));
    signature.capturePosition.x = 49.0f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 10.25f, 2));
    signature.capturePosition.x = 50.0f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 10.499f, 3));
    EXPECT_TRUE(environment.ConsumeDirty(signature, 10.5f, 4));
    EXPECT_FALSE(environment.ConsumeDirty(signature, 11.0f, 5));
    signature.capturePosition.x = 60.0f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 11.1f, 6));
    signature.capturePosition.x = 100.0f;
    EXPECT_TRUE(environment.ConsumeDirty(signature, 11.2f, 7));
}

/// @brief Sky cache static clouds ignore simulation time changes.
TEST_F(GraphicsStandaloneTest, SkyCacheStaticCloudsIgnoreSimulationTimeChanges)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    signature.cloudEnabled = true;
    ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
    signature.cloud.cloudNoise.z = 1.0f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 0.5f, 2));
    signature.cloud.cloudNoise.z = 100.0f;
    EXPECT_FALSE(environment.ConsumeDirty(signature, 100.0f, 3));
}

/// @brief Sky cache sun and atmosphere changes wait thirty three milliseconds.
TEST_F(GraphicsStandaloneTest, SkyCacheSunAndAtmosphereChangesWaitThirtyThreeMilliseconds)
{
    using Signature = renderer::EnvironmentResources::SkySignature;
    using ChangeSignature = void (*)(Signature&);
    const std::array<ChangeSignature, 11> changes{{
        [](Signature& signature) { signature.sunDirection = {1.0f, 0.0f, 0.0f}; },
        [](Signature& signature) { signature.rayleigh.x += 0.01f; },
        [](Signature& signature) { signature.mieScattering += 0.01f; },
        [](Signature& signature) { signature.skyScatterIntensity += 0.01f; },
        [](Signature& signature) { signature.mieG += 0.01f; },
        [](Signature& signature) { signature.planetRadius += 0.01f; },
        [](Signature& signature) { signature.atmosphereRadius += 0.01f; },
        [](Signature& signature) { signature.lightColor.x += 0.01f; },
        [](Signature& signature) { signature.ambientColor.x += 0.01f; },
        [](Signature& signature) { signature.skyDimmer += 0.01f; },
        [](Signature& signature) { ++signature.shaderVersion; }
    }};
    for (size_t index = 0; index < changes.size(); ++index) {
        SCOPED_TRACE(index);
        renderer::EnvironmentResources environment;
        Signature signature;
        ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
        changes[index](signature);
        EXPECT_FALSE(environment.ConsumeDirty(signature, 0.032f, 2));
        EXPECT_TRUE(environment.ConsumeDirty(signature, 0.033f, 3));
        EXPECT_FALSE(environment.ConsumeDirty(signature, 1.0f, 4));
    }
}

/// @brief Sky cache sun motion accumulates from last capture.
TEST_F(GraphicsStandaloneTest, SkyCacheSunMotionAccumulatesFromLastCapture)
{
    renderer::EnvironmentResources environment;
    renderer::EnvironmentResources::SkySignature signature;
    ASSERT_TRUE(environment.ConsumeDirty(signature, 0.0f, 1));
    signature.sunDirection = math::Vector3{0.01f, -1.0f, 0.0f}.Normalized();
    EXPECT_FALSE(environment.ConsumeDirty(signature, 1.0f, 2));
    signature.sunDirection = math::Vector3{0.02f, -1.0f, 0.0f}.Normalized();
    EXPECT_FALSE(environment.ConsumeDirty(signature, 2.0f, 3));
    signature.sunDirection = math::Vector3{0.03f, -1.0f, 0.0f}.Normalized();
    EXPECT_TRUE(environment.ConsumeDirty(signature, 3.0f, 4));
}

/// @brief Forward and deferred are available without engine.
TEST_F(GraphicsStandaloneTest, ForwardAndDeferredAreAvailableWithoutEngine)
{
    EXPECT_EQ(GetModuleHandleW(L"FBZZEngine.dll"), nullptr);
    EXPECT_EQ(GetModuleHandleW(L"FBZZPhysics.dll"), nullptr);
    EXPECT_EQ(GetModuleHandleW(L"FBZZFluid.dll"), nullptr);
    for (const auto path : {renderer::OpaqueRenderPath::FORWARD, renderer::OpaqueRenderPath::DEFERRED}) {
        renderer::RenderPipeline pipeline;
        renderer::BuildGeometryPreparation(pipeline, true);
        renderer::BuildGeometryPipeline(pipeline, {path});
        const auto names = pipeline.RegisteredPassNames();
        EXPECT_NE(std::find(names.begin(), names.end(), "Shadow"), names.end());
        const bool deferred = path == renderer::OpaqueRenderPath::DEFERRED;
        EXPECT_EQ(std::find(names.begin(), names.end(), "DeferredLighting") != names.end(), deferred);
        EXPECT_EQ(std::find(names.begin(), names.end(), "ForwardOpaque") != names.end(), !deferred);
    }
}

/// @brief Snapshot owns effect and lighting values.
TEST_F(GraphicsStandaloneTest, SnapshotOwnsEffectAndLightingValues)
{
    renderer::RenderInputs source;
    auto lighting = std::make_shared<renderer::RenderLightingInput>();
    lighting->punctualLights.emplace_back().intensity = 4;
    source.EditView().lighting = lighting;
    source.EditView().particles.emplace_back().runtime.particles.emplace_back().position = {1, 2, 3};
    source.EditView().customPost.emplace_back().parameters = {12, 34};
    const renderer::RenderInputs snapshot = source;
    source.EditView().lighting.reset();
    source.EditView().particles.clear();
    source.EditView().customPost[0].parameters[0] = 99;
    ASSERT_EQ(snapshot.View().lighting.get(), lighting.get());
    EXPECT_FLOAT_EQ(snapshot.View().lighting->punctualLights[0].intensity, 4);
    EXPECT_VEC3_NEAR(snapshot.View().particles[0].runtime.particles[0].position, (math::Vector3{1, 2, 3}), 0.0f);
    EXPECT_EQ(snapshot.View().customPost[0].parameters[0], 12);
}

/// @brief Meshlet draw eligibility keeps unsupported geometry on indexed path.
TEST_F(GraphicsStandaloneTest, MeshletDrawEligibilityKeepsUnsupportedGeometryOnIndexedPath)
{
    renderer::RenderMeshItem item;
    item.EditGeometry().vertexBuffer = {1, 1};
    item.EditGeometry().indexBuffer = {2, 1};
    item.EditGeometry().vertexCount = 10000;
    item.EditGeometry().indexCount = 8192u * 3u;
    item.EditGeometry().vertexStride = sizeof(renderer::Vertex);
    item.material.valid = true;
    item.material.capabilities.blend = renderer::BlendMode::OPAQUE_BLEND;
    item.material.capabilities.gbufferEquivalentShader = true;
    item.material.shaderCapabilities.vertex = renderer::ShaderVertexContract::STANDARD_SURFACE;
    item.material.shaderCapabilities.surface = renderer::ShaderSurfaceContract::STANDARD_PBR;
    item.material.shaderCapabilities.opacity = renderer::ShaderOpacityContract::ALPHA_CLIP;
    item.material.shaderCapabilities.variants = renderer::ShaderVariantSet::STANDARD_SURFACE;

    EXPECT_TRUE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::GBUFFER));
    EXPECT_TRUE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::SHADOW));
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, true, renderer::MeshletDrawPass::GBUFFER));

    item.EditGeometry().deformedVertexBuffer = {3, 1};
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::GBUFFER));
    item.EditGeometry().deformedVertexBuffer = {};

    item.material.alphaCutoff = 0.5f;
    EXPECT_TRUE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::GBUFFER));
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::SHADOW));
    item.material.alphaCutoff = 0.0f;

    item.material.shaderCapabilities.surface = renderer::ShaderSurfaceContract::UNLIT;
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::GBUFFER));
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::SHADOW));
    item.material.shaderCapabilities.surface = renderer::ShaderSurfaceContract::STANDARD_PBR;

    item.EditGeometry().vertexStride -= sizeof(uint32_t);
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::GBUFFER));
    EXPECT_TRUE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::SHADOW));
    item.EditGeometry().vertexPositionOffset = sizeof(uint32_t);
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::SHADOW));
    item.EditGeometry().vertexPositionOffset = 0;
    item.EditGeometry().vertexStride = sizeof(renderer::Vertex);

    item.EditGeometry().indexCount -= 3u;
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::GBUFFER));
    EXPECT_FALSE(renderer::IsMeshletDrawCandidate(item, false, renderer::MeshletDrawPass::SHADOW));
}

}
}
