/// @file    PipelineTargetLayoutTests.cpp
/// @brief   PSO 要求の描画先の構成 (PipelineTargetLayout) と、要求・描画で同じ鍵になる規則を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求 (Flush 時の鍵) と描画 (ResolveDrawPipeline の鍵) は DX12PipelineTargetKey.hpp の MakeTargetKey を共有する。
/// @note GPU を使わず、値だけで「layout から作った鍵 == 実際に束縛した描画先から作った鍵」を確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include "Passes/PostProcess/PostProcessGraphPasses.hpp"
#include "Renderer/Platform/DX12/Pipeline/DX12PipelineTargetKey.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

namespace fbzz::tests {
namespace {

namespace r = renderer;

constexpr DXGI_FORMAT BACK_BUFFER = DXGI_FORMAT_R8G8B8A8_UNORM; ///< テスト用のバックバッファの形式。

class PipelineTargetLayoutTest : public testkit::Fixture {
protected:
    /// @brief 要求の中から、指定の描画先の構成を持つものを数える。
    static size_t CountWithLayout(const std::vector<r::PipelineRequest>& requests, const r::PipelineTargetLayout& layout)
    {
        return static_cast<size_t>(std::count_if(requests.begin(), requests.end(), [&](const r::PipelineRequest& request) {
            return request.layout && *request.layout == layout;
        }));
    }

    std::vector<r::PipelineRequest> Collect(const r::IRenderPass& pass)
    {
        r::PipelineRequestSink sink;
        pass.RequestPipelines(sink, m_context);
        return sink.Requests();
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない backend。
    r::ResourceManager m_resources{m_device}; ///< 資源の作成先。
    r::Camera m_camera; ///< 描画に使うカメラ。
    r::RenderSettings m_settings; ///< 既定の描画設定。
    r::RenderPassHandles m_handles; ///< パスが引くハンドルの束。
    r::RenderPassContext m_context{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u, m_handles}}; ///< 検証するパスへ渡す文脈。
};

} // namespace

/// @brief FromDesc は Ensure に渡す記述子と同じ枚数・形式・向きを写し、深度が無いと Reversed-Z とステンシルを落とす。
TEST_F(PipelineTargetLayoutTest, FromDescMirrorsTheDescriptor)
{
    const auto camera = r::PipelineTargetLayout::FromDesc(r::CameraDepthTargetDesc(0));
    EXPECT_EQ(camera.colorCount, 0u);
    EXPECT_TRUE(camera.reversedZ);
    EXPECT_FALSE(camera.withStencil);

    const auto stencil = r::PipelineTargetLayout::FromDesc({1, r::Format::RGBA8, true, false, true});
    EXPECT_EQ(stencil.colorCount, 1u);
    EXPECT_TRUE(stencil.colorFormats[0] == r::Format::RGBA8);
    EXPECT_TRUE(stencil.withStencil);

    const auto noDepth = r::PipelineTargetLayout::FromDesc({2, r::Format::RGBA16F, false, true, true});
    EXPECT_EQ(noDepth.colorCount, 2u);
    EXPECT_FALSE(noDepth.reversedZ);
    EXPECT_FALSE(noDepth.withStencil);
}

/// @brief 比較とハッシュは使う色面だけを見る。未使用の面の形式が違っても同じ構成になる。
TEST_F(PipelineTargetLayoutTest, EqualityAndHashIgnoreUnusedColorSlots)
{
    auto first = r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 3);
    auto second = first;
    second.colorFormats[5] = r::Format::R8;
    EXPECT_TRUE(first == second);

    r::PipelineRequest a;
    r::PipelineRequest b;
    a.layout = first;
    b.layout = second;
    EXPECT_EQ(r::PipelineRequestHash{}(a), r::PipelineRequestHash{}(b));

    second.colorFormats[2] = r::Format::R8;
    EXPECT_FALSE(first == second);
    EXPECT_FALSE(first == r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 2));
}

