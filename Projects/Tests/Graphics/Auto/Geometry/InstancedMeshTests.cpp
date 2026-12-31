/// @file    InstancedMeshTests.cpp
/// @brief   DX12 resident-instance rendering parity, masked shadows and native CPU/GPU measurements.
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <TestKit/TestKit.hpp>
#include <TestKit/Graphics/ValidationMessages.hpp>
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/PassRunFixture.hpp"
#include <TestKit/Support/TempDir.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Logger/ILogSink.hpp>
#include <Core/Util/EnvironmentVariable.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowPass.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Diagnostics/RenderDebugSnapshot.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/LightConstantsCB.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>

namespace fbzz::tests {
namespace {
namespace r=renderer;
std::filesystem::path ResolveInstanceShader(const std::filesystem::path& requested)
{
    const auto path = requested.generic_string();
    constexpr std::string_view prefix = "Assets/Shaders/";
    return path.starts_with(prefix) ? std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)/path.substr(prefix.size()) : requested;
}
struct InstanceMaterial {
    math::Vector4 albedo{0.2f,0.6f,0.25f,1};
    float metallic=0,roughness=0.65f,normalStrength=1,occlusionStrength=1;
    math::Vector3 emission{};
    float emissionScale = 0;
    math::Vector2 tiling{1,1},offset{};
    float cutoff = 0.5f;
    std::array<float, 3> padding{};
    uint32_t textureMask = 1;
    std::array<float, 3> padding1{};
};
static_assert(sizeof(InstanceMaterial)==96);
struct InstanceMeasurement {
    std::string mode;
    uint32_t count = 0;
    std::vector<double> cpu, gpu;
    uint32_t draws = 0;
    uint64_t uploadBytes = 0;
};
double Percentile(std::vector<double> values,double fraction)
{
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    return values[static_cast<size_t>(fraction*static_cast<double>(values.size()-1))];
}
} /// @note namespace

class InstancedMeshTest : public testkit::Fixture,private core::ILogSink {
protected:
    void SetUp() override
    {
        Fixture::SetUp();
        core::Logger::AddSink(this);
        m_com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_com));
        m_window=CreateWindowExW(0,L"STATIC",L"Instanced Mesh GPU",WS_POPUP,0,0,128,128,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        ASSERT_NE(m_window,nullptr);
        m_bundle = r::CreateRenderer(r::RendererBackend::DX12, m_window, 128, 128);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        m_bundle.renderer->SetVSync(false);
        r::SetShaderPathResolver(ResolveInstanceShader);
        m_resources=std::make_unique<r::ResourceManager>(*m_bundle.renderer);
        auto& resources=*m_resources;
        m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().frameCB=resources.Buffers().CreateConstant(sizeof(r::PerFrameCB));
        m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().objectCB=resources.Buffers().CreateConstant(sizeof(r::PerObjectCB));
        m_viewRes.advancedGraphicsCB=resources.Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
        r::AdvancedGraphicsCB advanced{};
        resources.Update(m_viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
        // 本番の GBuffer のパスは、配置物を描く前に光の定数を書く。書いていない定数を渡した描画は捨てられる。
        const r::LightConstantsCB light{};
        resources.Update(resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>().lightCB, &light, sizeof(light));
        resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader=resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
        resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowShader=resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/ShadowMap.hlsl");
        m_copy=resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
        m_copyState=resources.Pipelines().Create({r::RasterizerMode::SOLID_NOCULL,r::BlendMode::OPAQUE_BLEND,r::DepthMode::DEPTH_OFF});
        const auto root=std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT), shaderRoot=m_temp.File("Shaders");
        std::error_code error;
        std::filesystem::create_directories(shaderRoot, error);
        ASSERT_FALSE(error);
        for (const auto* name : {"Common","Platform"}) {
            std::filesystem::copy(root / name, shaderRoot / name, std::filesystem::copy_options::recursive, error);
            ASSERT_FALSE(error);
        }
        std::filesystem::copy_file(root.parent_path().parent_path() / "Projects/Tests/Graphics/Fixtures/MeshletDepthRead.hlsl", shaderRoot / "Depth.hlsl", error);
        ASSERT_FALSE(error);
        m_readDepth=resources.Shaders().Load((shaderRoot/"Depth.hlsl").generic_string());
        std::array<uint8_t,64> checker{};
        for (uint32_t y=0;y<4;++y) for (uint32_t x=0;x<4;++x) {
                const size_t i = (y * 4 + x) * 4;
                checker[i] = checker[i + 1] = checker[i + 2] = 255;
                checker[i + 3] = (x + y) % 2 ? 255 : 0;
        }
        m_checker=resources.Textures().Create(checker.data(),4,4);
        Resize(128,128);
        ASSERT_TRUE(m_target && m_shadow && m_readback && resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader && resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowShader && m_copy && m_readDepth && m_checker);
        m_camera.m_projection = r::ProjectionMode::Orthographic;
        m_camera.m_orthoHeight = 10;
        m_camera.m_aspect = 1;
        m_camera.m_position = {0, 0, -8};
        m_camera.LookAt({0, 0, 4});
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
        r::SetShaderPathResolver(nullptr);
        core::Logger::RemoveSink(this);
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_com)) {
            CoUninitialize();
        }
        EXPECT_EQ(m_validationErrors, 0u);
        Fixture::TearDown();
    }
    void Resize(uint32_t width,uint32_t height)
    {
        auto& resources = *m_resources;
        resources.Release(m_target);
        resources.Release(m_shadow);
        resources.Release(m_readback);
        m_width = width;
        m_height = height;
        m_target=resources.RenderTargets().Create(width,height,r::CameraDepthTargetDesc(3));
        m_shadow=resources.RenderTargets().Create(width,height,{0,r::Format::RGBA16F,true,false});
        m_readback=resources.RenderTargets().Create(width,height,{1,r::Format::RGBA32F,false});
    }
    std::shared_ptr<r::RenderInputs> Scene(uint32_t count,float vertexAlpha=1)
    {
        auto scene = std::make_shared<r::RenderInputs>();
        auto data = std::make_shared<r::InstanceSetData>();
        for (uint32_t i=0;i<count;++i) {
            const float x=(static_cast<float>(i%16)-7.5f)*0.8f,y=(static_cast<float>((i/16)%16)-7.5f)*0.8f;
            const float scale=i%3==0 ? 0.5f : 1.0f;
            data->placements.push_back({i+1,{x,y,4+static_cast<float>(i/256)*0.1f},{0,0,0},{i%7==0 ? -scale : scale,scale,scale},true});
        }
        r::RenderInstanceInput input;
        input.identity = {1, ++m_identity};
        input.selected = true;
        input.localBoundsRadius = 0.5f;
        input.lodCount = 2;
        input.lodHeights = {0.07f, 0, 0, 0};
        input.data = data;
        std::array<r::Vertex,4> vertices{{{{-0.35f,-0.35f,0},{0,0,-1},{1,0,0},{0,0}},{{-0.35f,0.35f,0},{0,0,-1},{1,0,0},{0,1}},{{0.35f,0.35f,0},{0,0,-1},{1,0,0},{1,1}},{{0.35f,-0.35f,0},{0,0,-1},{1,0,0},{1,0}}}};
        for (auto& value : vertices) value.color.w=vertexAlpha;
        const std::array<uint32_t,6> indices{0,1,2,0,2,3};
        r::RenderMeshItem mesh;
        mesh.EditGeometry().vertexBuffer = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        mesh.EditGeometry().indexBuffer = m_resources->Buffers().CreateIndex(indices.data(), 6);
        mesh.EditGeometry().vertexCount = 4;
        mesh.EditGeometry().indexCount = 6;
        mesh.material.valid = true;
        mesh.material.doubleSided = true;
        mesh.material.alphaCutoff = 0.5f;
        mesh.material.shaderCapabilities={r::ShaderVertexContract::STANDARD_SURFACE,r::ShaderSurfaceContract::STANDARD_PBR,r::ShaderOpacityContract::ALPHA_CLIP,r::ShaderVariantSet::STANDARD_SURFACE};
        mesh.material.textures[0]=m_checker;
        InstanceMaterial material;
        std::memcpy(mesh.material.gbufferParams.data(), &material, sizeof(material));
        input.parts.push_back({mesh,0});
        material.albedo = {0.45f, 0.25f, 0.1f, 1};
        material.offset = {0.25f, 0};
        material.cutoff = 0.6f;
        mesh.material.alphaCutoff = material.cutoff;
        std::memcpy(mesh.material.gbufferParams.data(), &material, sizeof(material));
        input.parts.push_back({mesh, 1});
        scene->EditView().instances.push_back(std::move(input));
        return scene;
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
    void Draw(const std::shared_ptr<r::RenderInputs>& scene,int mode,bool shadow=false,bool forward=false,const r::GpuHiZ* hierarchy=nullptr)
    {
        m_settings.geometry.gpuInstancing = mode != 0;
        m_settings.geometry.bulkInstanceGpuCulling = mode == 2 || mode == 3 || mode == 5;
        m_settings.geometry.drawMode=mode>=4 ? r::GeometryDrawMode::MESH_SHADER
            : mode==3 ? r::GeometryDrawMode::GPU_INSTANCE_INDIRECT : mode==2 ? r::GeometryDrawMode::GPU_INDIRECT : r::GeometryDrawMode::CPU;
        r::RenderViewInputs ctx{{},{*m_bundle.renderer,*m_resources,m_camera,m_settings,m_target,UINT32_MAX}};
        ctx.viewResources = &m_viewRes;
        r::RenderPassOutputs ctxOutputs;
        ctx.renderInputs = scene;
        ctx.width = m_width;
        ctx.height = m_height;
        ctx.isDeferred = true;
        ctx.taaJitterNdcX = m_jitterX;
        ctx.taaJitterNdcY = m_jitterY;
        ctx.time=m_time;
        ctx.cullMaxDistance = m_maxDistance;
        ctx.cullingBoundsPadding = m_boundsPadding;
        ctx.smallObjectScreenHeight = m_smallHeight;
        ctx.cullDistanceSpherical = m_sphericalDistance;
        ctx.cullingMask=m_cullingMask;
        ctx.frustumCullingEnabled=m_frustumCulling;
        ctx.occlusionCuller = m_occlusion;
        ctx.occlusionCullingEnabled = m_occlusion != nullptr || hierarchy != nullptr;
        // 実際のビューと同じく、判定ビュー (視錐台・遮蔽の判定のカメラ) を組み立てる。視錐台はこの錐台で判定する。影は光源の錐台で判定する。
        if (!shadow) {
            ctx.cullingView = r::MakeRenderCullingView(ctx.camera, nullptr, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
        }
        if (m_occlusion && !shadow) {
            r::PrepareViewOcclusion(r::ViewVisibility{ctx}, ctx);
            if (m_occlusionSetup) {
                m_occlusionSetup(*m_occlusion);
            }
        }
        const auto target=shadow ? m_shadow : m_target;
        m_bundle.renderer->SetRenderTarget(target, *m_resources);
        m_bundle.renderer->Clear({0, 0, 0, 0});
        if (shadow) {
            auto frame = r::MakeCameraFrameCB(m_camera, 0, 0);
            frame.projection = m_camera.GetProjectionMatrix();
            frame.viewProjection = frame.projection * frame.view;
            m_resources->Update(m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().frameCB,&frame,sizeof(frame));
            r::SubmitInstanceShadows(r::GeometryDrawParts{r::PartReader{ctx}}, ctxOutputs,math::Frustum::FromViewProjection(frame.viewProjection),m_resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().frameCB);
        } else if (forward) r::ExecuteInstanceForward(r::GeometryDrawParts{r::PartReader{ctx}}, ctxOutputs);
        else if (hierarchy) {
            EXPECT_TRUE(r::HasTerrainHiZInstanceCandidates(r::ViewVisibility{ctx}));
            r::ExecuteInstanceGBuffer(r::GeometryDrawParts{r::PartReader{ctx}}, ctxOutputs,*hierarchy);
        } else {
            r::ExecuteInstanceGBuffer(r::GeometryDrawParts{r::PartReader{ctx}}, ctxOutputs);
        }
        if (m_velocity.IsValid()) {
            // 本番と同じく、色のパスが書いた深度を読みながら、同じビューの入力で速度を描く。
            ctx.resourceRegistry.BindTarget(r::resname::HDR, m_target);
            m_bundle.renderer->SetRenderTarget(m_velocity, *m_resources);
            m_bundle.renderer->Clear({0, 0, 0, 0});
            r::ExecuteInstanceVelocity(r::GeometryDrawParts{r::PartReader{ctx}}, ctxOutputs);
        }
        m_uploadBytes = ctxOutputs.stats.instanceUploadBytes;
        m_draws = shadow ? ctxOutputs.stats.shadowDrawCalls : ctxOutputs.stats.drawCalls;
        m_stats = {};
        m_stats.totalObjects = ctxOutputs.stats.totalObjects;
        m_stats.frustumCulled = ctxOutputs.stats.frustumCulled;
        m_stats.distanceCulled = ctxOutputs.stats.distanceCulled;
        m_stats.smallObjectCulled = ctxOutputs.stats.smallObjectCulled;
        m_stats.gpuVisibilityUnknownObjects=ctxOutputs.stats.gpuVisibilityUnknownObjects;
        m_stats.occlusionCulled=ctxOutputs.stats.occlusionCulled;
    }
    std::vector<float> Read(bool shadow=false,bool depth=false)
    {
        auto& targets = m_resources->RenderTargets();
        if (depth) {
            return ReadTexture(targets.GetDepthTexture(shadow ? m_shadow : m_target), true);
        }
        return ReadTexture(targets.GetColorTexture(m_target, 0));
    }
    std::vector<float> ReadTexture(r::ResourceHandle<r::TextureTag> texture,bool depth=false)
    {
        Begin();
        auto& renderer = *m_bundle.renderer;
        renderer.SetRenderTarget(m_readback, *m_resources);
        renderer.Clear({0, 0, 0, 0});
        r::DrawCall call;
        call.shader = depth ? m_readDepth : m_copy;
        call.pipelineState = m_copyState;
        call.vertexCount = 3;
        call.textures[depth ? 7u : 5u]=texture;
        renderer.Submit(call, *m_resources);
        End();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(renderer.CaptureRenderTargetToLinearRGBA(m_readback,*m_resources,pixels,width,height));
        EXPECT_EQ(width, m_width);
        EXPECT_EQ(height, m_height);
        return pixels;
    }
    std::vector<float> Render(const std::shared_ptr<r::RenderInputs>& scene,int mode,bool shadow=false,bool depth=false)
    {
        Begin();
        Draw(scene, mode, shadow);
        End();
        return Read(shadow, depth);
    }
    /// @brief LOD 0 を赤、LOD 1 を青の、切り抜きの無い材質にする。画素の色から、どの LOD が描いたかが分かる。
    void PaintLodsInSolidColors(r::RenderInstanceInput& input)
    {
        for (auto& part : input.parts) {
            InstanceMaterial material;
            material.albedo = part.lod == 0 ? math::Vector4{LOD_COLOR, 0, 0, 1} : math::Vector4{0, 0, LOD_COLOR, 1};
            material.cutoff = 0.0f;
            material.textureMask = 0;
            part.mesh.material.alphaCutoff = 0.0f;
            part.mesh.material.textures[0] = {};
            std::memcpy(part.mesh.material.gbufferParams.data(), &material, sizeof(material));
        }
    }
    /// @brief 全部品のメッシュを、クラスターを持つ細かい格子にする。葉がわずかに揺れる材質にして、メッシュシェーダーの経路 (mode 4 と 5) で描かせる。
    /// @note 揺れを包むように境界球を広げ、LOD の境目も同じ倍率で上げる。どの配置がどの LOD になるかは変わらない。
    void UseClusteredGrid(r::RenderInstanceInput& input)
    {
        constexpr uint32_t CELLS = 24;
        constexpr float BOUNDS_SCALE = 3.0f;
        std::vector<r::Vertex> vertices;
        std::vector<uint32_t> indices;
        for (uint32_t y = 0; y <= CELLS; ++y) {
            for (uint32_t x = 0; x <= CELLS; ++x) {
                const float u = static_cast<float>(x) / CELLS;
                const float v = static_cast<float>(y) / CELLS;
                vertices.push_back({{(u - 0.5f) * 0.7f, (v - 0.5f) * 0.7f, 0.0f}, {0, 0, -1}, {1, 0, 0}, {u, v}});
                if (x == CELLS || y == CELLS) {
                    continue;
                }
                const uint32_t corner = y * (CELLS + 1u) + x;
                indices.insert(indices.end(), {corner, corner + CELLS + 1u, corner + 1u, corner + 1u, corner + CELLS + 1u, corner + CELLS + 2u});
            }
        }
        r::MeshletClusterData packed;
        ASSERT_TRUE(r::MeshletGeometryBuilder::BuildClusters(vertices, indices, packed));
        const auto cluster = std::make_shared<const r::MeshletClusterData>(std::move(packed));
        const auto vertexBuffer = m_resources->Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(r::Vertex), sizeof(r::Vertex));
        const auto indexBuffer = m_resources->Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        ASSERT_TRUE(vertexBuffer && indexBuffer);
        input.localBoundsRadius *= BOUNDS_SCALE;
        for (float& height : input.lodHeights) {
            height *= BOUNDS_SCALE;
        }
        for (auto& part : input.parts) {
            auto& geometry = part.mesh.EditGeometry();
            geometry.vertexBuffer = vertexBuffer;
            geometry.indexBuffer = indexBuffer;
            geometry.vertexCount = static_cast<uint32_t>(vertices.size());
            geometry.indexCount = static_cast<uint32_t>(indices.size());
            geometry.vertexStride = sizeof(r::Vertex);
            geometry.clusterLod = cluster;
            part.mesh.material.capabilities.gbufferEquivalentShader = true;
            const std::array<float, 3> wind{0.01f, 1.7f, -1.0f};
            std::memcpy(part.mesh.material.gbufferParams.data() + 68u, wind.data(), sizeof(wind));
        }
    }
    /// @brief 描画経路の番号 (Draw の mode) のうち、この GPU で使えるもの。
    std::vector<int> SupportedModes() const
    {
        std::vector<int> modes{0, 1};
        if (m_bundle.renderer->SupportsIndirectDraw()) {
            modes.insert(modes.end(), {2, 3});
            if (m_bundle.renderer->SupportsMeshShaders()) {
                modes.insert(modes.end(), {4, 5});
            }
        }
        return modes;
    }
    /// @brief 指定した色成分だけを持つ画素の数。
    static size_t CountPixels(const std::vector<float>& pixels, size_t channel)
    {
        size_t count = 0;
        for (size_t i = channel; i < pixels.size(); i += 4) {
            if (pixels[i] > 0.5f * LOD_COLOR) {
                ++count;
            }
        }
        return count;
    }
    void Same(const std::vector<float>& reference,const std::vector<float>& actual)
    {
        ASSERT_EQ(reference.size(), actual.size());
        ASSERT_FALSE(reference.empty());
        float maximum = 0;
        for (size_t i = 0; i < actual.size(); ++i) {
            ASSERT_TRUE(std::isfinite(actual[i]));
            maximum = std::max(maximum, std::abs(actual[i] - reference[i]));
        }
        EXPECT_LE(maximum,0.003f);
    }
    void OnLog(const core::LogEntry& entry) override
    {
        const auto message = testkit::ParseValidationMessage(entry.message);
        if (message && message->IsError()) {
            ++m_validationErrors;
            ADD_FAILURE() << entry.message;
        }
    }
    static constexpr float LOD_COLOR = 0.8f; ///< PaintLodsInSolidColors が使う色成分の値。
    static constexpr size_t RED = 0; ///< LOD 0 の色成分。
    static constexpr size_t BLUE = 2; ///< LOD 1 の色成分。
    HRESULT m_com = E_FAIL;
    HWND m_window = nullptr;
    r::RendererBundle m_bundle;
    std::unique_ptr<r::ResourceManager> m_resources;
    testkit::TempDir m_temp{"ResidentInstances"};
    r::RenderViewResources m_viewRes; ///< ビューごとの資源 (advancedGraphicsCB など)。
    r::RenderSettings m_settings{};
    r::Camera m_camera{};
    r::ResourceHandle<r::RenderTargetTag> m_target,m_shadow,m_readback;
    r::ResourceHandle<r::RenderTargetTag> m_velocity; ///< 有効なら、Draw が色のパスに続けて速度を描く先。
    r::ResourceHandle<r::ShaderTag> m_copy,m_readDepth;
    r::ResourceHandle<r::PipelineStateTag> m_copyState;
    r::ResourceHandle<r::TextureTag> m_checker;
    uint64_t m_identity = 0, m_uploadBytes = 0;
    uint32_t m_draws = 0, m_width = 128, m_height = 128, m_validationErrors = 0;
    bool m_frameOpen = false;
    float m_maxDistance = 0, m_boundsPadding = 0, m_smallHeight = 0;
    bool m_sphericalDistance = true;
    uint32_t m_cullingMask = UINT32_MAX;
    float m_time=0;
    float m_jitterX=0,m_jitterY=0;
    bool m_frustumCulling=true;
    r::RenderDebugStats m_stats;
    r::OcclusionCuller* m_occlusion=nullptr;
    std::function<void(r::OcclusionCuller&)> m_occlusionSetup;
};

