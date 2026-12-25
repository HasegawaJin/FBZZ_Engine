/// @file    ForwardOpaqueDepthTests.cpp
/// @brief   Deferred で Forward の不透明物を照明より先に描き、その深度を接触影・照明・屈折へ渡すことと、照明のシェーダーの選び方を、GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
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

/// @brief Forward でしか描けない不透明物 1 つと、屈折を使う半透明 1 つを置いたビューを、偽の描画器で実行する。
class ForwardOpaqueDepthTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_device.m_measureAllocations = true;
        m_device.m_recordBindings = true;
        m_device.m_supportRenderTargetTextures = true;
        m_settings.plan.pipeline = r::RenderingPipeline::Deferred;
        m_settings.contactShadow.enabled = true;
        m_settings.postProcess.ambientOcclusion.enabled = false;

        const std::array<r::Vertex, 3> vertices{};
        const std::array<uint32_t, 3> indices{0, 1, 2};
        m_vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        m_indexBuffer = m_resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        m_opaqueShader = m_resources.Shaders().Load("ForwardOpaqueFixture.hlsl");
        // surfaceRefractionPixels を持つシェーダーだけが、退避した色と背後の深度を受け取る。
        r::ShaderVarDesc refraction;
        refraction.name = "surfaceRefractionPixels";
        refraction.varType = r::ShaderVarType::Float;
        m_device.m_shaderDescriptor.vars.push_back(refraction);
        m_refractionShader = m_resources.Shaders().Load("RefractionFixture.hlsl");
        m_device.m_shaderDescriptor.vars.clear();
    }

    /// @brief 置いた物のうち 1 つの描画入力を足す。
    /// @param[in,out] inputs 書き込み先のシーン入力。
    /// @param[in] shader 材質のシェーダー。どちらも GBuffer には入らない。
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

    /// @brief 製品と同じ順序で 1 フレーム実行し、描画命令と深度の実体を記録する。
    bool RunFrame()
    {
        auto& rendering = m_resources.Lifetime().AcquireOwnedSystem<r::RenderResources>();
        auto& shared = m_resources.Lifetime().AcquireOwnedSystem<r::CommonRenderResources>();
        rendering.PrepareFrame(m_settings);
        const auto output = m_resources.RenderTargets().Create(64, 64, r::RenderTargetDesc{1, r::Format::RGBA8, false});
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
        context.lightProbeSH[0] = m_lightProbe;
        auto inputs = std::make_shared<r::RenderInputs>();
        AddObject(*inputs, m_opaqueShader, r::BlendMode::OPAQUE_BLEND);
        AddObject(*inputs, m_refractionShader, r::BlendMode::ALPHA_BLEND);
        context.renderInputs = inputs;
        context.frameStamp = m_resources.Lifetime().FrameStamp();
        r::PrepareAdvancedConstants(context, view, {});
        if (!r::PrepareViewRenderPlan(m_resources, m_device, m_settings, view, {shared}).IsValid()) {
            return false;
        }
        static_cast<void>(r::PrepareScreenSpaceViewEffects(context, view, false, 0));
        r::BuildViewPipeline(view.pipeline, context, view, shared, {});
        m_device.m_events.clear();
        m_draws.clear();
        m_device.m_drawCalls = &m_draws;
        const bool executed = view.pipeline.Execute(context, outputs);
        m_device.m_drawCalls = nullptr;

        m_lightingShader = m_resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().deferredLightingShader;
        m_opaqueDepth = context.resourceRegistry.Target(r::resname::OPAQUE_DEPTH);
        m_gbuffer = context.resourceRegistry.Target(r::resname::GBUFFER);
        return executed;
    }

    /// @return shader を使う最初の描画命令。無ければ nullptr。
    const r::DrawCall* FindDraw(r::ResourceHandle<r::ShaderTag> shader) const
    {
        const auto found = std::find_if(m_draws.begin(), m_draws.end(), [&](const r::DrawCall& draw) { return draw.shader == shader; });
        return found == m_draws.end() ? nullptr : &*found;
    }

    /// @return target の深度を読んだ Compute の回数。
    size_t DispatchesReadingDepth(r::ResourceHandle<r::RenderTargetTag> target)
    {
        const testkit::ResourceTrackingRenderer::BindingKey depth{
            m_resources.Get(target), testkit::ResourceTrackingRenderer::DEPTH_SUB};
        return static_cast<size_t>(std::count_if(m_device.m_events.begin(), m_device.m_events.end(), [&](const auto& event) {
            return event.kind == testkit::ResourceTrackingRenderer::BindingEvent::Kind::DISPATCH
                && std::find(event.sampled.begin(), event.sampled.end(), depth) != event.sampled.end();
        }));
    }

    r::ResourceHandle<r::TextureTag> DepthOf(r::ResourceHandle<r::RenderTargetTag> target)
    {
        return m_resources.RenderTargets().GetDepthTexture(target);
    }

    testkit::ResourceTrackingRenderer m_device; ///< 描画命令と束縛を記録する偽の描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の資源。
    r::Camera m_camera; ///< 既定のカメラ。
    r::RenderSettings m_settings; ///< Deferred と接触影を有効にした設定。
    r::ResourceHandle<r::BufferTag> m_vertexBuffer; ///< 2 つの物が共有する三角形。
    r::ResourceHandle<r::BufferTag> m_indexBuffer; ///< 同じ三角形の添字。
    r::ResourceHandle<r::ShaderTag> m_opaqueShader; ///< Forward でしか描けない不透明物のシェーダー。
    r::ResourceHandle<r::ShaderTag> m_refractionShader; ///< 屈折を使う半透明のシェーダー。
    r::ResourceHandle<r::ShaderTag> m_lightingShader; ///< 最後のフレームの照明のシェーダー。
    r::ResourceHandle<r::TextureTag> m_lightProbe; ///< ビューへ渡すライトプローブ。無効ならプローブの無いビュー。
    r::ResourceHandle<r::RenderTargetTag> m_opaqueDepth; ///< 最後のフレームの、全不透明物の深度。
    r::ResourceHandle<r::RenderTargetTag> m_gbuffer; ///< 最後のフレームの GBuffer。
    std::vector<r::DrawCall> m_draws; ///< 最後のフレームの描画命令。送った順。
};

