/// @file    PassPipelineRequestTests.cpp
/// @brief   描画パスの RequestPipelines が、Execute の描画と同じ (シェーダー, PSO 記述, 描画先) を要求することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求に無い PSO を Execute が引くと、描画中に PSO が作られてパス名ごとに警告が出る。
/// @note GPU を使わず、描画命令を記録する fake backend で「Execute が出した描画の組が要求の部分集合」であることを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Lighting/LightCookiePass.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyPass.hpp>
#include <Graphics/Features/Geometry/Lighting/SunMoonPass.hpp>
#include <Graphics/Features/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include "Features/Geometry/GeometryPipelineRequests.hpp"

#include <algorithm>
#include <vector>

namespace fbzz::tests {
namespace {

namespace r = renderer;

class PassPipelineRequestTest : public testkit::Fixture {
protected:
    /// @brief 描画先として使う小さな RT を作る。
    r::ResourceHandle<r::RenderTargetTag> MakeTarget()
    {
        return m_resources.RenderTargets().Create(16, 16, r::CameraDepthTargetDesc(1));
    }

    /// @brief 名前を付けたシェーダーを読み込む。fake backend は名前ごとに別のハンドルを返す。
    r::ResourceHandle<r::ShaderTag> MakeShader(const char* name) { return m_resources.Shaders().Load(name); }

    r::ResourceHandle<r::PipelineStateTag> MakeState() { return m_resources.Pipelines().Create({}); }

    /// @brief パスの要求を集める。
    std::vector<r::PipelineRequest> Collect(const r::IRenderPass& pass)
    {
        r::PipelineRequestSink sink;
        pass.RequestPipelines(sink, m_context);
        return sink.Requests();
    }

    /// @brief 要求の中に、指定の (シェーダー, PSO 記述, 描画先) があるか。
    static bool Has(const std::vector<r::PipelineRequest>& requests, r::ResourceHandle<r::ShaderTag> shader,
                    r::ResourceHandle<r::PipelineStateTag> state, r::ResourceHandle<r::RenderTargetTag> target)
    {
        return std::any_of(requests.begin(), requests.end(), [&](const r::PipelineRequest& request) {
            return request.shader == shader && request.pipelineState == state && request.target == target;
        });
    }

    /// @brief Execute を走らせ、Submit された描画命令を記録して返す。
    std::vector<r::DrawCall> ExecuteAndRecord(r::IRenderPass& pass)
    {
        std::vector<r::DrawCall> calls;
        m_device.m_drawCalls = &calls;
        auto access = m_context.Res();
        pass.Execute(access, m_context, m_contextOutputs);
        m_device.m_drawCalls = nullptr;
        return calls;
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない backend。Submit を記録できる。
    r::ResourceManager m_resources{m_device}; ///< 資源の作成先。
    r::Camera m_camera; ///< 描画に使うカメラ。
    r::RenderSettings m_settings; ///< 既定の描画設定。
    r::RenderPassHandles m_handles; ///< パスが引くハンドルの束。
    r::RenderViewInputs m_context{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u, m_handles}}; ///< 検証するパスへ渡す文脈。
    r::RenderPassOutputs m_contextOutputs; ///< パスの実行結果の書き込み先。
};

} // namespace

/// @brief 無効なシェーダー・PSO 記述の要求は捨て、描画先と重複の扱いは Add の規則に従う。
TEST_F(PassPipelineRequestTest, RequestDrawPipelineDropsInvalidRequestsAndKeepsTarget)
{
    const auto shader = MakeShader("DropA.hlsl");
    const auto state = MakeState();
    const auto target = MakeTarget();
    ASSERT_TRUE(shader.IsValid() && state.IsValid() && target.IsValid());

    r::PipelineRequestSink sink;
    renderer::RequestDrawPipeline(sink, {}, state, target);
    renderer::RequestDrawPipeline(sink, shader, {}, target);
    EXPECT_TRUE(sink.Requests().empty());

    renderer::RequestDrawPipeline(sink, shader, state, target);
    renderer::RequestDrawPipeline(sink, shader, state, target);
    ASSERT_EQ(sink.Requests().size(), 1u);
    EXPECT_EQ(sink.Requests()[0].target, target);
    EXPECT_EQ(sink.Requests()[0].topology, r::PrimitiveTopology::TRIANGLE_LIST);
}

/// @brief DeferredDepthCopy が Submit する深度コピーは、要求に含まれる (描画中の PSO 作成が 0)。
TEST_F(PassPipelineRequestTest, DeferredDepthCopyRequestsTheDrawItSubmits)
{
    const auto hdr = MakeTarget();
    const auto gbuffer = MakeTarget();
    m_handles.depthCopyShader = MakeShader("DepthCopyA.hlsl");
    m_handles.defaultPSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);
    m_context.resourceRegistry.BindTarget(r::resname::GBUFFER, gbuffer);