/// @brief GPU culling matches individual and CPU instanced pixels across views.
TEST_F(InstancedMeshTest, GpuCullingMatchesIndividualAndCpuInstancedPixelsAcrossViews)
{
    const auto scene=Scene(130);
    for (const auto position : {math::Vector3{0,0,-8},math::Vector3{5,1,-4},math::Vector3{-5,-2,-6}}) {
        m_camera.m_position = position;
        m_camera.LookAt({0, 0, 4});
        const auto individual = Render(scene, 0);
        Same(individual, Render(scene, 1));
        Same(individual, Render(scene, 2));
        Same(individual, Render(scene, 3));
    }
}

/// @brief Clustered wind uses CPU and GPU selected placement IDs.
TEST_F(InstancedMeshTest, ClusteredWindUsesCpuAndGpuSelectedPlacementIds)
{
    if (!m_bundle.renderer->SupportsMeshShaders() || !m_bundle.renderer->SupportsIndirectDraw())
        GTEST_SKIP() << "Indirect mesh shaders unavailable";
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    constexpr uint32_t CELLS = 24;
    std::vector<r::Vertex> vertices;
    std::vector<uint32_t> indices;
    for (uint32_t y = 0; y <= CELLS; ++y) for (uint32_t x = 0; x <= CELLS; ++x) {
        const float u = static_cast<float>(x) / CELLS;
        const float v = static_cast<float>(y) / CELLS;
        vertices.push_back({{(u - 0.5f) * 0.7f, (v - 0.5f) * 0.7f, 0.0f}, {0, 0, -1}, {1, 0, 0}, {u, v}});
        if (x == CELLS || y == CELLS) {
            continue;
        }
        const uint32_t i = y * (CELLS + 1u) + x;
        indices.insert(indices.end(), {i, i + CELLS + 1u, i + 1u, i + 1u, i + CELLS + 1u, i + CELLS + 2u});
    }
    r::MeshletClusterData packed;
    ASSERT_TRUE(r::MeshletGeometryBuilder::BuildClusters(vertices, indices, packed));
    const auto cluster = std::make_shared<const r::MeshletClusterData>(std::move(packed));
    const auto vb = m_resources->Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(r::Vertex), sizeof(r::Vertex));
    const auto ib = m_resources->Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    ASSERT_TRUE(vb && ib);
    input.localBoundsRadius = 1.5f;
    input.lodHeights = {0.2f, 0, 0, 0};
    for (auto& part : input.parts) {
        auto& mesh = part.mesh;
        mesh.EditGeometry().vertexBuffer = vb;
        mesh.EditGeometry().indexBuffer = ib;
        mesh.EditGeometry().vertexCount = static_cast<uint32_t>(vertices.size());
        mesh.EditGeometry().indexCount = static_cast<uint32_t>(indices.size());
        mesh.EditGeometry().vertexStride = sizeof(r::Vertex);
        mesh.EditGeometry().clusterLod = cluster;
        mesh.material.capabilities.gbufferEquivalentShader = true;
        const std::array<float, 3> wind{0.15f, 1.7f, -1.0f};
        std::memcpy(mesh.material.gbufferParams.data() + 68u, wind.data(), sizeof(wind));
    }
    m_time = 1.4f;
    const auto reference = Render(scene, 1);
    ASSERT_TRUE(std::any_of(reference.begin(), reference.end(), [](float value) { return value > 0.1f; }));
    Same(reference, Render(scene, 4));
    EXPECT_TRUE(m_resources->Lifetime().AcquireOwnedSystem<renderer::MeshletDrawResources>().compactShader.IsValid());
    Same(reference, Render(scene, 5));
}