/// @brief Forward の不透明物は照明より先に描かれ、その深度を接触影・照明・屈折が読む。
TEST_F(ForwardOpaqueDepthTest, ReachesContactShadowLightingAndRefraction)
{
    ASSERT_TRUE(RunFrame());
    const auto* opaque = FindDraw(m_opaqueShader);
    const auto* lighting = FindDraw(m_lightingShader);
    const auto* refraction = FindDraw(m_refractionShader);
    ASSERT_NE(opaque, nullptr);
    ASSERT_NE(lighting, nullptr);
    ASSERT_NE(refraction, nullptr);
    EXPECT_LT(opaque, lighting);
    EXPECT_LT(lighting, refraction);

    // 全不透明物の深度は 1 枚だけで、3 つの読み手が同じものを読む。
    ASSERT_TRUE(m_opaqueDepth.IsValid());
    const auto depth = DepthOf(m_opaqueDepth);
    ASSERT_TRUE(depth.IsValid());
    EXPECT_EQ(lighting->textures[r::srv::SCENE_DEPTH], depth);
    EXPECT_EQ(lighting->textures[r::srv::DEPTH], DepthOf(m_gbuffer));
    EXPECT_EQ(refraction->textures[r::srv::DEPTH], depth);
    EXPECT_EQ(DispatchesReadingDepth(m_opaqueDepth), 1u);
    EXPECT_EQ(DispatchesReadingDepth(m_gbuffer), 0u);

    // 不透明物そのものには、自分の深度が無いマスクを渡さない。
    const auto white = m_resources.Textures().GetWhite();
    EXPECT_EQ(opaque->textures[r::srv::SCREEN_AO], white);
    EXPECT_EQ(opaque->textures[r::srv::CONTACT_SHADOW], white);
}