    r::DeferredDepthCopyPass pass;
    const auto requests = Collect(pass);
    EXPECT_TRUE(Has(requests, m_handles.depthCopyShader, m_handles.defaultPSO, hdr));

    const auto calls = ExecuteAndRecord(pass);
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_TRUE(Has(requests, calls[0].shader, calls[0].pipelineState, hdr));
}

/// @brief DecalDepthCopy は描画先が DECAL_DEPTH で、Submit する描画が要求に含まれる。
TEST_F(PassPipelineRequestTest, DecalDepthCopyRequestsTheDrawItSubmits)
{
    const auto decalDepth = MakeTarget();
    const auto hdr = MakeTarget();
    m_handles.depthCopyShader = MakeShader("DepthCopyB.hlsl");
    m_handles.defaultPSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::DECAL_DEPTH, decalDepth);
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    r::DecalDepthCopyPass pass;
    const auto requests = Collect(pass);
    EXPECT_TRUE(Has(requests, m_handles.depthCopyShader, m_handles.defaultPSO, decalDepth));
    EXPECT_FALSE(Has(requests, m_handles.depthCopyShader, m_handles.defaultPSO, hdr));

    const auto calls = ExecuteAndRecord(pass);
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_TRUE(Has(requests, calls[0].shader, calls[0].pipelineState, decalDepth));
}

/// @brief Sky と SunMoon は HDR へ描く。
TEST_F(PassPipelineRequestTest, SkyAndSunMoonRequestTheHdrDraws)
{
    const auto hdr = MakeTarget();
    m_handles.skyShader = MakeShader("Sky.hlsl");
    m_handles.skyPSO = MakeState();
    m_handles.sunMoonShader = MakeShader("SunMoon.hlsl");
    m_handles.sunMoonPSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    EXPECT_TRUE(Has(Collect(r::SkyPass{}), m_handles.skyShader, m_handles.skyPSO, hdr));
    EXPECT_TRUE(Has(Collect(r::SunMoonPass{}), m_handles.sunMoonShader, m_handles.sunMoonPSO, hdr));
}

/// @brief DeferredLighting はライティングの全画面描画を HDR へ要求し、ステンシル影の光源が無ければ影ボリュームは要求しない。
TEST_F(PassPipelineRequestTest, DeferredLightingRequestsTheLightingDrawOnly)
{
    const auto hdr = MakeTarget();
    m_handles.deferredLightingShader = MakeShader("DeferredLighting.hlsl");
    m_handles.postprocPSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    const auto requests = Collect(r::DeferredLightingPass{});
    EXPECT_TRUE(Has(requests, m_handles.deferredLightingShader, m_handles.postprocPSO, hdr));
    EXPECT_EQ(requests.size(), 1u);
}

/// @brief LensFlare は加算の PSO でフレアを HDR へ描く。
TEST_F(PassPipelineRequestTest, LensFlareRequestsTheFlareDraw)
{
    const auto hdr = MakeTarget();
    m_handles.lensFlareShader = MakeShader("LensFlare.hlsl");
    m_handles.lensFlarePSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    EXPECT_TRUE(Has(Collect(r::LensFlarePass{}), m_handles.lensFlareShader, m_handles.lensFlarePSO, hdr));
}

/// @brief SSR の反射解決は HDR へ全画面描画する。非同期キュー内で合成しない構成では SSRPass は要求しない。
TEST_F(PassPipelineRequestTest, SsrResolveRequestsTheCompositeDraw)
{
    const auto hdr = MakeTarget();
    m_handles.ssrResolveShader = MakeShader("SsrResolve.hlsl");
    m_handles.causticsPSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    EXPECT_TRUE(Has(Collect(r::SSRResolvePass{}), m_handles.ssrResolveShader, m_handles.causticsPSO, hdr));
    // 設定で TAA が有効なら合成は SSRResolve のパスが行うので、SSRPass 自身は要求しない。
    m_settings.taa.enabled = true;
    EXPECT_TRUE(Collect(r::SSRPass{}).empty());
}