/// @brief Checks vegetation cell budgets lower detail without dropping placements or shadows.
TEST_F(InstancedMeshTest, VegetationCellBudgetsLowerDetailWithoutDroppingPlacementsOrShadows)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "GPU indirect draws unavailable";
    }
    constexpr uint32_t PLACEMENTS_PER_CELL = 64;
    constexpr std::array<float, 4> RED_BY_LOD{0.16f, 0.52f, 0.88f, 0.98f};
    const auto scene = Scene(2 * PLACEMENTS_PER_CELL);
    auto& input = scene->EditView().instances.front();
    auto placements = std::make_shared<r::InstanceSetData>(*input.data);
    for (uint32_t index = 0; index < placements->placements.size(); ++index) {
        auto& placement = placements->placements[index];
        const uint32_t row = (index % PLACEMENTS_PER_CELL) / 8;
        const uint32_t column = index % 8;
        const float left = index < PLACEMENTS_PER_CELL ? -4.35f : 0.85f;
        placement.position = {left + static_cast<float>(column) * 0.5f, -1.75f + static_cast<float>(row) * 0.5f, 4.0f};
        placement.scale = {0.5f, 0.5f, 0.5f};
    }
    input.data = placements;
    input.lodCount = 4;
    input.lodHeights = {0.01f, 0.005f, 0.002f, 0.0f};
    input.localBoundsRadius = 1.2f;
    input.parts.push_back({input.parts.back().mesh, 2});

    // The coarse mesh keeps its silhouette but moves in depth, making shadow LOD visible independently of color.
    const std::array<r::Vertex, 4> coarseVertices{{
        {{-0.35f, -0.35f, 1}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
        {{-0.35f, 0.35f, 1}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
        {{0.35f, 0.35f, 1}, {0, 0, -1}, {1, 0, 0}, {1, 1}},
        {{0.35f, -0.35f, 1}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
    }};
    input.parts.back().mesh.EditGeometry().vertexBuffer = m_resources->Buffers().CreateVertex(coarseVertices.data(), sizeof(coarseVertices), sizeof(r::Vertex));
    ASSERT_TRUE(input.parts.back().mesh.Geometry().vertexBuffer);
    // LOD3 uses the original depth. If the budget forces it, the caster is counted as a detailed shadow.
    input.parts.push_back({input.parts.front().mesh, 3});
    for (auto& part : input.parts) {
        InstanceMaterial material;
        material.albedo = {RED_BY_LOD[part.lod], 0.2f, 0.2f, 1.0f};
        material.cutoff = 0.0f;
        material.textureMask = 0;
        part.mesh.material.alphaCutoff = 0.0f;
        part.mesh.material.textures[0] = {};
        std::memcpy(part.mesh.material.gbufferParams.data(), &material, sizeof(material));
    }

    m_camera.m_far = 30.0f;
    const auto unbudgeted = Render(scene, 0);
    const auto unbudgetedShadow = Render(scene, 0, true, true);
    input.vegetationBudget = {true, 40, 12, 8};
    const auto budgeted = Render(scene, 0);
    Same(budgeted, Render(scene, 2));
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects, 2 * PLACEMENTS_PER_CELL);
    const auto budgetedShadow = Render(scene, 0, true, true);
    Same(budgetedShadow, Render(scene, 2, true, true));
    ASSERT_EQ(budgeted.size(), unbudgeted.size());
    ASSERT_EQ(budgetedShadow.size(), unbudgetedShadow.size());

    std::array<std::array<uint32_t, 4>, 2> lodCounts{};
    std::array<uint32_t, 2> highShadow{};
    const auto projection = m_camera.GetViewProjection();
    for (uint32_t index = 0; index < placements->placements.size(); ++index) {
        const auto clip = projection * math::Vector4{placements->placements[index].position, 1.0f};
        const auto x = static_cast<uint32_t>((0.5f + 0.5f * clip.x / clip.w) * m_width);
        const auto y = static_cast<uint32_t>((0.5f - 0.5f * clip.y / clip.w) * m_height);
        const size_t pixel = (static_cast<size_t>(y) * m_width + x) * 4;
        ASSERT_LT(pixel, budgeted.size());
        ASSERT_LT(pixel, budgetedShadow.size());
        EXPECT_NEAR(unbudgeted[pixel], RED_BY_LOD[0], 0.01f);
        const auto lod = std::find_if(RED_BY_LOD.begin(), RED_BY_LOD.end(), [&](float red) {
            return std::abs(red - budgeted[pixel]) < 0.01f;
        });
        ASSERT_NE(lod, RED_BY_LOD.end()) << "Missing color at placement " << placements->placements[index].id;
        const uint32_t cell = index / PLACEMENTS_PER_CELL;
        ++lodCounts[cell][static_cast<size_t>(lod - RED_BY_LOD.begin())];
        ASSERT_LT(budgetedShadow[pixel], 0.9999f) << "Missing shadow at placement " << placements->placements[index].id;
        ASSERT_LT(unbudgetedShadow[pixel], 0.9999f);
        if (std::abs(budgetedShadow[pixel] - unbudgetedShadow[pixel]) < 0.002f) {
            ++highShadow[cell];
        }
    }
    constexpr std::array<uint32_t, 4> EXPECTED_LOD_COUNTS{12, 28, 24, 0};
    for (const auto& counts : lodCounts) EXPECT_EQ(counts, EXPECTED_LOD_COUNTS);
    for (const auto count : highShadow) EXPECT_EQ(count, 8u);

    auto reordered = std::make_shared<r::InstanceSetData>(*placements);
    std::reverse(reordered->placements.begin(), reordered->placements.end());
    input.data = reordered;
    Same(budgeted, Render(scene, 2));
    Same(budgetedShadow, Render(scene, 2, true, true));
    input.vegetationBudget.enabled = false;
    Same(unbudgeted, Render(scene, 2));
    Same(unbudgetedShadow, Render(scene, 2, true, true));
}

/// @brief Vegetation cells keep edge overhang and reuse placements when panning.
TEST_F(InstancedMeshTest, VegetationCellsKeepEdgeOverhangAndReusePlacementsWhenPanning)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "GPU indirect draws unavailable";
    }
    constexpr uint32_t PLACEMENTS_PER_CELL = 64;
    const auto scene = Scene(2 * PLACEMENTS_PER_CELL);
    auto& input = scene->EditView().instances.front();
    input.lodCount = 1;
    input.lodHeights = {0, 0, 0, 0};
    input.parts.resize(1);
    auto placements = std::make_shared<r::InstanceSetData>(*input.data);
    for (uint32_t index = 0; index < placements->placements.size(); ++index) {
        const uint32_t slot = index % PLACEMENTS_PER_CELL;
        const float centerX = index < PLACEMENTS_PER_CELL ? 122.0f : 160.0f;
        auto& placement = placements->placements[index];
        placement.position = {centerX + (static_cast<float>(slot % 8) - 3.5f) * 0.5f,
            (static_cast<float>(slot / 8) - 3.5f) * 0.5f, 4.0f};
        placement.scale = {0.5f, 0.5f, 0.5f};
    }
    // This root lies outside the view and below the 128 m cell boundary. Its mesh extends into the view.
    auto& overhang = placements->placements.front();
    overhang.position = {127.9f, 0, 4};
    overhang.scale = {1, 1, 1};
    input.data = placements;
    m_camera.m_position = {133.05f, 0, -8};
    m_camera.LookAt({133.05f, 0, 4});
    const auto frustum = math::Frustum::FromViewProjection(m_camera.GetViewProjection());
    EXPECT_FALSE(frustum.Contains(overhang.position));
    EXPECT_TRUE(frustum.IntersectsSphere(overhang.position, input.localBoundsRadius));

    const auto nearReference = Render(scene, 2);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects, 2 * PLACEMENTS_PER_CELL);
    EXPECT_TRUE(std::any_of(nearReference.begin(), nearReference.end(), [](float value) { return value > 0.01f; }));
    input.vegetationBudget.enabled = true;
    Same(nearReference, Render(scene, 2));
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects, PLACEMENTS_PER_CELL);
    EXPECT_EQ(m_stats.frustumCulled, PLACEMENTS_PER_CELL);

    m_camera.m_position.x = 160.0f;
    m_camera.LookAt({160, 0, 4});
    const auto farBudgeted = Render(scene, 2);
    EXPECT_EQ(m_uploadBytes, 0u);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects, PLACEMENTS_PER_CELL);
    EXPECT_EQ(m_stats.frustumCulled, PLACEMENTS_PER_CELL);
    EXPECT_NE(farBudgeted, nearReference);
    input.vegetationBudget.enabled = false;
    Same(farBudgeted, Render(scene, 2));
}

/// @brief GPU visibility batch preserves materials and interleaved CPU sets.
TEST_F(InstancedMeshTest, GpuVisibilityBatchPreservesMaterialsAndInterleavedCpuSets)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "GPU indirect draws unavailable";
    }
    const auto scene=std::make_shared<r::RenderInputs>();
    const auto append=[&](uint32_t count,float x,const math::Vector4& color) {
        auto sourceScene=Scene(count);
        auto input=std::move(sourceScene->EditView().instances.front());
        auto placements=std::make_shared<r::InstanceSetData>(*input.data);
        for (size_t i=0;i<placements->placements.size();++i) {
            auto& placement=placements->placements[i];
            placement.position={x+(static_cast<float>(i%8)-3.5f)*0.25f,
                (static_cast<float>(i/8)-3.5f)*0.25f,4.0f};
            placement.scale={0.25f,0.25f,0.25f};
        }
        input.data=placements;
        InstanceMaterial material;
        material.albedo=color;
        material.cutoff=0.0f;
        material.textureMask=0;
        for (auto& part : input.parts) {
            part.mesh.material.alphaCutoff=0.0f;
            std::memcpy(part.mesh.material.gbufferParams.data(),&material,sizeof(material));
        }
        scene->EditView().instances.push_back(std::move(input));
    };
    append(64,-3.0f,{1,0.2f,0.2f,1});
    append(4,0.0f,{0.2f,1,0.2f,1});
    append(64,3.0f,{0.2f,0.2f,1,1});

    const auto reference=Render(scene,0);
    const auto batched=Render(scene,2);
    EXPECT_EQ(m_stats.totalObjects,132);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,128);
    Same(reference,batched);

    const auto referenceShadow=Render(scene,0,true,true);
    Same(referenceShadow,Render(scene,2,true,true));
}

/// @brief Current view occlusion matches CPU and indirect without suppressing shadows or reappearing instances.
TEST_F(InstancedMeshTest, CurrentViewOcclusionMatchesCpuAndIndirectWithoutSuppressingShadowsOrReappearingInstances)
{
    const auto scene=Scene(256);
    const auto baseline=Render(scene,1);
    const auto shadow=Render(scene,2,true,true);
    r::OcclusionCuller culler;
    culler.Reset(m_camera);
    ASSERT_TRUE(culler.TestAndRaster({0,0,-2},3.5f,3.0f));
    m_occlusionSetup = [](auto& depth) { depth.TestAndRaster({0, 0, -2}, 3.5f, 3.0f); };
    m_occlusion=&culler;
    const auto cpu=Render(scene,1);
    EXPECT_GT(m_stats.occlusionCulled,0);
    EXPECT_LT(m_stats.occlusionCulled,256);
    Same(cpu,Render(scene,2));
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,256);
    Same(shadow,Render(scene,2,true,true));
    m_occlusionSetup={};
    culler.Reset(m_camera);
    Same(baseline,Render(scene,2));
    m_occlusion=nullptr;
}
/// @brief 地形の裏の植生セルは GPU に渡さず、深度が消えたビューでは再び描く。
TEST_F(InstancedMeshTest, VegetationCellsBehindOccluderAreRemovedBeforeIndirectDispatch)
{
    const auto scene = Scene(256);
    auto& input = scene->EditView().instances.front();
    auto data = std::make_shared<r::InstanceSetData>(*input.data);
    for (size_t index = 0; index < data->placements.size(); ++index) {
        data->placements[index].position = {index < 128 ? -2.0f : 2.0f, 0.0f, 4.0f};
    }
    input.data = data;
    r::OcclusionCuller culler;
    m_occlusion = &culler;
    for (bool enableBudget : {false, true}) {
        SCOPED_TRACE(enableBudget);
        input.vegetationBudget.enabled = enableBudget;
        const auto visible = Render(scene, 2);
        m_occlusionSetup = [](auto& depth) {
            depth.RasterQuad({-4, 3, -1}, {-1, 3, -1}, {-1, -3, -1}, {-4, -3, -1});
        };
        const auto cpu = Render(scene, 1);
        ASSERT_EQ(m_stats.occlusionCulled, 128);
        Same(cpu, Render(scene, 2));
        EXPECT_EQ(m_stats.occlusionCulled, 128);
        EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects, 128);
        m_occlusionSetup = {};
        Same(visible, Render(scene, 2));
        EXPECT_EQ(m_stats.occlusionCulled, 0);
    }
    m_occlusion = nullptr;
}