/// @brief 同じ要求でも layout が違えば別の要求で、layout なしの要求とも区別される。同じ layout は 1 つにまとまる。
TEST_F(PipelineTargetLayoutTest, SinkSeparatesRequestsByLayout)
{
    const auto shader = m_resources.Shaders().Load("LayoutSinkA.hlsl");
    const auto state = m_resources.Pipelines().Create({});
    ASSERT_TRUE(shader.IsValid() && state.IsValid());

    r::PipelineRequest request;
    request.shader = shader;
    request.pipelineState = state;
    r::PipelineRequestSink sink;
    EXPECT_TRUE(sink.Add(request));
    request.layout = r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 2);
    EXPECT_TRUE(sink.Add(request));
    EXPECT_FALSE(sink.Add(request));
    request.layout = r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 3);
    EXPECT_TRUE(sink.Add(request));
    EXPECT_EQ(sink.Requests().size(), 3u);
}

/// @brief TAA の cycleReady (履歴 2 枚 + 位相 1 枚の MRT 3 枚) は、描画時に束縛した描画先と同じ鍵になる。
TEST_F(PipelineTargetLayoutTest, TaaCycleLayoutMatchesTheBoundMrtKey)
{
    const auto requested = r::MakeTargetKey(r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 3));

    // 描画時: SetRenderTargetColors が 3 枚を束縛し、現在の描画先は先頭の面 (2 枚の履歴 RT、深度なし)。
    const r::DX12TargetObservation history{DXGI_FORMAT_R16G16B16A16_FLOAT, 2, false, false};
    const auto drawn = r::MakeTargetKey(3, &history, BACK_BUFFER);
    EXPECT_TRUE(requested == drawn);

    // target ハンドルから決める従来の規則では 2 枚になり、cycleReady の描画は要求できなかった。
    EXPECT_FALSE(requested == r::MakeTargetKey(0, &history, BACK_BUFFER));
}

/// @brief MRT を明示した描画は深度を束縛しないので、先頭の面の Reversed-Z とステンシルを鍵に入れない。
TEST_F(PipelineTargetLayoutTest, ExplicitMrtIgnoresDepthPropertiesOfTheFirstTarget)
{
    const r::DX12TargetObservation first{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, true};
    const auto drawn = r::MakeTargetKey(2, &first, BACK_BUFFER);
    EXPECT_EQ(drawn.colorCount, 2u);
    EXPECT_FALSE(drawn.reversedZ);
    EXPECT_FALSE(drawn.withStencil);
    EXPECT_TRUE(drawn == r::MakeTargetKey(r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 2)));
}

/// @brief 描画先がまだ無いパス (雲・集光の深度) の layout は、後から作られる実体の鍵と一致する。
TEST_F(PipelineTargetLayoutTest, LayoutMatchesTheKeyOfTheTargetCreatedLater)
{
    // 雲の散乱結果: 色 1 枚、深度付き、通常の Z。
    const r::RenderTargetDesc colorDesc{1, r::Format::RGBA16F, true, false};
    const r::DX12TargetObservation color{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, false, false};
    EXPECT_TRUE(r::MakeTargetKey(r::PipelineTargetLayout::FromDesc(colorDesc)) == r::MakeTargetKey(0, &color, BACK_BUFFER));

    // 雲・集光の深度コピー先: 色なし、カメラ視点の深度 (Reversed-Z)。形式は記述子の既定。
    const r::DX12TargetObservation depthOnly{DXGI_FORMAT_R16G16B16A16_FLOAT, 0, true, false};
    EXPECT_TRUE(r::MakeTargetKey(r::PipelineTargetLayout::FromDesc(r::CameraDepthTargetDesc(0)))
                == r::MakeTargetKey(0, &depthOnly, BACK_BUFFER));

    // ステンシル付きの深度。
    const r::DX12TargetObservation stencil{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, true};
    EXPECT_TRUE(r::MakeTargetKey(r::PipelineTargetLayout::FromDesc({1, r::Format::RGBA16F, true, true, true}))
                == r::MakeTargetKey(0, &stencil, BACK_BUFFER));
}

