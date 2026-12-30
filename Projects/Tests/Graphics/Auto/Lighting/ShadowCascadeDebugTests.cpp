/// @file    ShadowCascadeDebugTests.cpp
/// @brief   影のカスケードの色分け表示が、描画方式によらず不透明物の全体へ掛かることを、GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <algorithm>
#include <array>
#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {

namespace r = renderer;

constexpr uint32_t VIEW_SIZE = 64; ///< 描く画面の 1 辺 (px)。

/// @brief 不透明物 1 つと半透明物 1 つを置いたビューを、製品と同じ順序で偽の描画器に描かせる。
class ShadowCascadeDebugTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_device.m_measureAllocations = true;
        m_device.m_supportRenderTargetTextures = true;
        m_settings.postProcess.ambientOcclusion.enabled = false;
        m_settings.shadow.cascadeCount = 4;
        m_settings.shadow.debugVisualizeCascades = true;

        const std::array<r::Vertex, 3> vertices{};
        const std::array<uint32_t, 3> indices{0, 1, 2};
        m_vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        m_indexBuffer = m_resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        m_opaqueShader = m_resources.Shaders().Load("CascadeOpaqueFixture.hlsl");
        m_transparentShader = m_resources.Shaders().Load("CascadeTransparentFixture.hlsl");
        m_tintShader = m_resources.Shaders().Load("Assets/Shaders/Debug/ShadowCascadeDebug.hlsl");
    }

    /// @brief Forward でしか描けない物を 1 つ足す。
    /// @param[in,out] inputs 書き込み先のシーン入力。
    /// @param[in] shader 材質のシェーダー。
    /// @param[in] blend 不透明か半透明か。
    void AddObject(r::RenderInputs& inputs, r::ResourceHandle<r::ShaderTag> shader, r::BlendMode blend) const
    {
        const auto index = static_cast<uint32_t>(inputs.items.size());
        r::RenderObject object;
        object.colorEligible = true;
        object.firstItem = index;
        object.itemCount = 1;
        object.boundsCenter = {0, 0, 10};
        object.boundsRadius = 1;
        inputs.geometry.EditObjects().push_back(object);
        r::RenderMeshItem item;
        item.EditGeometry().objectIndex = index;
        item.EditGeometry().vertexBuffer = m_vertexBuffer;
        item.EditGeometry().indexBuffer = m_indexBuffer;
        item.EditGeometry().vertexCount = item.EditGeometry().indexCount = 3;
        item.material.valid = true;
        item.material.shader = shader;
        item.material.capabilities.blend = blend;
        item.material.capabilities.gbufferEquivalentShader = false;
        inputs.items.push_back(item);
    }

    /// @brief 1 フレームを組み立てて実行し、描画命令と HDR の実体を記録する。
    /// @param[in] pipeline 描画方式。
    /// @return 組み立てと実行の両方に成功したら true。
    bool RunFrame(r::RenderingPipeline pipeline)
    {
        m_settings.plan.pipeline = pipeline;
        auto& rendering = m_resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
        auto& shared = m_resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>();
        rendering.PrepareFrame(m_settings);
        const auto output = m_resources.RenderTargets().Create(VIEW_SIZE, VIEW_SIZE, r::RenderTargetDesc{1, r::Format::RGBA8, false});
        auto& view = rendering.View(1);
        if (!rendering.PrepareView(view, m_device, output, m_settings)) {
            return false;
        }
        m_resources.Lifetime().AdvanceFrame();
        rendering.PrepareViewResources(view);

        r::RenderViewInputs context{{}, {m_device, m_resources, m_camera, m_settings, output, ~0u}};
        r::RenderPassOutputs outputs;
        context.width = view.width;
        context.height = view.height;
        context.outputWidth = view.nativeWidth;
        context.outputHeight = view.nativeHeight;
        context.chainOutputRT = output;
        context.frustumCullingEnabled = false;
        context.Lighting().shadowCascadeCount = m_settings.shadow.cascadeCount;
        auto inputs = std::make_shared<r::RenderInputs>();
        AddObject(*inputs, m_opaqueShader, r::BlendMode::OPAQUE_BLEND);
        AddObject(*inputs, m_transparentShader, r::BlendMode::ALPHA_BLEND);
        context.renderInputs = inputs;
        context.frameStamp = m_resources.Lifetime().FrameStamp();
        r::PrepareAdvancedConstants(context, view, {});
        if (!r::PrepareViewRenderPlan(m_resources, m_device, m_settings, view, {shared}).IsValid()) {
            return false;
        }
        static_cast<void>(r::PrepareScreenSpaceViewEffects(context, view, false, 0));
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});
        m_draws.clear();
        m_device.m_drawCalls = &m_draws;
        const bool executed = view.pipeline.Execute(context, outputs);
        m_device.m_drawCalls = nullptr;
        m_hdr = context.resourceRegistry.Target(r::resname::HDR);
        return executed;
    }

    /// @return shader を使う最初の描画命令の位置。無ければ描画命令の数。
    size_t DrawIndex(r::ResourceHandle<r::ShaderTag> shader) const
    {
        const auto found = std::find_if(m_draws.begin(), m_draws.end(), [&](const r::DrawCall& draw) { return draw.shader == shader; });
        return static_cast<size_t>(found - m_draws.begin());
    }

    testkit::ResourceTrackingRenderer m_device; ///< 描画命令を記録する偽の描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の資源。
    r::Camera m_camera; ///< 既定のカメラ。
    r::RenderSettings m_settings; ///< カスケードの色分け表示を有効にした設定。
    r::ResourceHandle<r::BufferTag> m_vertexBuffer; ///< 2 つの物が共有する三角形。
    r::ResourceHandle<r::BufferTag> m_indexBuffer; ///< 同じ三角形の添字。
    r::ResourceHandle<r::ShaderTag> m_opaqueShader; ///< 不透明物のシェーダー。
    r::ResourceHandle<r::ShaderTag> m_transparentShader; ///< 半透明物のシェーダー。
    r::ResourceHandle<r::ShaderTag> m_tintShader; ///< カスケードの色を掛けるシェーダー。
    r::ResourceHandle<r::RenderTargetTag> m_hdr; ///< 最後のフレームの HDR。
    std::vector<r::DrawCall> m_draws; ///< 最後のフレームの描画命令。送った順。
};