/// @brief Directional cascade batch matches four independent masked wind shadows.
TEST_F(InstancedMeshTest, DirectionalCascadeBatchMatchesFourIndependentMaskedWindShadows)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "GPU indirect draws unavailable";
    }
    constexpr uint32_t CASCADE_COUNT = 4;
    constexpr uint32_t PLACEMENTS_PER_CASCADE = 36;
    const std::array<float, CASCADE_COUNT> centers{-12.0f, -4.0f, 4.0f, 12.0f};
    const auto scene = Scene(CASCADE_COUNT * PLACEMENTS_PER_CASCADE, 0.8f);
    auto& input = scene->EditView().instances.front();
    input.localBoundsRadius = 0.9f;
    auto placements = std::make_shared<r::InstanceSetData>(*input.data);
    for (uint32_t i = 0; i < placements->placements.size(); ++i) {
        auto& placement = placements->placements[i];
        const uint32_t tile = i / PLACEMENTS_PER_CASCADE;
        const uint32_t cell = i % PLACEMENTS_PER_CASCADE;
        placement.position = {centers[tile] + (static_cast<float>(cell % 6) - 2.5f) * 0.55f,
            (static_cast<float>(cell / 6) - 2.5f) * 0.55f, 4.0f};
        const float scale = tile == 0 || (tile >= 2 && cell % 2 == 0) ? 0.3f : 0.8f;
        placement.scale = {cell % 5 == 0 ? -scale : scale, scale, scale};
        placement.active = cell % 13 != 0;
    }
    input.data = placements;
    m_camera.m_position = {40, 0, -8};
    m_camera.LookAt({40, 0, 4});
    EXPECT_FALSE(math::Frustum::FromViewProjection(m_camera.GetViewProjection())
        .IntersectsSphere(placements->placements[1].position, 1.0f));

    const auto renderAtlas = [&](bool gpu, float time = 1.7f, bool autoBake = false, bool occlusion = false,
                                 bool useWorldTexels = false) {
        m_settings.shadow.enabled = true;
        m_settings.shadow.mapResolution = m_width;
        m_settings.geometry.gpuInstancing = gpu;
        m_settings.geometry.bulkInstanceGpuCulling = gpu;
        m_settings.geometry.drawMode = gpu ? r::GeometryDrawMode::GPU_INDIRECT : r::GeometryDrawMode::CPU;
        r::RenderViewInputs ctx{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings,
            m_target, UINT32_MAX}};
        ctx.viewResources = &m_viewRes;
        r::RenderPassOutputs ctxOutputs;
        ctx.renderInputs = scene;
        ctx.width = m_width;
        ctx.height = m_height;
        ctx.time = time;
        ctx.Lighting().shadowStrength = 1.0f;
        ctx.Lighting().shadowCascadeCount = CASCADE_COUNT;
        ctx.directionalShadowBakeEnabled = autoBake;
        ctx.occlusionCullingEnabled = occlusion;
        ctx.resourceRegistry.BindTarget(r::resname::SHADOW_MAP, m_shadow);
        for (uint32_t i = 0; i < CASCADE_COUNT; ++i) {
            r::Camera light = m_camera;
            light.m_orthoHeight = 4.0f + static_cast<float>(i) * 0.2f;
            light.m_position = {centers[i], 0.0f, -8.0f + static_cast<float>(i)};
            light.LookAt({centers[i], 0, 4});
            auto& cascade = ctx.Lighting().shadowCascades[i];
            cascade.viewProjection = light.GetViewProjection();
            cascade.view = light.GetViewMatrix();
            cascade.eyePos = light.m_position;
            cascade.frustum = math::Frustum::FromViewProjection(cascade.viewProjection);
            cascade.viewportSize = m_width / 2;
            cascade.viewportX = (i % 2) * cascade.viewportSize;
            cascade.viewportY = (i / 2) * cascade.viewportSize;
            if (useWorldTexels)
                cascade.texelWorldSize = light.m_orthoHeight / static_cast<float>(cascade.viewportSize);
        }
        Begin();
        r::ShadowPass shadowPass;
        renderer_test::ExecutePassOutsideGraph(shadowPass, ctx, ctxOutputs);
        m_draws = ctxOutputs.stats.shadowDrawCalls;
        End();
        return Read(true, true);
    };

    const auto rigid = renderAtlas(false);
    for (auto& part : input.parts) {
        const float wind[]{0.65f, 1.7f, -1.0f};
        std::memcpy(part.mesh.material.gbufferParams.data() + 68, wind, sizeof(wind));
    }
    const auto reference = renderAtlas(false);
    ASSERT_EQ(reference.size(), static_cast<size_t>(m_width) * m_height * 4);
    EXPECT_NE(reference, rigid);
    const auto actual = renderAtlas(true);
    Same(reference, actual);
    // 最初の 2 枚は異なる LOD だけが可視。GPU は空の LOD も間接引数を持つ。
    EXPECT_EQ(m_draws, CASCADE_COUNT * input.parts.size());
    std::array<uint32_t, CASCADE_COUNT> covered{};
    for (uint32_t y = 0; y < m_height; ++y)
        for (uint32_t x = 0; x < m_width; ++x)
            if (reference[(static_cast<size_t>(y) * m_width + x) * 4] < 0.9999f)
                ++covered[(y / (m_height / 2)) * 2 + x / (m_width / 2)];
    for (const auto count : covered) EXPECT_GT(count, 20u);

    EXPECT_NE(renderAtlas(false, 0.25f), reference);
    EXPECT_EQ(renderAtlas(false, 0.25f, true), rigid);
    EXPECT_EQ(renderAtlas(false, 1.7f, true), rigid);
    Same(rigid, renderAtlas(true, 0.25f, true));
    Same(rigid, renderAtlas(true, 1.7f, true));

    const auto nearEnd = [&](const std::vector<float>& atlas) { return atlas.begin() + atlas.size() / 2; };
    const auto windFirst = renderAtlas(false, 0.25f, false, false, true);
    const auto windLater = renderAtlas(false, 1.7f, false, false, true);
    ASSERT_EQ(windFirst.size(), rigid.size());
    ASSERT_EQ(windLater.size(), rigid.size());
    EXPECT_FALSE(std::equal(windFirst.begin(), nearEnd(windFirst), windLater.begin()));
    EXPECT_TRUE(std::equal(nearEnd(rigid), rigid.end(), nearEnd(windFirst)));
    EXPECT_TRUE(std::equal(nearEnd(rigid), rigid.end(), nearEnd(windLater)));
    Same(windFirst, renderAtlas(true, 0.25f, false, false, true));
    Same(windLater, renderAtlas(true, 1.7f, false, false, true));
    Same(rigid, renderAtlas(true, 0.25f, true, false, true));

    input.vegetationBudget = {true, 0, 0, 8};
    const auto budgeted = renderAtlas(false);
    EXPECT_NE(budgeted, reference);
    Same(budgeted, renderAtlas(true));
    // The near cascade tiles occupy the upper half of the atlas.
    ASSERT_EQ(budgeted.size(), reference.size());
    EXPECT_TRUE(std::equal(reference.begin(), reference.begin() + reference.size() / 2, budgeted.begin()));

    r::RenderObject occluder;
    occluder.itemCount = 1;
    occluder.colorEligible = true;
    occluder.world = math::Matrix4::TRS({centers[1], 0, 2}, math::Quaternion::Identity(), {4.5f, 4.5f, 1});
    scene->geometry.EditObjects().push_back(occluder);
    auto opaquePart = input.parts[0].mesh;
    opaquePart.material = {};
    opaquePart.material.doubleSided = true;
    scene->items.push_back(opaquePart);
    const auto occludedReference = renderAtlas(true);
    EXPECT_NE(occludedReference, budgeted);
    Same(occludedReference, renderAtlas(true, 1.7f, false, true));

    scene->geometry.EditObjects().clear();
    scene->items.clear();
    input.localBoundsRadius = 0.5f;
    input.lodCount = 4;
    input.lodHeights = {0.07f, 0.03f, 0.01f, 0.0f};
    auto rigidMesh = input.parts.front().mesh;
    rigidMesh.material.gbufferParams = {};
    rigidMesh.material.alphaCutoff = 0.0f;
    rigidMesh.material.textures[0] = {};
    input.parts.clear();
    for (uint32_t lod = 0; lod < input.lodCount; ++lod)
        input.parts.push_back({rigidMesh, lod});
    const auto placeVegetation = [&](float scaleInTexels) {
        auto scaledPlacements = std::make_shared<r::InstanceSetData>(*placements);
        for (uint32_t i = 0; i < scaledPlacements->placements.size(); ++i) {
            auto& placement = scaledPlacements->placements[i];
            const uint32_t tile = i / PLACEMENTS_PER_CASCADE;
            const uint32_t cell = i % PLACEMENTS_PER_CASCADE;
            const float texelSize = (4.0f + static_cast<float>(tile) * 0.2f) / (m_width / 2);
            const float scale = scaleInTexels * texelSize;
            // Align the smaller quads to a sample center so the reference rasterizes them.
            placement.position = {centers[tile] + (4.0f * static_cast<float>(cell % 6) - 9.5f) * texelSize,
                (4.0f * static_cast<float>(cell / 6) - 9.5f) * texelSize, 4.0f};
            placement.scale = {scale, scale, scale};
            placement.active = true;
        }
        input.data = scaledPlacements;
    };
    const auto expectFarReduction = [&] {
        input.vegetationBudget = {};
        const auto full = renderAtlas(false, 0.0f, false, false, true);
        ASSERT_EQ(full.size(), rigid.size());
        EXPECT_TRUE(std::any_of(full.begin(), nearEnd(full), [](float depth) { return depth < 0.9999f; }));
        EXPECT_TRUE(std::any_of(nearEnd(full), full.end(), [](float depth) { return depth < 0.9999f; }));
        input.vegetationBudget = {true, 0, 0, 0};
        const auto reduced = renderAtlas(false, 0.0f, false, false, true);
        ASSERT_EQ(reduced.size(), full.size());
        EXPECT_TRUE(std::equal(full.begin(), nearEnd(full), reduced.begin()));
        EXPECT_TRUE(std::all_of(nearEnd(reduced), reduced.end(), [](float depth) { return depth >= 0.9999f; }));
        Same(reduced, renderAtlas(true, 0.0f, false, false, true));
    };
    placeVegetation(1.5f);
    expectFarReduction();

    // Make the coarsest LOD invisible to detect its selection independently of draw-call bookkeeping.
    auto& billboard = input.parts.back().mesh.material;
    InstanceMaterial transparent;
    transparent.albedo.w = 0.0f;
    transparent.textureMask = 0;
    billboard.alphaCutoff = transparent.cutoff;
    std::memcpy(billboard.gbufferParams.data(), &transparent, sizeof(transparent));
    placeVegetation(6.0f);
    expectFarReduction();
}

/// @brief 影の深度が固定時・移動時とも通常描画と一致し、再利用時の提出が減る。
TEST_F(InstancedMeshTest, CachedCascadeReusesOpaquePlacementsAndRefreshesAfterMovement)
{
    const auto scene = Scene(48);
    auto& input = scene->EditView().instances.front();
    for (auto& part : input.parts) {
        auto& material = part.mesh.material;
        material.alphaCutoff = 0;
        material.gbufferParams.fill({});
        material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
    }
    auto& common = m_resources->Lifetime().AcquireOwnedSystem<r::CommonRenderResources>();
    common.depthCopyShader = m_resources->Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    common.defaultPSO = m_resources->Pipelines().Create({r::RasterizerMode::SOLID,
        r::BlendMode::OPAQUE_BLEND, r::DepthMode::DEPTH_ON});
    r::StaticShadowCacheView cache;
    cache.atlas = m_resources->RenderTargets().Create(m_width, m_height, {0, r::Format::RGBA16F, true, false});
    cache.cascadeMask = 1;
    m_settings.shadow.enabled = true;
    m_settings.shadow.mapResolution = m_width;
    m_settings.geometry.gpuInstancing = true;
    int triangles = 0;
    const auto render = [&](bool cached, uint32_t expectedUpdates) {
        r::RenderViewInputs ctx{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings, m_target, UINT32_MAX}};
        ctx.viewResources = &m_viewRes;
        ctx.renderInputs = scene;
        ctx.Lighting().shadowCascadeCount = 1;
        ctx.resourceRegistry.BindTarget(r::resname::SHADOW_MAP, m_shadow);
        auto& view = ctx.Lighting().shadowCascades[0];
        view.view = m_camera.GetViewMatrix();
        view.viewProjection = m_camera.GetViewProjection();
        view.frustum = math::Frustum::FromViewProjection(view.viewProjection);
        view.eyePos = m_camera.m_position;
        view.viewportSize = m_width;
        if (cached) {
            ctx.staticShadowCache = cache;
            ctx.resourceRegistry.BindTarget(r::resname::STATIC_SHADOW_MAP, cache.atlas);
        }
        r::RenderPassOutputs outputs;
        r::SeedStaticShadowKeys(ctx, outputs);
        Begin();
        r::ShadowPass pass;
        renderer_test::ExecutePassOutsideGraph(pass, ctx, outputs);
        End();
        triangles = outputs.stats.shadowTriangleCount;
        if (cached) {
            EXPECT_EQ(outputs.staticShadowCache.updateMask, expectedUpdates);
            cache.contentKeys = outputs.staticShadowCache.contentKeys;
            cache.reuseMask = outputs.staticShadowCache.readyMask;
        }
        return Read(true, true);
    };
    const auto original = render(false, 0);
    const int liveTriangles = triangles;
    ASSERT_GT(liveTriangles, 1);
    Same(original, render(true, 1));
    Same(original, render(true, 0));
    EXPECT_LT(triangles, liveTriangles);
    input.world.m[0][3] += 1.0f;
    const auto moved = render(false, 0);
    EXPECT_NE(moved, original);
    Same(moved, render(true, 1));
    // エンジン既定のアルファカットを持つ固定の看板も再利用する。UV が変われば再生成する。
    const auto setCutout = [&](float offset) {
        for (auto& part : input.parts) {
            InstanceMaterial constants;
            constants.offset.x = offset;
            auto& material = part.mesh.material;
            material.alphaCutoff = constants.cutoff;
            material.shaderCapabilities.opacity = r::ShaderOpacityContract::ALPHA_CLIP;
            std::memcpy(material.gbufferParams.data(), &constants, sizeof(constants));
        }
    };
    setCutout(0.0f);
    const auto cutout = render(false, 0);
    EXPECT_NE(cutout, moved);
    Same(cutout, render(true, 1));
    Same(cutout, render(true, 0));
    EXPECT_LT(triangles, liveTriangles);
    setCutout(0.125f);
    const auto shifted = render(false, 0);
    Same(shifted, render(true, 1));
    m_resources->Release(cache.atlas);
}