/// @brief Velocity は速度 RT へ、通常・束ね描き・スキンドのシェーダーを同じ不透明 PSO 記述で要求する。
TEST_F(PassPipelineRequestTest, VelocityRequestsEveryVariantOnTheVelocityTarget)
{
    const auto velocity = MakeTarget();
    const auto hdr = MakeTarget();
    m_handles.velocityShader = MakeShader("Velocity.hlsl");
    m_handles.velocityInstancedShader = MakeShader("VelocityInstanced.hlsl");
    m_handles.velocitySkinnedShader = MakeShader("VelocitySkinned.hlsl");
    m_context.resourceRegistry.BindTarget(r::resname::VELOCITY, velocity);
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    m_settings.gpuInstancing = true;
    const auto instanced = Collect(r::VelocityPass{});
    ASSERT_EQ(instanced.size(), 3u);
    for (const auto& request : instanced) {
        EXPECT_EQ(request.target, velocity);
        EXPECT_EQ(request.pipelineState, instanced[0].pipelineState);
    }

    // 束ね描きを切ると、束ね描き用のシェーダーは要求しない。
    m_settings.gpuInstancing = false;
    const auto plain = Collect(r::VelocityPass{});
    EXPECT_EQ(plain.size(), 2u);
}

/// @brief ObjectMask は選択マスク RT だけへ、マスクのシェーダーを要求する。
TEST_F(PassPipelineRequestTest, ObjectMaskRequestsMaskShadersOnTheMaskTarget)
{
    const auto mask = MakeTarget();
    m_handles.objectMaskShader = MakeShader("ObjectMask.hlsl");
    m_handles.objectMaskSkinnedShader = MakeShader("ObjectMaskSkinned.hlsl");
    m_handles.objectMaskInstancedShader = MakeShader("ObjectMaskInstanced.hlsl");
    m_handles.selectionMaskPSO = MakeState();

    // 描画先が登録されていない間は、バックバッファ向けの無駄な PSO を作らない。
    EXPECT_TRUE(Collect(r::ObjectMaskPass{}).empty());

    m_context.resourceRegistry.BindTarget(r::resname::OBJECT_MASK, mask);
    const auto requests = Collect(r::ObjectMaskPass{});
    EXPECT_TRUE(Has(requests, m_handles.objectMaskShader, m_handles.selectionMaskPSO, mask));
    EXPECT_TRUE(Has(requests, m_handles.objectMaskSkinnedShader, m_handles.selectionMaskPSO, mask));
    EXPECT_TRUE(Has(requests, m_handles.objectMaskInstancedShader, m_handles.selectionMaskPSO, mask));
}

/// @brief 場面の入力が無い間、材質メッシュの透明・不透明パスは何も要求しない。
TEST_F(PassPipelineRequestTest, MeshPassesRequestNothingWithoutSceneInput)
{
    const auto hdr = MakeTarget();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    EXPECT_TRUE(Collect(r::ForwardTransparentPass{}).empty());
    EXPECT_TRUE(Collect(r::DeferredForwardOpaquePass{}).empty());
}

/// @brief 場面の入力が無い間、粒子・軌跡パスは何も要求しない。
TEST_F(PassPipelineRequestTest, EffectPassesRequestNothingWithoutSceneInput)
{
    const auto hdr = MakeTarget();
    m_context.resourceRegistry.BindTarget(r::resname::HDR, hdr);

    EXPECT_TRUE(Collect(r::ParticlePass{}).empty());
    EXPECT_TRUE(Collect(r::TrailRenderPass{}).empty());
}

/// @brief LightCookie は、焼くビューがあり描画先のアトラスが登録されているときだけ転写の PSO を要求する。
TEST_F(PassPipelineRequestTest, LightCookieRequestsBlitOnlyWhenViewsExist)
{
    const auto atlas = MakeTarget();
    m_handles.cookieBlitShader = MakeShader("CookieBlitA.hlsl");
    m_handles.cookieBlitPSO = MakeState();
    m_context.resourceRegistry.BindTarget(r::resname::LIGHT_COOKIE_ATLAS, atlas);

    EXPECT_TRUE(Collect(r::LightCookiePass{}).empty());

    m_context.Lighting().lightCookieViewCount = 1;
    const auto requests = Collect(r::LightCookiePass{});
    EXPECT_TRUE(Has(requests, m_handles.cookieBlitShader, m_handles.cookieBlitPSO, atlas));
}

/// @brief メッシュレットの要求は、描画先が無効なら捨てる。
TEST_F(PassPipelineRequestTest, MeshletRequestDropsInvalidTarget)
{
    r::PipelineRequestSink sink;
    r::RequestMeshletPipeline(sink, m_resources, r::MeshletDrawPass::GBUFFER, MakeState(), {});
    EXPECT_TRUE(sink.Requests().empty());
}

} // namespace fbzz::tests