/// @brief layout の無い要求は従来どおり、target (無効ならバックバッファ) から鍵を決める。
TEST_F(PipelineTargetLayoutTest, WithoutLayoutTheTargetDecidesTheKey)
{
    const auto backBuffer = r::MakeTargetKey(0, nullptr, BACK_BUFFER);
    EXPECT_TRUE(backBuffer.colorFormat == BACK_BUFFER);
    EXPECT_EQ(backBuffer.colorCount, 1u);
    EXPECT_FALSE(backBuffer.reversedZ);
    EXPECT_FALSE(backBuffer.withStencil);

    const r::DX12TargetObservation hdr{DXGI_FORMAT_R16G16B16A16_FLOAT, 2, true, true};
    const auto fromTarget = r::MakeTargetKey(0, &hdr, BACK_BUFFER);
    EXPECT_EQ(fromTarget.colorCount, 2u);
    EXPECT_TRUE(fromTarget.reversedZ);
    EXPECT_TRUE(fromTarget.withStencil);
}

/// @brief 形式の対応は DX12RenderTarget が資源を作るときと同じ表を共有する。
TEST_F(PipelineTargetLayoutTest, FormatTableCoversEveryColorFormat)
{
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::RGBA16F) == DXGI_FORMAT_R16G16B16A16_FLOAT);
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::RGBA8) == DXGI_FORMAT_R8G8B8A8_UNORM);
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::R11G11B10F) == DXGI_FORMAT_R11G11B10_FLOAT);
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::RG16F) == DXGI_FORMAT_R16G16_FLOAT);
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::R16F) == DXGI_FORMAT_R16_FLOAT);
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::R8) == DXGI_FORMAT_R8_UNORM);
    EXPECT_TRUE(r::ToDxgiFormat(r::Format::RGBA32F) == DXGI_FORMAT_R32G32B32A32_FLOAT);
}

/// @brief TAA は位相履歴が使えるときだけ、MRT 3 枚の描画を明示した layout で要求する。
TEST_F(PipelineTargetLayoutTest, TaaPassRequestsTheCycleReadyMrt)
{
    // TAA が描く本番の条件: TAA 有効で FXAA は無効 (IsTaaActive)。FXAA は既定で有効なので明示して切る。
    m_settings.taa.enabled = true;
    m_settings.postProcess.fxaaEnabled = false;
    ASSERT_TRUE(m_settings.IsTaaActive());
    m_handles.taaShader = m_resources.Shaders().Load("LayoutTaa.hlsl");
    m_handles.taaPSO = m_resources.Pipelines().Create({});
    ASSERT_TRUE(m_handles.taaShader.IsValid() && m_handles.taaPSO.IsValid());
    r::RenderViewResources view;
    r::TaaPass pass(view, false, false);

    const auto history = r::PipelineTargetLayout::FromDesc(r::TAA_HISTORY_DESC);
    const auto cycle = r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 3);
    auto requests = Collect(pass);
    EXPECT_EQ(CountWithLayout(requests, history), 1u);
    EXPECT_EQ(CountWithLayout(requests, cycle), 0u);

    m_handles.taaCycleCB = m_resources.Buffers().CreateConstant(sizeof(r::TaaCycleCB));
    ASSERT_TRUE(m_handles.taaCycleCB.IsValid());
    requests = Collect(pass);
    EXPECT_EQ(CountWithLayout(requests, history), 1u);
    EXPECT_EQ(CountWithLayout(requests, cycle), 1u);
}