/// @brief Conflicting instance identity keeps both shapes in one shadow batch.
TEST_F(InstancedMeshTest, ConflictingInstanceIdentityKeepsBothShapesInOneShadowBatch)
{
    const auto scene = Scene(64);
    auto& first = scene->EditView().instances.front();
    auto second = first;
    first.world.m[0][3] = -2.0f;
    second.world.m[0][3] = 2.0f;
    scene->EditView().instances.push_back(second);
    m_settings.shadow.enabled = true;
    m_settings.geometry.gpuInstancing = false;
    const auto render = [&] {
        r::RenderViewInputs ctx{{}, {*m_bundle.renderer, *m_resources, m_camera, m_settings,
            m_target, UINT32_MAX}};
        ctx.viewResources = &m_viewRes;
        r::RenderPassOutputs ctxOutputs;
        ctx.renderInputs = scene;
        ctx.Lighting().shadowCascadeCount = 1;
        ctx.resourceRegistry.BindTarget(r::resname::SHADOW_MAP, m_shadow);
        auto& view = ctx.Lighting().shadowCascades[0];
        view.view = m_camera.GetViewMatrix();
        view.viewProjection = m_camera.GetViewProjection();
        view.frustum = math::Frustum::FromViewProjection(view.viewProjection);
        view.eyePos = m_camera.m_position;
        view.viewportSize = m_width;
        Begin();
        r::ShadowPass shadowPass;
        renderer_test::ExecutePassOutsideGraph(shadowPass, ctx, ctxOutputs);
        End();
        return Read(true, true);
    };
    const auto conflicting = render();
    scene->EditView().instances[1].identity[1] += 1;
    const auto independent = render();
    Same(independent, conflicting);
    scene->EditView().instances.pop_back();
    EXPECT_NE(independent, render());
}

/// @brief GPU occlusion rows follow projection changes and invalid views fail open.
TEST_F(InstancedMeshTest, GpuOcclusionRowsFollowProjectionChangesAndInvalidViewsFailOpen)
{
    const auto scene=Scene(256);
    r::OcclusionCuller culler;
    for (const auto projection : {r::ProjectionMode::Orthographic,r::ProjectionMode::Perspective}) {
        m_camera.m_projection = projection;
        m_camera.m_far = 100;
        for (const auto position : {math::Vector3{0,0,-8},math::Vector3{3,1,-8}}) {
            m_camera.m_position = position;
            m_camera.LookAt({0, 0, 4});
            m_occlusion=nullptr;
            const auto baseline=Render(scene,1);
            culler.Reset(m_camera);
            ASSERT_TRUE(culler.TestAndRaster({0,0,-2},3.5f,3.0f));
            m_occlusionSetup = [](auto& depth) { depth.TestAndRaster({0, 0, -2}, 3.5f, 3.0f); };
            m_occlusion=&culler;
            const auto cpu=Render(scene,1);
            EXPECT_GT(m_stats.occlusionCulled,0);
            Same(cpu,Render(scene,2));
            EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,256);
            EXPECT_EQ(m_stats.occlusionCulled,0);
            EXPECT_EQ(m_uploadBytes,0u);
            auto invalid = m_camera;
            invalid.m_far = invalid.m_near;
            culler.Reset(invalid);
            m_occlusionSetup = [&](auto& depth) { depth.Reset(invalid); };
            Same(baseline,Render(scene,2));
        }
    }
    m_occlusion=nullptr;
}

/// @brief Current GPU depth hi Z rejects covered instances and keeps holes and foreground.
TEST_F(InstancedMeshTest, CurrentGpuDepthHiZRejectsCoveredInstancesAndKeepsHolesAndForeground)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "GPU indirect draws unavailable";
    }
    r::OcclusionCuller culler;
    m_occlusion=&culler;
    Resize(127,125);
    m_camera.m_aspect=127.0f/125.0f;
    m_camera.m_far=100.0f;
    m_jitterX=0.011f;
    m_jitterY=-0.009f;

    const auto occluder=Scene(1);
    auto terrainPlacements=std::make_shared<r::InstanceSetData>(*occluder->EditView().instances[0].data);
    terrainPlacements->placements[0]={1,{-1,0,0},{},{5,8,1},true};
    occluder->EditView().instances[0].data=terrainPlacements;
    InstanceMaterial opaque;
    opaque.cutoff=0;
    opaque.textureMask=0;
    for (auto& part : occluder->EditView().instances[0].parts) {
        part.mesh.material.alphaCutoff=0;
        std::memcpy(part.mesh.material.gbufferParams.data(),&opaque,sizeof(opaque));
    }

    const auto scene=Scene(64);
    auto placements=std::make_shared<r::InstanceSetData>(*scene->EditView().instances[0].data);
    for (auto& placement : placements->placements) placement.active=false;
    placements->placements[0]={1,{-1,-0.75f,4},{},{1,1,1},true};
    placements->placements[1]={2,{0.9f,-0.75f,4},{},{1,1,1},true};
    placements->placements[2]={3,{-1,0.75f,-3},{},{1,1,1},true};
    scene->EditView().instances[0].data=placements;
    const float windStrength=0.1f;
    scene->EditView().instances[0].localBoundsRadius+=2.0f*windStrength;
    for (auto& part : scene->EditView().instances[0].parts)
        std::memcpy(part.mesh.material.gbufferParams.data()+68,&windStrength,sizeof(windStrength));
    const auto reference=std::make_shared<r::RenderInputs>(*scene);
    auto visiblePlacements=std::make_shared<r::InstanceSetData>(*placements);
    visiblePlacements->placements[0].active=false;
    reference->EditView().instances[0].identity={1,++m_identity};
    reference->EditView().instances[0].data=visiblePlacements;

    for (const auto projection : {r::ProjectionMode::Orthographic,r::ProjectionMode::Perspective}) {
        SCOPED_TRACE(static_cast<int>(projection));
        m_camera.m_projection=projection;
        const auto fullImage=Render(scene,2);
        const auto expected=Render(reference,2);
        ASSERT_NE(fullImage,expected);

        Begin();
        Draw(occluder,0);
        const auto hierarchy=r::BuildGpuHiZ(*m_bundle.renderer,*m_bundle.renderer,*m_resources,m_target);
        ASSERT_TRUE(hierarchy.depths.IsValid());
        // The fixture reads receiver color alone so a missing GPU rejection changes the image.
        Draw(scene,2,false,false,&hierarchy);
        End();
        EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,3);
        Same(expected,Read());

        Begin();
        auto& renderer=*m_bundle.renderer;
        renderer.SetRenderTarget(m_target,*m_resources);
        renderer.Clear({0,0,0,0});
        const auto clearHierarchy=r::BuildGpuHiZ(renderer,renderer,*m_resources,m_target);
        ASSERT_TRUE(clearHierarchy.depths.IsValid());
        Draw(scene,2,false,false,&clearHierarchy);
        End();
        Same(fullImage,Read());
    }
    m_occlusion=nullptr;
}

/// @brief Spatial groups rebuild after partial edits and keep unknown bounds visible.
TEST_F(InstancedMeshTest, SpatialGroupsRebuildAfterPartialEditsAndKeepUnknownBoundsVisible)
{
    auto scene = Scene(1024);
    r::OcclusionCuller culler;
    m_occlusionSetup = [](auto& depth) { depth.TestAndRaster({0, 0, -2}, 3.5f, 3.0f); };
    m_occlusion = &culler;
    const auto grouped = Render(scene,1);
    EXPECT_GT(m_stats.occlusionCulled,0);
    EXPECT_LT(m_stats.occlusionCulled,1024);
    Same(grouped,Render(scene,2));
    const auto previous = scene->EditView().instances[0].data;
    auto edited = std::make_shared<r::InstanceSetData>(*previous);
    edited->parentRevision = previous->revision;
    ++edited->revision;
    edited->dirtySlots = {119};
    edited->placements[119].position = {4, 0, 4};
    scene->EditView().instances[0].data = edited;
    const auto moved = Render(scene,1);
    EXPECT_EQ(m_uploadBytes,208u);
    Same(moved,Render(scene,2));
    scene->EditView().instances[0].localBoundsRadius = 0;
    m_occlusion = nullptr;
    const auto unknown = Render(scene,1);
    m_occlusion = &culler;
    Same(unknown,Render(scene,1));
    EXPECT_EQ(m_stats.occlusionCulled,0);
    m_occlusion = nullptr;
    m_occlusionSetup = {};
}

/// @brief Masked double sided shadows match across LODs and back views.
TEST_F(InstancedMeshTest, MaskedDoubleSidedShadowsMatchAcrossLodsAndBackViews)
{
    const auto scene=Scene(130);
    for (const auto position : {math::Vector3{0,0,-8},math::Vector3{0,0,16}}) {
        m_camera.m_position = position;
        m_camera.LookAt({0, 0, 4});
        const auto individual = Render(scene, 0, true, true);
        Same(individual, Render(scene, 1, true, true));
        Same(individual, Render(scene, 2, true, true));
        size_t covered = 0, clear = 0;
        for (size_t i = 0; i < individual.size(); i += 4) {
            if (individual[i] < 0.999f) {
                ++covered;
            } else {
                ++clear;
            }
        }
        EXPECT_GT(covered, 100u);
        EXPECT_GT(clear, 100u);
    }
}
/// @brief Unchanged placements upload nothing and one edit uploads one row.
TEST_F(InstancedMeshTest, UnchangedPlacementsUploadNothingAndOneEditUploadsOneRow)
{
    auto scene = Scene(130);
    Render(scene, 2);
    Render(scene, 2);
    EXPECT_EQ(m_uploadBytes, 0u);
    const auto previous = scene->EditView().instances[0].data;
    auto edited = std::make_shared<r::InstanceSetData>(*previous);
    edited->parentRevision = previous->revision;
    ++edited->revision;
    edited->dirtySlots = {4};
    edited->placements[4].position.x += 0.5f;
    scene->EditView().instances[0].data = edited;
    Render(scene, 2);
    EXPECT_EQ(m_uploadBytes, 208u);
    const auto expected = Read();
    Same(expected, Render(scene, 0));
    Render(scene, 2);
    EXPECT_EQ(m_uploadBytes, 0u);
    auto added = std::make_shared<r::InstanceSetData>(*edited);
    added->parentRevision = edited->revision;
    ++added->revision;
    added->placements.push_back({1000, {0, 0, 4}, {}, {1, 1, 1}, true});
    added->dirtySlots = {130};
    scene->EditView().instances[0].data = added;
    const auto actual = Render(scene, 2);
    EXPECT_EQ(m_uploadBytes, 208u);
    Same(actual, Render(scene, 0));
}
/// @brief Resident rows survive cache sweep through last live frame and reupload after expiry.
TEST_F(InstancedMeshTest, ResidentRowsSurviveCacheSweepThroughLastLiveFrameAndReuploadAfterExpiry)
{
    constexpr uint64_t ROW_BYTES=208;
    const auto first=Scene(2), second=Scene(3);
    auto both=std::make_shared<r::RenderInputs>();
    both->EditView().instances={first->EditView().instances.front(),second->EditView().instances.front()};

    Begin();
    Draw(both,1);
    EXPECT_EQ(m_uploadBytes,5*ROW_BYTES);
    Draw(both,1);
    EXPECT_EQ(m_uploadBytes,0u);
    End();

    for (int i=0;i<119;++i) m_resources->Lifetime().AdvanceFrame();
    Begin();
    Draw(second,1);
    EXPECT_EQ(m_uploadBytes,0u);
    End();

    Begin();
    Draw(both,1);
    EXPECT_EQ(m_uploadBytes,2*ROW_BYTES);
    End();
}