/// @brief 深度のコピーを止めた構成では、読み手が GBuffer の深度へ戻り、フレームは失敗しない。
TEST_F(ForwardOpaqueDepthTest, FallsBackToTheGBufferWhenTheCopyIsDisabled)
{
    r::RenderPassOverride disabled;
    disabled.name = "DeferredOpaqueDepth";
    disabled.enabled = false;
    m_settings.graph.passOverrides = {disabled};
    ASSERT_TRUE(RunFrame());
    const auto* lighting = FindDraw(m_lightingShader);
    const auto* refraction = FindDraw(m_refractionShader);
    ASSERT_NE(lighting, nullptr);
    ASSERT_NE(refraction, nullptr);
    EXPECT_FALSE(lighting->textures[r::srv::SCENE_DEPTH].IsValid());
    EXPECT_EQ(refraction->textures[r::srv::DEPTH], DepthOf(m_gbuffer));
    EXPECT_EQ(DispatchesReadingDepth(m_gbuffer), 1u);
}

/// @brief ライトプローブのあるビューだけ、その計算を持つシェーダーで照らす。
TEST_F(ForwardOpaqueDepthTest, LightingReadsTheProbesWithTheShaderThatKnowsThem)
{
    ASSERT_TRUE(RunFrame());
    const auto mediumShader = m_resources.Lifetime().AcquireOwnedSystem<r::DeferredResources>().deferredLightingMediumShader;
    ASSERT_TRUE(mediumShader.IsValid());
    ASSERT_NE(mediumShader, m_lightingShader);
    EXPECT_NE(FindDraw(m_lightingShader), nullptr);
    EXPECT_EQ(FindDraw(mediumShader), nullptr);

    m_lightProbe = m_resources.Textures().GetWhite();
    ASSERT_TRUE(RunFrame());
    EXPECT_EQ(FindDraw(m_lightingShader), nullptr);
    const auto* lighting = FindDraw(mediumShader);
    ASSERT_NE(lighting, nullptr);
    EXPECT_EQ(lighting->textures[r::srv::LIGHT_PROBE_SH], m_lightProbe);
}

/// @brief 水域の表と内側・外側のライトプローブは、どれか 1 つでも結び付いていれば計算を持つシェーダーを選ぶ。光源を標本で間引くビューも同じ。
/// @note 計算を持つシェーダーを読めていなければ、省いた版で描く。
TEST(LightingShaderSelectionTest, AnyBoundMediumNeedsTheFullShader)
{
    r::DeferredResources deferred;
    deferred.deferredLightingShader.id = 1;
    deferred.deferredLightingMediumShader.id = 2;
    const auto select = [&](const auto& bind, r::ClusterLightMode mode = r::ClusterLightMode::Clustered) {
        r::DrawCall draw;
        bind(draw);
        return r::SelectLightingShader(deferred, draw, mode);
    };
    const auto bindNothing = [](r::DrawCall&) {};
    const auto bindWater = [](r::DrawCall& draw) {
        draw.auxiliaryPsBuffers[r::AuxiliaryPixelBufferIndex(r::srv::WATER_MEDIUM_TABLE)].id = 3;
    };
    const auto bindInnerProbe = [](r::DrawCall& draw) { draw.textures[r::srv::LIGHT_PROBE_SH].id = 3; };
    const auto bindOuterProbe = [](r::DrawCall& draw) { draw.textures[r::srv::LIGHT_PROBE_SH_OUTER].id = 3; };
    EXPECT_EQ(select(bindNothing), deferred.deferredLightingShader);
    EXPECT_EQ(select(bindWater), deferred.deferredLightingMediumShader);
    EXPECT_EQ(select(bindInnerProbe), deferred.deferredLightingMediumShader);
    EXPECT_EQ(select(bindOuterProbe), deferred.deferredLightingMediumShader);
    EXPECT_EQ(select(bindNothing, r::ClusterLightMode::Legacy), deferred.deferredLightingShader);
    EXPECT_EQ(select(bindNothing, r::ClusterLightMode::Linear), deferred.deferredLightingShader);
    EXPECT_EQ(select(bindNothing, r::ClusterLightMode::SAMPLED), deferred.deferredLightingMediumShader);

    deferred.deferredLightingMediumShader = {};
    EXPECT_EQ(select(bindWater), deferred.deferredLightingShader);
}

} // namespace
} // namespace fbzz::tests
