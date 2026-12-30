/// @file    ForwardDepthFirstTests.cpp
/// @brief   Deferred の Forward 描画で、色より先に深度だけを描く物の選び方と、その描画命令を、GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include "../../Fixtures/PassRunFixture.hpp"
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <array>
#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {

namespace r = renderer;

constexpr uint32_t VIEW_HEIGHT = 1000; ///< 描く画面の高さ (px)。
constexpr float ORTHO_HEIGHT = 10.0f; ///< 平行投影で画面の高さに写る長さ (m)。1 m が 100 px に写る。
constexpr float WIDE_RADIUS = 5.0f; ///< 画面いっぱいに写る物の半径 (m)。直径は 1000 px。
/// @brief WIDE_RADIUS の物で、三角形 1 枚が 2.5 px を受け持つ細かさ。
constexpr uint32_t FINEST_TRIANGLES = 400'000;

/// @brief 物 1 つの置き方と材質。
struct Solid {
    float distance = 20.0f; ///< カメラからの距離 (m)。
    float radius = WIDE_RADIUS; ///< 境界球の半径 (m)。
    uint32_t triangles = 1; ///< 三角形の数。
    r::ShaderOpacityContract opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT; ///< 画素を捨てるかの宣言。
    float lodDither = 0.0f; ///< LOD の切り替わりで画素を間引く割合。
    bool doubleSided = false; ///< 両面を描くか。
    int32_t depthBias = 0; ///< 色の描画の深度バイアス。
    float depthBiasSlope = 0.0f; ///< 色の描画の、深度勾配に掛けるバイアス。
    r::BlendMode blend = r::BlendMode::OPAQUE_BLEND; ///< 下の色との混ぜ方。混ぜる物は半透明のパスが描く。
};

/// @brief 物を並べて、偽の描画器で Deferred の Forward 描画のパスを 1 回実行する。
class ForwardDepthFirstTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_device.m_supportRenderTargetTextures = true;
        const std::array<r::Vertex, 3> vertices{};
        const std::array<uint32_t, 3> indices{0, 1, 2};
        m_vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        m_indexBuffer = m_resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        m_shader = m_resources.Shaders().Load("ForwardDepthFirstFixture.hlsl");
        m_target = m_resources.RenderTargets().Create(VIEW_HEIGHT, VIEW_HEIGHT);
        m_camera.m_position = {0, 0, 0};
        m_camera.LookAt({0, 0, 1});
        m_camera.m_projection = r::ProjectionMode::Orthographic;
        m_camera.m_orthoHeight = ORTHO_HEIGHT;
    }

    /// @brief 並べた順に渡した物を描き、送られた描画命令を返す。
    /// @tparam Pass 実行するパス。
    template<typename Pass = r::DeferredForwardOpaquePass>
    std::vector<r::DrawCall> Draw(const std::vector<Solid>& solids)
    {
        auto scene = std::make_shared<r::RenderInputs>();
        m_materials.clear();
        for (const Solid& solid : solids) {
            const auto index = static_cast<uint32_t>(scene->items.size());
            r::RenderObject object;
            object.colorEligible = true;
            object.firstItem = index;
            object.itemCount = 1;
            object.sourceIndex = index;
            object.boundsCenter = object.sortPosition = {0, 0, solid.distance};
            object.boundsRadius = solid.radius;
            object.lodDither = solid.lodDither;
            scene->geometry.EditObjects().push_back(object);
            r::RenderMeshItem item;
            item.EditGeometry().objectIndex = index;
            item.EditGeometry().vertexBuffer = m_vertexBuffer;
            item.EditGeometry().indexBuffer = m_indexBuffer;
            item.EditGeometry().vertexCount = 3;
            item.EditGeometry().indexCount = solid.triangles * 3;
            item.material.valid = true;
            item.material.shader = m_shader;
            // 描いた物を見分けられるよう、材質の定数を物ごとに分ける。
            item.material.paramsBuffer = m_materials.emplace_back(m_resources.Buffers().CreateConstant(256));
            item.material.shaderCapabilities.opacity = solid.opacity;
            item.material.capabilities.gbufferEquivalentShader = false;
            item.material.capabilities.blend = solid.blend;
            item.material.doubleSided = solid.doubleSided;
            item.material.depthBias = solid.depthBias;
            item.material.depthBiasSlope = solid.depthBiasSlope;
            scene->items.push_back(item);
        }

        auto& view = m_resources.Lifetime().AcquireOwnedSystem<r::RenderResources>().View(1);
        r::RenderViewInputs context{{}, {m_device, m_resources, m_camera, m_settings, m_target, ~0u}};
        context.renderInputs = scene;
        context.viewResources = &view;
        context.width = context.height = VIEW_HEIGHT;
        context.isDeferred = true;
        context.frustumCullingEnabled = false;
        context.resourceRegistry.BindTarget(r::resname::HDR, m_target);
        r::RenderPassOutputs outputs;
        std::vector<r::DrawCall> draws;
        m_device.m_drawCalls = &draws;
        Pass pass;
        renderer_test::ExecutePassOutsideGraph(pass, context, outputs);
        m_device.m_drawCalls = nullptr;
        EXPECT_EQ(outputs.stats.drawCalls, draws.size());
        return draws;
    }

    /// @return 描画命令が使う描画状態。
    r::PipelineStateDesc StateOf(const r::DrawCall& draw)
    {
        const auto* state = m_resources.Get(draw.pipelineState);
        EXPECT_NE(state, nullptr);
        return state ? state->GetDesc() : r::PipelineStateDesc{};
    }

    /// @brief 送られた描画命令の、深度の扱いを順に並べる。
    std::vector<r::DepthMode> DepthModes(const std::vector<r::DrawCall>& draws)
    {
        std::vector<r::DepthMode> modes;
        for (const auto& draw : draws) {
            modes.push_back(StateOf(draw).depth);
        }
        return modes;
    }

    testkit::ResourceTrackingRenderer m_device; ///< 描画命令を記録する偽の描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の資源。
    r::Camera m_camera; ///< 1 m が 100 px に写る平行投影のカメラ。
    r::RenderSettings m_settings; ///< 既定の描画設定。
    r::ResourceHandle<r::BufferTag> m_vertexBuffer; ///< すべての物が共有する三角形。
    r::ResourceHandle<r::BufferTag> m_indexBuffer; ///< 同じ三角形の添字。
    r::ResourceHandle<r::ShaderTag> m_shader; ///< Forward でしか描けないシェーダー。
    r::ResourceHandle<r::RenderTargetTag> m_target; ///< 色と深度を持つ描画先。
    std::vector<r::ResourceHandle<r::ConstantBufferTag>> m_materials; ///< 最後に描いた物の、材質の定数。並べた順。
};