/// @brief Shadow alpha coverage matches standard g buffer including vertex color contract.
TEST_F(InstancedMeshTest, ShadowAlphaCoverageMatchesStandardGBufferIncludingVertexColorContract)
{
    const auto scene=Scene(130,0.2f);
    // Scene extraction for instance sets supplies the packed cutoff without the derived surface inputs.
    for (auto& part : scene->EditView().instances.front().parts) part.mesh.material.alphaCutoff = 0.0f;
    const auto colorDepth=Render(scene,2,false,true), shadowDepth=Render(scene,2,true,true);
    Same(shadowDepth, Render(scene,0,true,true));
    ASSERT_EQ(colorDepth.size(), shadowDepth.size());
    size_t differences = 0, covered = 0;
    for (size_t i=0;i<colorDepth.size();i+=4) {
        const bool color=colorDepth[i]>0.0001f,shadow=shadowDepth[i]<0.9999f;
        if (color) {
            ++covered;
        }
        if (color != shadow) {
            ++differences;
        }
    }
    EXPECT_GT(covered, 100u);
    EXPECT_EQ(differences, 0u);
}

/// @brief Leaf wind changes pixels without placement uploads and keeps shadow coverage.
TEST_F(InstancedMeshTest, LeafWindChangesPixelsWithoutPlacementUploadsAndKeepsShadowCoverage)
{
    const auto scene = Scene(130);
    const auto rigid = Render(scene, 2);
    m_time = 1.1f;
    Same(rigid, Render(scene, 2));
    for (auto& part : scene->EditView().instances[0].parts) {
        const float wind[]{0.65f, 1.7f, -1.0f};
        std::memcpy(part.mesh.material.gbufferParams.data() + 68, wind, sizeof(wind));
    }
    m_time = 0.25f;
    const auto first = Render(scene, 2);
    m_time = 1.7f;
    const auto second = Render(scene, 2);
    EXPECT_NE(first, second);
    EXPECT_EQ(m_uploadBytes, 0u);
    Same(second, Render(scene, 0));
    const auto colorDepth = Render(scene, 2, false, true), shadowDepth = Render(scene, 2, true, true);
    ASSERT_EQ(colorDepth.size(), shadowDepth.size());
    size_t covered = 0, differences = 0;
    for (size_t i = 0; i < colorDepth.size(); i += 4) {
        const bool color = colorDepth[i] > 0.0001f, shadow = shadowDepth[i] < 0.9999f;
        if (color) {
            ++covered;
        }
        if (color != shadow) {
            ++differences;
        }
    }
    EXPECT_GT(covered, 100u);
    EXPECT_EQ(differences, 0u);
}

/// @brief Erase preview does not contribute color or shadows.
TEST_F(InstancedMeshTest, ErasePreviewDoesNotContributeColorOrShadows)
{
    const auto scene = Scene(130);
    scene->EditView().instances[0].selectionOnly = true;
    const auto color = Render(scene, 2);
    for (float value : color) EXPECT_EQ(value, 0.0f);
    const auto depth = Render(scene, 2, true, true);
    for (size_t i = 0; i < depth.size(); i += 4) EXPECT_GE(depth[i], 0.9999f);
}
/// @brief Asset replacement with equal revision does not reuse stale rows.
TEST_F(InstancedMeshTest, AssetReplacementWithEqualRevisionDoesNotReuseStaleRows)
{
    auto scene = Scene(130);
    const auto before = Render(scene, 2);
    auto replaced = std::make_shared<r::InstanceSetData>(*scene->EditView().instances[0].data);
    for (auto& value : replaced->placements) value.position.x+=50; scene->EditView().instances[0].data=replaced;
    const auto gpu = Render(scene, 2);
    Same(gpu, Render(scene, 0));
    EXPECT_NE(gpu, before);
}
/// @brief Camera distance padding small object and layer policies match CPU and GPU.
TEST_F(InstancedMeshTest, CameraDistancePaddingSmallObjectAndLayerPoliciesMatchCpuAndGpu)
{
    const auto scene = Scene(130);
    m_camera.m_position = {5, 1, -5};
    m_camera.LookAt({0, 0, 4});
    for (bool spherical : {true,false}) {
        m_sphericalDistance = spherical;
        m_maxDistance = 9;
        m_boundsPadding = 0.7f;
        Same(Render(scene,0),Render(scene,2));
        m_maxDistance = 0;
        m_boundsPadding = 0;
        m_smallHeight = 0.075f;
        Same(Render(scene, 0), Render(scene, 2));
        m_smallHeight = 0;
    }
    m_cullingMask = 0;
    const auto pixels = Render(scene, 2);
    Same(pixels, Render(scene, 0));
    for (size_t i=0;i<pixels.size();++i) EXPECT_EQ(pixels[i],0);
}

/// @brief 境目の手前では、2 つの LOD が画素を分け合う。穴も重なりも無く、割合は画面高で決まり、どの描画経路でも同じ画素になる。
TEST_F(InstancedMeshTest, BlendedLodsShareEveryPixelAndMatchAcrossDrawPaths)
{
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    PaintLodsInSolidColors(input);
    UseClusteredGrid(input);
    const auto switched = Render(scene, 0);
    const size_t detailedPixels = CountPixels(switched, RED);
    const size_t coarsePixels = CountPixels(switched, BLUE);
    ASSERT_GT(detailedPixels, 1000u);
    ASSERT_GT(coarsePixels, 100u);

    input.lodBlend = 1.7f;
    const auto blended = Render(scene, 0);

    // 等倍の配置の画面高は、境目の 1/0.7 倍。境目の 1.7 倍から混ぜるので、混ぜる範囲の 0.612 の位置にあり、詳細な側は smoothstep の値だけ残る。
    constexpr float DETAILED_SHARE = 0.6655f;
    EXPECT_NEAR(static_cast<float>(CountPixels(blended, RED)) / static_cast<float>(detailedPixels), DETAILED_SHARE, 0.03f);
    EXPECT_EQ(CountPixels(blended, RED) + CountPixels(blended, BLUE), detailedPixels + coarsePixels);
    for (size_t i = 0; i < blended.size(); i += 4) {
        const bool wasDrawn = switched[i + RED] > 0.0f || switched[i + BLUE] > 0.0f;
        const bool isDrawn = blended[i + RED] > 0.0f || blended[i + BLUE] > 0.0f;
        ASSERT_EQ(isDrawn, wasDrawn) << "pixel " << i / 4;
    }

    for (const int mode : SupportedModes()) {
        SCOPED_TRACE(mode);
        Same(blended, Render(scene, mode));
    }
}

/// @brief 遠近のあるビューでは配置ごとに割合が違う。CPU と GPU の選別は、どの配置にも同じ割合を付ける。
TEST_F(InstancedMeshTest, PerspectiveBlendSharesMatchBetweenCpuAndGpuSelection)
{
    if (!m_bundle.renderer->SupportsIndirectDraw()) {
        GTEST_SKIP() << "GPU indirect draws unavailable";
    }
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    // 等倍の配置の画面高は、画面の中央の 0.075 から隅の 0.061 まで変わり、どれも混ぜる範囲に入る。
    input.lodHeights = {0.055f, 0, 0, 0};
    m_camera.m_projection = r::ProjectionMode::Perspective;
    m_camera.m_far = 100.0f;
    const auto switched = Render(scene, 1);

    input.lodBlend = 1.7f;
    const auto blended = Render(scene, 1);

    EXPECT_NE(blended, switched);
    Same(blended, Render(scene, 0));
    Same(blended, Render(scene, 2));
    Same(blended, Render(scene, 3));
}

/// @brief 混ざったまま止まった絵では、TAA が平均する 8 フレームの間に、どの画素も同じ割合だけ詳細な LOD を映す。網目もちらつきも残らない。
/// @note TAA は、描いた絵をジッターの位置で双線形に読み直してから平均する。画素の残るフレームのジッターが片側へ寄る模様では、割合が揃っていても網目が残る。
TEST_F(InstancedMeshTest, BlendedPixelsReachTheSameShareOverOneTaaCycle)
{
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    PaintLodsInSolidColors(input);
    const auto switched = Render(scene, 1);
    input.lodBlend = 1.7f;

    // ViewPreparation.cpp の PrepareViewJitter が 1 周で通る、画素単位のジッター (基数 2 と 3 の Halton 列)。絵は動かさず、模様だけを進める。
    constexpr std::array<math::Vector2, 8> JITTER_PIXELS{{
        {0.0f, -1.0f / 6.0f}, {-0.25f, 1.0f / 6.0f}, {0.25f, -7.0f / 18.0f}, {-0.375f, -1.0f / 18.0f},
        {0.125f, 5.0f / 18.0f}, {-0.125f, -5.0f / 18.0f}, {0.375f, 1.0f / 18.0f}, {-0.4375f, 7.0f / 18.0f}
    }};
    std::vector<std::vector<float>> frames;
    for (const auto& jitter : JITTER_PIXELS) {
        r::AdvancedGraphicsCB advanced{};
        advanced.screenWidth = static_cast<float>(m_width);
        advanced.taaJitterX = 2.0f * jitter.x / static_cast<float>(m_width);
        m_resources->Update(m_viewRes.advancedGraphicsCB, &advanced, sizeof(advanced));
        frames.push_back(Render(scene, 1));
    }

    const int width = static_cast<int>(m_width);
    const int height = static_cast<int>(m_height);
    const auto detailed = [&](const std::vector<float>& image, int x, int y) {
        return image[static_cast<size_t>(y * width + x) * 4 + RED] / LOD_COLOR;
    };
    const auto resampled = [&](const std::vector<float>& image, float x, float y) {
        const int left = static_cast<int>(std::floor(x));
        const int top = static_cast<int>(std::floor(y));
        const float right = x - static_cast<float>(left);
        const float bottom = y - static_cast<float>(top);
        return (detailed(image, left, top) * (1.0f - right) + detailed(image, left + 1, top) * right) * (1.0f - bottom)
            + (detailed(image, left, top + 1) * (1.0f - right) + detailed(image, left + 1, top + 1) * right) * bottom;
    };

    EXPECT_NE(frames[0], frames[1]);
    constexpr float DETAILED_SHARE = 0.6655f;
    constexpr float ONE_FRAME = 1.0f / static_cast<float>(JITTER_PIXELS.size());
    constexpr float REMAINING_MESH = 0.1f;
    size_t compared = 0;
    for (int y = 1; y + 1 < height; ++y) {
        for (int x = 1; x + 1 < width; ++x) {
            // 読み直しは隣の画素も使うので、周りも詳細な LOD で埋まる画素だけを比べる。
            bool surrounded = true;
            for (int neighbor = 0; neighbor < 9; ++neighbor) {
                surrounded = surrounded && detailed(switched, x + neighbor % 3 - 1, y + neighbor / 3 - 1) > 0.0f;
            }
            if (!surrounded) {
                continue;
            }
            float share = 0.0f;
            float resolved = 0.0f;
            for (size_t phase = 0; phase < frames.size(); ++phase) {
                const auto& jitter = JITTER_PIXELS[phase];
                share += detailed(frames[phase], x, y) * ONE_FRAME;
                resolved += resampled(frames[phase], static_cast<float>(x) + jitter.x, static_cast<float>(y) + jitter.y) * ONE_FRAME;
            }
            ASSERT_NEAR(share, DETAILED_SHARE, ONE_FRAME) << "pixel " << x << ',' << y;
            ASSERT_NEAR(resolved, DETAILED_SHARE, REMAINING_MESH) << "pixel " << x << ',' << y;
            ++compared;
        }
    }
    EXPECT_GT(compared, 500u);
}

/// @brief 混ぜる設定のセットは、描画距離の端の手前から画素を減らす。空いた画素は次の LOD で埋めない。混ぜない設定では、端まで全画素を描く。
TEST_F(InstancedMeshTest, BlendingSetsFadeOutBeforeTheDrawDistance)
{
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    PaintLodsInSolidColors(input);
    m_sphericalDistance = false;
    const auto unlimited = Render(scene, 0);

    // 配置までの距離は 12 m で、境界球の手前の面までは、等倍が 11.5 m、半分の大きさが 11.75 m。
    input.maxDistance = 12.5f;
    Same(unlimited, Render(scene, 0));

    // 消え始める距離は 12.5 m の 0.85 倍。等倍は範囲の 0.467、半分の大きさは 0.6 まで進んでいる。
    input.lodBlend = 1.0001f;
    const auto faded = Render(scene, 0);
    constexpr float FULL_SCALE_SHARE = 0.550f;
    constexpr float HALF_SCALE_SHARE = 0.352f;
    EXPECT_NEAR(static_cast<float>(CountPixels(faded, RED)) / static_cast<float>(CountPixels(unlimited, RED)), FULL_SCALE_SHARE, 0.03f);
    EXPECT_NEAR(static_cast<float>(CountPixels(faded, BLUE)) / static_cast<float>(CountPixels(unlimited, BLUE)), HALF_SCALE_SHARE, 0.05f);
    for (const int mode : SupportedModes()) {
        SCOPED_TRACE(mode);
        Same(faded, Render(scene, mode));
    }
}