/// @brief どの描画方式でも、不透明物が出そろった HDR へ色を掛け、結果を HDR へ書き戻してから半透明物を描く。
TEST_F(ShadowCascadeDebugTest, TintsEveryOpaqueSurfaceInEveryPipeline)
{
    for (const auto pipeline : {r::RenderingPipeline::Forward, r::RenderingPipeline::Deferred}) {
        SCOPED_TRACE(static_cast<int>(pipeline));
        ASSERT_TRUE(RunFrame(pipeline));
        const size_t opaque = DrawIndex(m_opaqueShader);
        const size_t tint = DrawIndex(m_tintShader);
        const size_t transparent = DrawIndex(m_transparentShader);
        ASSERT_LT(opaque, m_draws.size());
        ASSERT_LT(tint, m_draws.size()) << "カスケードの色を掛ける描画が無い";
        ASSERT_LT(transparent, m_draws.size());
        EXPECT_LT(opaque, tint);
        EXPECT_LT(tint + 1, transparent);

        // 色と深度は、不透明物を描き終えた HDR のものを読む。位置の復元と範囲の選択に、カメラと影の定数が要る。
        const auto hdrColor = m_resources.RenderTargets().GetColorTexture(m_hdr, 0);
        const r::DrawCall& draw = m_draws[tint];
        EXPECT_EQ(draw.textures[r::srv::POST_COLOR], hdrColor);
        EXPECT_EQ(draw.textures[r::srv::DEPTH], m_resources.RenderTargets().GetDepthTexture(m_hdr));
        EXPECT_EQ(draw.constantBuffers[r::cb::CAMERA], m_resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>().frameCB);
        EXPECT_EQ(draw.constantBuffers[r::cb::SHADOW], m_resources.Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB);

        // 読みながら書けないので作業用の画像へ描き、直後に写し戻す。
        const r::DrawCall& copy = m_draws[tint + 1];
        EXPECT_EQ(copy.shader, m_resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>().copyColorShader);
        EXPECT_TRUE(copy.textures[r::srv::POST_COLOR].IsValid());
        EXPECT_NE(copy.textures[r::srv::POST_COLOR], hdrColor);
    }
}

/// @brief 表示を切ったとき、または範囲を分けていないときは、色を掛ける描画を 1 回も足さない。
TEST_F(ShadowCascadeDebugTest, AddsNothingWhenThereIsNothingToShow)
{
    m_settings.shadow.debugVisualizeCascades = false;
    ASSERT_TRUE(RunFrame(r::RenderingPipeline::Forward));
    EXPECT_EQ(DrawIndex(m_tintShader), m_draws.size());

    m_settings.shadow.debugVisualizeCascades = true;
    m_settings.shadow.cascadeCount = 1;
    ASSERT_TRUE(RunFrame(r::RenderingPipeline::Forward));
    EXPECT_EQ(DrawIndex(m_tintShader), m_draws.size());
}

} // namespace
} // namespace fbzz::tests