/// @brief 画素を捨てない大きな物は、どの物の色よりも先に全部の深度を描き、色は今までどおりの順と設定で描く。
TEST_F(ForwardDepthFirstTest, DrawsEveryDepthBeforeTheFirstColor)
{
    const auto draws = Draw({{.distance = 30.0f}, {.distance = 20.0f}});
    ASSERT_EQ(DepthModes(draws), (std::vector{r::DepthMode::DEPTH_PREPASS, r::DepthMode::DEPTH_PREPASS,
        r::DepthMode::DEPTH_ON, r::DepthMode::DEPTH_ON}));
    for (size_t index = 0; index < 2; ++index) {
        // 深度と色は、同じ形を同じ入力で描く。違うのは描画状態だけ。
        const auto& depth = draws[index];
        const auto& color = draws[index + 2];
        EXPECT_EQ(depth.shader, color.shader);
        EXPECT_EQ(depth.vertexBuffer, color.vertexBuffer);
        EXPECT_EQ(depth.indexBuffer, color.indexBuffer);
        EXPECT_EQ(depth.indexCount, color.indexCount);
        EXPECT_EQ(depth.constantBuffers, color.constantBuffers);
        EXPECT_EQ(depth.textures, color.textures);
        EXPECT_NE(depth.pipelineState, color.pipelineState);
    }
    // 2 番目に並べた物のほうが手前なので、先に描く。
    EXPECT_EQ(draws[2].constantBuffers[r::cb::MATERIAL], m_materials[1]);
    EXPECT_EQ(draws[3].constantBuffers[r::cb::MATERIAL], m_materials[0]);
}