/// @brief 影は、画面で混ぜる途中でも 1 つの LOD だけで描く。影の LOD の下限を上げると、画面の LOD を変えずに粗い影になる。
TEST_F(InstancedMeshTest, ShadowsStayOnOneLodAndRespectTheFinestShadowLod)
{
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    const auto original = Render(scene, 0, true, true);

    input.lodBlend = 1.7f;
    for (const int mode : {0, 1, 2}) {
        SCOPED_TRACE(mode);
        Same(original, Render(scene, mode, true, true));
    }

    input.lodBlend = 1.0f;
    const auto view = Render(scene, 0);
    input.shadowLod = 1;
    Same(view, Render(scene, 0));
    const auto limited = Render(scene, 0, true, true);
    EXPECT_NE(limited, original);
    Same(limited, Render(scene, 1, true, true));
    Same(limited, Render(scene, 2, true, true));

    // 全配置の LOD を画面高で 1 にした影と同じになる。
    input.shadowLod = 0;
    input.lodHeights = {10.0f, 0, 0, 0};
    Same(limited, Render(scene, 0, true, true));
}

/// @brief 部品の色の倍率は、その部品の基準色だけに掛かる。どの描画経路でも、材質の基準色を同じだけ変えた絵と一致する。
TEST_F(InstancedMeshTest, PartTintScalesOnlyThatPartInEveryDrawPath)
{
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    UseClusteredGrid(input);
    const auto original = Render(scene, 0);
    auto& coarse = input.parts[1];
    const auto originalParams = coarse.mesh.material.gbufferParams;
    const math::Vector3 tint{0.5f, 1.25f, 2.0f};

    InstanceMaterial recolored;
    std::memcpy(&recolored, originalParams.data(), sizeof(recolored));
    recolored.albedo = {recolored.albedo.x * tint.x, recolored.albedo.y * tint.y, recolored.albedo.z * tint.z, recolored.albedo.w};
    std::memcpy(coarse.mesh.material.gbufferParams.data(), &recolored, sizeof(recolored));
    const auto reference = Render(scene, 0);
    ASSERT_NE(reference, original);

    coarse.mesh.material.gbufferParams = originalParams;
    coarse.tint = tint;
    for (const int mode : SupportedModes()) {
        SCOPED_TRACE(mode);
        Same(reference, Render(scene, mode));
    }
}

/// @brief 裏から見た面の法線は、材質の設定に従って、反転・表と同じ・面での折り返しのどれかになる。表から見た面は、設定で変わらない。
TEST_F(InstancedMeshTest, BackfaceNormalFollowsTheMaterialSetting)
{
    const auto scene = Scene(1);
    auto& input = scene->EditView().instances.front();
    PaintLodsInSolidColors(input);
    auto data = std::make_shared<r::InstanceSetData>(*input.data);
    data->placements[0].scale = {8, 8, 8};
    data->placements[0].position = {0, 0, 4};
    input.data = data;
    // 面は -Z を向き、法線だけを面から傾けた四角形。反転と折り返しの結果が違う値になる。
    const math::Vector3 normal{0.48f, 0.36f, -0.8f};
    const std::array<r::Vertex, 4> vertices{{
        {{-0.35f, -0.35f, 0}, normal, {1, 0, 0}, {0, 0}},
        {{-0.35f, 0.35f, 0}, normal, {1, 0, 0}, {0, 1}},
        {{0.35f, 0.35f, 0}, normal, {1, 0, 0}, {1, 1}},
        {{0.35f, -0.35f, 0}, normal, {1, 0, 0}, {1, 0}},
    }};
    auto& part = input.parts[0];
    part.mesh.EditGeometry().vertexBuffer = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    ASSERT_TRUE(part.mesh.Geometry().vertexBuffer);

    const auto centerNormal = [&](float cameraZ, float setting) {
        constexpr size_t BACKFACE_NORMAL_OFFSET = 88;
        std::memcpy(part.mesh.material.gbufferParams.data() + BACKFACE_NORMAL_OFFSET, &setting, sizeof(setting));
        m_camera.m_position = {0, 0, cameraZ};
        m_camera.LookAt({0, 0, 4});
        Begin();
        Draw(scene, 1);
        End();
        const auto pixels = ReadTexture(m_resources->RenderTargets().GetColorTexture(m_target, 1));
        const size_t center = (static_cast<size_t>(m_height / 2) * m_width + m_width / 2) * 4;
        return math::Vector3{pixels[center] * 2.0f - 1.0f, pixels[center + 1] * 2.0f - 1.0f, pixels[center + 2] * 2.0f - 1.0f};
    };

    constexpr float FLIP = 0.0f;
    constexpr float KEEP = 1.0f;
    constexpr float MIRROR = 2.0f;
    constexpr float FRONT = -8.0f;
    constexpr float BACK = 16.0f;
    for (const float setting : {FLIP, KEEP, MIRROR}) {
        SCOPED_TRACE(setting);
        EXPECT_VEC3_NEAR(centerNormal(FRONT, setting), normal, 0.01f);
    }
    EXPECT_VEC3_NEAR(centerNormal(BACK, FLIP), math::Vector3(-0.48f, -0.36f, 0.8f), 0.01f);
    EXPECT_VEC3_NEAR(centerNormal(BACK, KEEP), normal, 0.01f);
    EXPECT_VEC3_NEAR(centerNormal(BACK, MIRROR), math::Vector3(0.48f, 0.36f, 0.8f), 0.01f);
}

/// @brief 速度は、色のパスが残した画素だけに書く。混ぜる途中で捨てた画素にも書くと、そこに見えている後ろの面の履歴を、別の物の動きで引いてしまう。
TEST_F(InstancedMeshTest, VelocityCoversOnlyThePixelsTheColorPassKept)
{
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    PaintLodsInSolidColors(input);
    input.lodBlend = 1.7f;
    // LOD 1 だけを大きくする。はみ出した部分は LOD 1 が残す画素だけになり、後ろが見える画素が混ざる。
    const std::array<r::Vertex, 4> vertices{{
        {{-0.4f, -0.4f, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
        {{-0.4f, 0.4f, 0}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
        {{0.4f, 0.4f, 0}, {0, 0, -1}, {1, 0, 0}, {1, 1}},
        {{0.4f, -0.4f, 0}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
    }};
    input.parts[1].mesh.EditGeometry().vertexBuffer = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    ASSERT_TRUE(input.parts[1].mesh.Geometry().vertexBuffer);
    m_velocity = m_resources->RenderTargets().Create(m_width, m_height, r::CameraDepthTargetDesc(1));
    ASSERT_TRUE(m_velocity);

    for (const int mode : {0, 1, 2}) {
        SCOPED_TRACE(mode);
        // 静止した配置は速度を描かないので、描く直前に全体を動かす。
        Render(scene, mode);
        input.world.m[0][3] += 0.1f;
        const auto color = Render(scene, mode);
        const auto velocity = ReadTexture(m_resources->RenderTargets().GetColorTexture(m_velocity, 0));

        // 速度のパスは、書いた画素の B 成分を 1 にする。
        ASSERT_EQ(color.size(), velocity.size());
        size_t written = 0;
        for (size_t i = 0; i < color.size(); i += 4) {
            const bool drawn = color[i + RED] > 0.0f || color[i + BLUE] > 0.0f;
            const bool moving = velocity[i + BLUE] > 0.5f;
            ASSERT_EQ(moving, drawn) << "pixel " << i / 4;
            if (moving) {
                ++written;
            }
        }
        EXPECT_GT(written, 1000u);
    }
}

/// @brief 動いていない配置物では、葉が揺れる部品の画素だけに速度を書く。幹の画素と、揺れが画面で分からない葉の画素は、読む側 (TAA とモーションブラー) が深度から求める。
TEST_F(InstancedMeshTest, StillPlacementsWriteVelocityOnlyWhereLeavesMoveVisibly)
{
    constexpr float FRAME = 1.0f / 60.0f;
    const auto scene = Scene(130);
    auto& input = scene->EditView().instances.front();
    // LOD 0 (赤) を幹、LOD 1 (青) を葉の材質にする。
    PaintLodsInSolidColors(input);
    const auto setWind = [&](float strength) {
        const std::array<float, 3> wind{strength, 1.7f, -1.0f};
        std::memcpy(input.parts[1].mesh.material.gbufferParams.data() + 68, wind.data(), sizeof(wind));
    };
    m_velocity = m_resources->RenderTargets().Create(m_width, m_height, r::CameraDepthTargetDesc(1));
    ASSERT_TRUE(m_velocity);
    const auto velocityAfterOneFrame = [&](int mode, std::vector<float>& color) {
        Render(scene, mode);
        m_time += FRAME;
        color = Render(scene, mode);
        return ReadTexture(m_resources->RenderTargets().GetColorTexture(m_velocity, 0));
    };

    for (const int mode : {0, 1, 2}) {
        SCOPED_TRACE(mode);
        // 1 m は 12.8 px。強さ 0.1 m の葉は、1 フレームで最大 0.1 px 動く。
        setWind(0.1f);
        std::vector<float> color;
        const auto velocity = velocityAfterOneFrame(mode, color);
        ASSERT_EQ(color.size(), velocity.size());
        size_t leaves = 0;
        size_t trunks = 0;
        for (size_t i = 0; i < color.size(); i += 4) {
            const bool leaf = color[i + BLUE] > 0.0f;
            // 速度のパスは、書いた画素の B 成分を 1 にする。
            ASSERT_EQ(velocity[i + BLUE] > 0.5f, leaf) << "pixel " << i / 4;
            leaves += leaf ? 1u : 0u;
            trunks += color[i + RED] > 0.0f ? 1u : 0u;
        }
        EXPECT_GT(leaves, 100u);
        EXPECT_GT(trunks, 1000u);

        // 強さ 0.002 m では 0.002 px しか動かない。
        setWind(0.002f);
        const auto still = velocityAfterOneFrame(mode, color);
        EXPECT_TRUE(std::all_of(still.begin(), still.end(), [](float value) { return value == 0.0f; }));
    }
}

/// @brief Deferred forward skips preparing g buffer only instances.
TEST_F(InstancedMeshTest, DeferredForwardSkipsPreparingGBufferOnlyInstances)
{
    const auto scene=Scene(130);
    Begin();
    Draw(scene, 2, false, true);
    End();
    EXPECT_EQ(m_uploadBytes,0u);
    EXPECT_EQ(m_draws,0u);
    for (float value : Read()) EXPECT_EQ(value,0.0f);

    Render(scene,2);
    EXPECT_GT(m_uploadBytes,0u);
    EXPECT_GT(m_draws,0u);
}

/// @brief Sub tolerance shear keeps an actually visible vertex submitted.
TEST_F(InstancedMeshTest, SubToleranceShearKeepsAnActuallyVisibleVertexSubmitted)
{
    const auto scene=Scene(1);
    auto& input=scene->EditView().instances[0];
    auto data=std::make_shared<r::InstanceSetData>(*input.data);
    data->placements[0].position = {};
    data->placements[0].eulerRadians = {};
    data->placements[0].scale = {1, 1, 1};
    input.data = data;
    input.localBoundsCenter = {};
    input.localBoundsRadius = 1;
    input.world = math::Matrix4::Identity();
    input.world.m[0][1] = 9.0e-7f;
    input.world.m[0][3]=input.world.m[1][3]=-1.41421377658844f;
    input.world.m[2][3]=4;
    constexpr float ROOT_HALF=0.7071067690849304f;
    const std::array<r::Vertex,3> vertices{{
        {{ROOT_HALF,ROOT_HALF,0},{0,0,-1},{1,0,0},{0,0}},
        {{ROOT_HALF-0.05f,ROOT_HALF,0},{0,0,-1},{1,0,0},{0,1}},
        {{ROOT_HALF,ROOT_HALF-0.05f,0},{0,0,-1},{1,0,0},{1,0}}}};
    const uint32_t indices[]{0,1,2};
    const auto vertex=m_resources->Buffers().CreateVertex(vertices.data(),sizeof(vertices),sizeof(r::Vertex));
    const auto index=m_resources->Buffers().CreateIndex(indices,3);
    ASSERT_TRUE(vertex && index);
    for (auto& part : input.parts) {
        part.mesh.EditGeometry().vertexBuffer = vertex;
        part.mesh.EditGeometry().indexBuffer = index;
        part.mesh.EditGeometry().vertexCount=part.mesh.EditGeometry().indexCount=3;
    }
    m_camera.m_position = {};
    m_camera.m_projection = r::ProjectionMode::Orthographic;
    m_camera.m_orthoHeight = 2;
    m_camera.m_aspect = 1;
    m_camera.m_near = 0.1f;
    m_camera.m_far = 100;
    m_camera.m_rotation=math::Quaternion::LookRotation({0,0,1},{-ROOT_HALF,ROOT_HALF,0});
    const auto frustum=math::Frustum::FromViewProjection(m_camera.GetViewProjection());
    const auto transformed=input.world*math::Vector4{vertices[0].position,1};
    const math::Vector3 visibleVertex{transformed.x,transformed.y,transformed.z};
    ASSERT_GE(frustum.GetPlane(0).SignedDistanceTo(visibleVertex),0.0f);
    ASSERT_TRUE(frustum.Contains(visibleVertex));
    // The visible sliver can be below pixel coverage; native draw submission is the culling contract under test.
    m_frustumCulling = false;
    Render(scene, 0);
    const auto referenceDraws = m_draws;
    ASSERT_GT(referenceDraws, 0u);
    m_frustumCulling = true;
    Render(scene, 0);
    EXPECT_EQ(m_draws,referenceDraws);
    EXPECT_EQ(m_stats.totalObjects,1);
    EXPECT_EQ(m_stats.frustumCulled,0);
}

/// @brief CPU culling counts each active placement once across parts and LODs.
TEST_F(InstancedMeshTest, CpuCullingCountsEachActivePlacementOnceAcrossPartsAndLods)
{
    const auto scene=Scene(5);
    auto data=std::make_shared<r::InstanceSetData>(*scene->EditView().instances[0].data);
    data->placements[0].position = {0, 0, 4};
    data->placements[0].scale = {1, 1, 1};
    data->placements[1].position = {1000, 0, 4};
    data->placements[1].scale = {1, 1, 1};
    data->placements[2].position = {0, 0, 40};
    data->placements[2].scale = {1, 1, 1};
    data->placements[3].position = {1, 0, 4};
    data->placements[3].scale = {0.01f, 0.01f, 0.01f};
    data->placements[4].active = false;
    scene->EditView().instances[0].data = data;
    m_maxDistance = 20;
    m_smallHeight = 0.01f;
    Render(scene,1);
    EXPECT_EQ(m_stats.totalObjects,4);
    EXPECT_EQ(m_stats.frustumCulled,1);
    EXPECT_EQ(m_stats.distanceCulled,1);
    EXPECT_EQ(m_stats.smallObjectCulled,1);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,0);
    EXPECT_EQ(m_stats.KnownVisibleObjects(),1);
    Render(scene,1,true,true);
    EXPECT_EQ(m_stats.totalObjects,0);
    EXPECT_EQ(m_stats.frustumCulled,0);
    EXPECT_EQ(m_stats.distanceCulled,0);
    EXPECT_EQ(m_stats.smallObjectCulled,0);
}

/// @brief GPU visibility candidates stay unknown and prepass rollback restores them.
TEST_F(InstancedMeshTest, GpuVisibilityCandidatesStayUnknownAndPrepassRollbackRestoresThem)
{
    const auto scene=Scene(130);
    const auto cpu=Render(scene,1);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,0);
    EXPECT_GT(m_stats.frustumCulled,0);
    Same(cpu,Render(scene,2));
    EXPECT_EQ(m_stats.totalObjects,130);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,130);
    EXPECT_EQ(m_stats.KnownVisibleObjects(),0);

    Begin();
    r::RenderViewInputs ctx{{},{*m_bundle.renderer,*m_resources,m_camera,m_settings,m_target,UINT32_MAX}};
    ctx.viewResources = &m_viewRes;
    r::RenderPassOutputs ctxOutputs;
    ctx.renderInputs = scene;
    ctx.width = m_width;
    ctx.height = m_height;
    ctx.isDeferred = false;
    m_bundle.renderer->SetRenderTarget(m_target,*m_resources);
    {
        const r::CullStatsRollback rollback(ctxOutputs);
        r::ExecuteInstanceGBuffer(r::GeometryDrawParts{r::PartReader{ctx}}, ctxOutputs);
        EXPECT_EQ(ctxOutputs.stats.gpuVisibilityUnknownObjects,130);
        EXPECT_EQ(ctxOutputs.stats.totalObjects,130);
    }
    EXPECT_EQ(ctxOutputs.stats.gpuVisibilityUnknownObjects,0);
    EXPECT_EQ(ctxOutputs.stats.totalObjects,0);
    End();
}

/// @brief Entire set outside view skips draws and reenters without uploading placements.
TEST_F(InstancedMeshTest, EntireSetOutsideViewSkipsDrawsAndReentersWithoutUploadingPlacements)
{
    const auto scene=Scene(130);
    scene->EditView().instances[0].world.m[0][3]=1000.0f;
    const auto outside=Render(scene,2);
    EXPECT_EQ(m_draws,0u);
    EXPECT_EQ(m_stats.totalObjects,130);
    EXPECT_EQ(m_stats.frustumCulled,130);
    EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,0);
    EXPECT_EQ(m_stats.KnownVisibleObjects(),0);
    for (float value : outside) EXPECT_EQ(value,0.0f);

    m_camera.m_position = {1000, 0, -8};
    m_camera.LookAt({1000, 0, 4});
    const auto reentered=Render(scene,2);
    EXPECT_GT(m_draws,0u);
    EXPECT_EQ(m_uploadBytes,0u);
    EXPECT_NE(reentered,outside);
    Same(reentered,Render(scene,0));
    const auto shadow=Render(scene,2,true,true);
    EXPECT_GT(m_draws,0u);
    Same(shadow,Render(scene,0,true,true));
}

