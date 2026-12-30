/// @file    GBufferLightConstantsTests.cpp
/// @brief   GBuffer へ描く命令が、メッシュと配置物のどちらでも、光の定数を渡すことを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include "../../Fixtures/PassRunFixture.hpp"
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/RenderCullingView.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {
namespace r = renderer;

constexpr uint32_t VIEW_SIZE = 128; ///< 描く画面の一辺 (px)。

/// @brief 標準の材質を持つ、三角形 1 枚の描画項目。
r::RenderMeshItem StandardTriangle(r::ResourceManager& resources)
{
    const std::array<r::Vertex, 3> vertices{};
    const std::array<uint32_t, 3> indices{0, 1, 2};
    r::RenderMeshItem item;
    item.EditGeometry().vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    item.EditGeometry().indexBuffer = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    item.EditGeometry().vertexCount = static_cast<uint32_t>(vertices.size());
    item.EditGeometry().indexCount = static_cast<uint32_t>(indices.size());
    item.material.valid = true;
    item.material.shader = resources.Shaders().Load("GBufferLightConstantsFixture.hlsl");
    item.material.capabilities.gbufferEquivalentShader = true;
    item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
    item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
    item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::ALPHA_CLIP;
    item.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
    return item;
}
} // namespace

/// @brief ゲームが GBuffer のシェーダーを置き換えて、面から出る光を太陽の明るさに合わせられるようにする約束。
TEST(GBufferLightConstantsTest, MeshesAndPlacementsReceiveTheLight)
{
    testkit::ResourceTrackingRenderer device;
    device.m_supportStructuredRegions = true;
    device.m_supportRenderTargetTextures = true;
    r::ResourceManager resources{device};
    r::RenderSettings settings;
    settings.geometry.gpuInstancing = true;
    settings.geometry.bulkInstanceGpuCulling = false;
    r::Camera camera;
    camera.m_position = {0, 0, -10};
    camera.LookAt({0, 0, 0});
    camera.m_projection = r::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 10;
    camera.m_aspect = 1;

    auto scene = std::make_shared<r::RenderInputs>();
    scene->sceneGeneration = 1;
    scene->snapshotSerial = 1;
    r::RenderObject object;
    object.colorEligible = true;
    object.itemCount = 1;
    object.boundsRadius = 1.0f;
    scene->geometry.EditObjects().push_back(object);
    scene->items.push_back(StandardTriangle(resources));

    auto placements = std::make_shared<r::InstanceSetData>();
    placements->placements.push_back({1, {-2, 0, 0}, {0, 0, 0}, {1, 1, 1}, true});
    placements->placements.push_back({2, {2, 0, 0}, {0, 0, 0}, {1, 1, 1}, true});
    r::RenderInstanceInput input;
    input.identity = {1, 1};
    input.localBoundsRadius = 0.2f;
    input.lodCount = 1;
    input.data = placements;
    input.parts.push_back({StandardTriangle(resources), 0});
    scene->EditView().instances.push_back(std::move(input));

    r::RenderViewResources view;
    r::RenderViewInputs context{{}, {device, resources, camera, settings, {}, UINT32_MAX}};
    context.renderInputs = scene;
    context.viewResources = &view;
    context.width = context.height = VIEW_SIZE;
    context.isDeferred = true;
    context.cullingView = r::MakeRenderCullingView(camera, nullptr, 0.0f, 0.0f);
    context.resourceRegistry.BindTarget(r::resname::GBUFFER, resources.RenderTargets().Create(VIEW_SIZE, VIEW_SIZE, r::CameraDepthTargetDesc(3)));
    resources.Lifetime().AdvanceFrame();

    std::vector<r::DrawCall> draws;
    r::RenderPassOutputs outputs;
    r::GBufferPass pass;
    device.m_drawCalls = &draws;
    renderer_test::ExecutePassOutsideGraph(pass, context, outputs);
    device.m_drawCalls = nullptr;

    const auto light = resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>().lightCB;
    ASSERT_TRUE(resources.Get(light));
    ASSERT_EQ(draws.size(), 2u) << "メッシュ 1 つと、配置物 1 セットを描くはず";
    EXPECT_EQ(draws[0].instanceCount, 1u);
    EXPECT_EQ(draws[1].instanceCount, 2u);
    EXPECT_EQ(draws[0].constantBuffers[r::cb::LIGHT], light) << "メッシュに光の定数が無い";
    EXPECT_EQ(draws[1].constantBuffers[r::cb::LIGHT], light) << "配置物に光の定数が無い";
}
} // namespace fbzz::tests