/// @brief 雲の作業用 RT が未作成の初回フレームでも、layout を明示して要求する。
TEST_F(PipelineTargetLayoutTest, VolumetricCloudRequestsBeforeTheTargetsExist)
{
    m_handles.cloudUpscaleShader = m_resources.Shaders().Load("LayoutCloudUp.hlsl");
    m_handles.volumetricCloudShader = m_resources.Shaders().Load("LayoutCloud.hlsl");
    m_handles.volumetricCloudPremultipliedPSO = m_resources.Pipelines().Create({});
    m_handles.postprocPSO = m_resources.Pipelines().Create({});
    m_handles.defaultPSO = m_resources.Pipelines().Create({});
    ASSERT_TRUE(m_handles.volumetricCloudShader.IsValid() && m_handles.postprocPSO.IsValid());
    ASSERT_TRUE(m_handles.cloudRT == nullptr && m_handles.cloudDepthRT == nullptr);

    r::VolumetricCloudPass pass;
    const auto requests = Collect(pass);
    EXPECT_EQ(CountWithLayout(requests, r::PipelineTargetLayout::FromDesc({1, r::Format::RGBA16F, true, false})), 1u);
    EXPECT_EQ(CountWithLayout(requests, r::PipelineTargetLayout::FromDesc(r::CameraDepthTargetDesc(0))), 1u);
}

/// @brief カスタムポストプロセスの HDR 段は、置き換えと縮小で必要な描画の組を準備段階で要求する。
TEST_F(PipelineTargetLayoutTest, CustomPostProcessRequestsTheHdrAndLdrDraws)
{
    const auto hdr = m_resources.RenderTargets().Create(16, 16, r::CameraDepthTargetDesc(1));
    const auto scratch = m_resources.RenderTargets().Create(16, 16, r::CameraDepthTargetDesc(1));
    m_handles.copyColorShader = m_resources.Shaders().Load("LayoutCopy.hlsl");
    m_handles.customComposeShader = m_resources.Shaders().Load("LayoutCompose.hlsl");
    m_handles.postprocPSO = m_resources.Pipelines().Create({});
    const auto scratchB = m_resources.RenderTargets().Create(16, 16, r::CameraDepthTargetDesc(1));
    m_handles.customPostProcessRT[0] = scratch;
    m_handles.customPostProcessRT[1] = scratchB;

    r::CustomPostProcessSettings plain;
    plain.enabled = true;
    r::CustomPostProcessSettings reduced = plain;
    reduced.downscale = 2;
    m_settings.postProcess.customEffects = {plain, reduced, plain};

    auto inputs = std::make_shared<r::RenderInputs>();
    auto& custom = inputs->EditView().customPost;
    custom.resize(3);
    custom[0].shader = m_resources.Shaders().Load("LayoutCustom0.hlsl");
    custom[1].shader = m_resources.Shaders().Load("LayoutCustom1.hlsl");
    custom[2].shader = m_resources.Shaders().Load("LayoutCustom2.hlsl");
    m_context.renderInputs = inputs;

    const std::vector<uint32_t> hdrEffects{0, 1};
    const std::vector<uint32_t> ldrEffects{2};
    r::PipelineRequestSink sink;
    r::RequestCustomPostProcessPipelines(sink, m_context, hdr, hdrEffects, ldrEffects);

    const auto has = [&](r::ResourceHandle<r::ShaderTag> shader, r::ResourceHandle<r::RenderTargetTag> target) {
        return std::any_of(sink.Requests().begin(), sink.Requests().end(), [&](const r::PipelineRequest& request) {
            return request.shader == shader && request.target == target;
        });
    };
    // 置き換え (既定は OPAQUE) は HDR を scratch へ退避してから描き戻す。
    EXPECT_TRUE(has(m_handles.copyColorShader, scratch));
    EXPECT_TRUE(has(custom[0].shader, hdr));
    // 縮小は scratch で反復し、実寸の HDR へ合成する。
    EXPECT_TRUE(has(custom[1].shader, scratch));
    EXPECT_TRUE(has(custom[1].shader, scratchB));
    EXPECT_TRUE(has(m_handles.customComposeShader, hdr));
    // LDR 段はチェーンの出力 (ここでは無効 = バックバッファ) へも描く。
    EXPECT_TRUE(has(custom[2].shader, r::ResourceHandle<r::RenderTargetTag>{}));
}

} // namespace fbzz::tests