/// @brief 先に書く深度は、色の描画より少しだけ奥に置く。等しい深度は「手前なら描く」の判定に落ちて、色が抜ける。
TEST_F(ForwardDepthFirstTest, PutsTheEarlyDepthSlightlyBehindTheSurface)
{
    for (const bool doubleSided : {false, true}) {
        SCOPED_TRACE(doubleSided);
        const auto draws = Draw({{.doubleSided = doubleSided, .depthBias = 100, .depthBiasSlope = 1.5f}});
        ASSERT_EQ(draws.size(), 2u);
        const auto early = StateOf(draws[0]);
        const auto color = StateOf(draws[1]);
        EXPECT_LT(early.depthBias, color.depthBias);
        EXPECT_GT(early.depthBias, color.depthBias - 100);
        EXPECT_EQ(early.depthBiasSlope, color.depthBiasSlope);
        EXPECT_EQ(early.rasterizer, color.rasterizer);
        EXPECT_EQ(color.depth, r::DepthMode::DEPTH_ON);
        EXPECT_EQ(color.depthBias, 100);
    }
}

/// @brief 画素を捨てるかもしれない物、小さく写る物、三角形が細かすぎる物は、今までどおり 1 回だけ描く。
TEST_F(ForwardDepthFirstTest, DrawsOnceWhenTheDepthCouldBeWrongOrWouldNotPay)
{
    struct Case {
        const char* reason; ///< 先に描かない理由。
        Solid solid; ///< 描く物。
    };
    const Case cases[]{
        {"undeclared shader", {.opacity = r::ShaderOpacityContract::UNKNOWN}},
        {"cut-out shader", {.opacity = r::ShaderOpacityContract::ALPHA_CLIP}},
        {"thinned out while the detail level changes", {.lodDither = 0.5f}},
        {"thinned out on the coarse side", {.lodDither = -0.5f}},
        {"158 px across", {.radius = 0.79f}},
        {"triangles too fine", {.triangles = FINEST_TRIANGLES + 1000}},
    };
    for (const auto& test : cases) {
        SCOPED_TRACE(test.reason);
        EXPECT_EQ(DepthModes(Draw({test.solid})), (std::vector{r::DepthMode::DEPTH_ON}));
    }

    // 境目のすぐ内側は、先に描く。
    const std::vector depthFirst{r::DepthMode::DEPTH_PREPASS, r::DepthMode::DEPTH_ON};
    EXPECT_EQ(DepthModes(Draw({{.radius = 0.81f}})), depthFirst);
    EXPECT_EQ(DepthModes(Draw({{.triangles = FINEST_TRIANGLES - 1000}})), depthFirst);
}

/// @brief 遠近のあるカメラでは、同じ物でも近ければ先に描き、遠ければ 1 回だけ描く。カメラを包む物は先に描く。
TEST_F(ForwardDepthFirstTest, MeasuresTheSizeOnTheScreen)
{
    m_camera.m_projection = r::ProjectionMode::Perspective;
    m_camera.m_fovY = 60.0f;
    const std::vector depthFirst{r::DepthMode::DEPTH_PREPASS, r::DepthMode::DEPTH_ON};
    // 縦 60 度では、奥行き 1 m の所の 1 m が 1000 / (2 tan 30°) = 866 px に写る。
    EXPECT_EQ(DepthModes(Draw({{.distance = 20.0f, .radius = 2.0f}})), depthFirst);
    EXPECT_EQ(DepthModes(Draw({{.distance = 30.0f, .radius = 2.0f}})), (std::vector{r::DepthMode::DEPTH_ON}));
    EXPECT_EQ(DepthModes(Draw({{.distance = 0.5f, .radius = 2.0f}})), depthFirst);
}

/// @brief 半透明の物は、画素を捨てないシェーダーでも深度を先に描かない。描くと、透けて見えるはずの奥の物が消える。
TEST_F(ForwardDepthFirstTest, NeverDrawsTheDepthOfTransparentSurfaces)
{
    const auto draws = Draw<r::DeferredForwardTransparentPass>({{.blend = r::BlendMode::ALPHA_BLEND}});
    ASSERT_EQ(draws.size(), 1u);
    EXPECT_NE(StateOf(draws[0]).depth, r::DepthMode::DEPTH_PREPASS);
}

/// @brief 線だけの表示は面を埋めないので、深度を先に描かない。
TEST_F(ForwardDepthFirstTest, DrawsOnceInTheWireframeView)
{
    m_settings.plan.viewMode = r::ViewMode::WireframeLit;
    EXPECT_EQ(Draw({Solid{}}).size(), 1u);
}

} // namespace
} // namespace fbzz::tests