/// @brief Distance rejected set keeps partial edits and inactive rows correct.
TEST_F(InstancedMeshTest, DistanceRejectedSetKeepsPartialEditsAndInactiveRowsCorrect)
{
    for (bool spherical : {true,false}) {
        const auto scene=Scene(130);
        m_sphericalDistance = spherical;
        m_maxDistance = 2.0f;
        m_boundsPadding = 0.25f;
        const auto outside=Render(scene,2);
        EXPECT_EQ(m_draws,0u);
        EXPECT_EQ(m_stats.totalObjects,130);
        EXPECT_EQ(m_stats.distanceCulled,130);
        EXPECT_EQ(m_stats.gpuVisibilityUnknownObjects,0);
        EXPECT_EQ(m_stats.KnownVisibleObjects(),0);
        for (float value : outside) EXPECT_EQ(value,0.0f);

        const auto previous=scene->EditView().instances[0].data;
        auto edited=std::make_shared<r::InstanceSetData>(*previous);
        edited->parentRevision = previous->revision;
        ++edited->revision;
        edited->dirtySlots = {4};
        edited->placements[4].position = {0, 0, -7};
        scene->EditView().instances[0].data=edited;
        const auto entered=Render(scene,2);
        EXPECT_EQ(m_uploadBytes,208u);
        EXPECT_GT(m_draws,0u);
        EXPECT_NE(entered,outside);
        Same(entered,Render(scene,0));

        auto inactive=std::make_shared<r::InstanceSetData>(*edited);
        inactive->parentRevision = edited->revision;
        ++inactive->revision;
        inactive->dirtySlots.clear();
        for (uint32_t i=0;i<inactive->placements.size();++i) {
            inactive->placements[i].active = false;
            inactive->dirtySlots.push_back(i);
        }
        scene->EditView().instances[0].data=inactive;
        const auto removed=Render(scene,2);
        EXPECT_EQ(m_draws,0u);
        Same(outside,removed);
    }
}

/// @brief Measure ten thousand instances with native profiler.
TEST_F(InstancedMeshTest, DISABLED_MeasureTenThousandInstancesWithNativeProfiler)
{
    Resize(1920, 1080);
    m_camera.m_aspect = 1920.0f / 1080;
    m_camera.m_orthoHeight = 14;
    uint32_t count=10000;
    const char* configured=util::ReadEnvironmentVariable("FBZZ_INSTANCE_BENCH_COUNT");
    if (!configured) {
        configured = util::ReadEnvironmentVariable("FBZZ_VEGETATION_BENCH_COUNT");
    }
    if (configured) {
        count = static_cast<uint32_t>(std::strtoul(configured, nullptr, 10));
    }
    ASSERT_GE(count, 64u);
    ASSERT_LE(count, 1048576u);
    const auto scene = Scene(count);
    std::vector<InstanceMeasurement> results;
    for (int mode=0;mode<3;++mode) {
        constexpr const char* MEASUREMENT_MODES[] = {"individual", "cpu_instanced", "gpu_indirect"};
        InstanceMeasurement result;
        result.mode = MEASUREMENT_MODES[mode];
        result.count = count;
        const uint64_t viewId = static_cast<uint64_t>(mode + 1);
        const uint32_t warmup = 8;
        const uint32_t measured = mode == 0 ? 12u : 48u;
        uint64_t firstMeasuredSerial = 0;
        uint64_t lastMeasuredSerial = 0;
        uint64_t lastPhysicalSerial = 0;
        const auto collect = [&] {
            m_bundle.renderer->GpuProfCollect();
            const auto& snapshot = m_bundle.renderer->GpuProfGetSnapshot();
            if (!snapshot.available || !snapshot.complete || snapshot.physicalFrameSerial == lastPhysicalSerial) {
                return;
            }
            lastPhysicalSerial = snapshot.physicalFrameSerial;

            // 描画モードに対応するビューから、測定区間内の GPU パスだけを集める。
            for (const auto& pass : snapshot.passes) {
                if (!pass.available || pass.name != "InstanceFrame" || pass.metadata.viewId != viewId) {
                    continue;
                }
                const uint64_t frameSerial = pass.metadata.applicationFrameSerial;
                const bool inMeasurement = firstMeasuredSerial != 0
                    && frameSerial >= firstMeasuredSerial && frameSerial <= lastMeasuredSerial;
                if (inMeasurement) {
                    result.gpu.push_back(pass.gpuMs);
                }
            }
        };
        for (uint32_t i=0;i<warmup+measured+8;++i) {
            Begin();
            collect();
            const bool measurement = i >= warmup && i < warmup + measured;
            if (measurement) {
                if (firstMeasuredSerial == 0) {
                    firstMeasuredSerial = m_resources->Lifetime().FrameStamp();
                }
                lastMeasuredSerial = m_resources->Lifetime().FrameStamp();
            }
            r::GpuProfilerViewMetadata metadata;
            metadata.applicationFrameSerial = m_resources->Lifetime().FrameStamp();
            metadata.viewId = viewId;
            metadata.sceneGeneration = 1;
            metadata.planGeneration = 1;
            metadata.resourceEpoch = m_resources->Lifetime().CurrentEpoch().GetGeneration();
            metadata.width = m_width;
            metadata.height = m_height;
            ASSERT_TRUE(m_bundle.renderer->GpuProfBeginView(metadata));
            const auto start = std::chrono::steady_clock::now();
            m_bundle.renderer->GpuProfBeginPass("InstanceFrame");
            Draw(scene, mode);
            const uint32_t draws = m_draws;
            const uint64_t uploads = m_uploadBytes;
            Draw(scene, mode, true);
            m_bundle.renderer->GpuProfEndPass("InstanceFrame");
            const auto finish = std::chrono::steady_clock::now();
            m_bundle.renderer->GpuProfEndView();
            End();
            if (measurement) {
                result.cpu.push_back(std::chrono::duration<double, std::milli>(finish - start).count());
                result.draws = draws + m_draws;
                result.uploadBytes = uploads + m_uploadBytes;
            }
            collect();
        }
        Read();
        collect();
        ASSERT_GE(result.gpu.size(), measured / 2);
        results.push_back(std::move(result));
    }
    const char* configuredReport=util::ReadEnvironmentVariable("FBZZ_INSTANCE_BENCH_REPORT");
    if (!configuredReport) {
        configuredReport = util::ReadEnvironmentVariable("FBZZ_VEGETATION_BENCH_REPORT");
    }
    const auto path=configuredReport && configuredReport[0] ? std::filesystem::path(configuredReport)
        : std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT).parent_path().parent_path()/"Scratch/InstancedMeshBenchmark.json";
    std::ofstream output(path);
    ASSERT_TRUE(output);
    output << "{\"schema\":\"fbzz-instanced-mesh-benchmark/1\",\"resolution\":[1920,1080],\"scope\":\"production GBuffer and one shadow view, steady submission and GPU timestamps, excludes Present\",\"results\":[";
    for (size_t i=0;i<results.size();++i) {
        const auto& value = results[i];
        const double cpu = Percentile(value.cpu, 0.5), gpu = Percentile(value.gpu, 0.5);
        output<<(i ? "," : "")<<"{\"mode\":\""<<value.mode<<"\",\"instances\":"<<value.count<<",\"draws\":"<<value.draws<<",\"placementUploadBytes\":"<<value.uploadBytes
            <<",\"cpuMedianMs\":"<<cpu<<",\"cpuP95Ms\":"<<Percentile(value.cpu,0.95)<<",\"gpuMedianMs\":"<<gpu<<",\"gpuP95Ms\":"<<Percentile(value.gpu,0.95)<<",\"gpuSamples\":"<<value.gpu.size()<<"}";
        std::printf("INSTANCE_BENCH mode=%s cpu_ms=%.4f gpu_ms=%.4f draws=%u uploads=%llu samples=%zu\n",value.mode.c_str(),cpu,gpu,value.draws,static_cast<unsigned long long>(value.uploadBytes),value.gpu.size());
    }
    output << "]}\n";
    output.close();
    EXPECT_TRUE(output);
    RecordProperty("instanced_mesh_benchmark_report", path.generic_string());
}
} /// @note namespace fbzz::tests
