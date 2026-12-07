/// @file    DX12PipelineResolverTests.cpp
/// @brief   DX12PipelineResolver の PSO 作成入力 (鍵) の決定規則を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求 (MakeRequestInputs) と描画 (MakeDrawInputs) が同じ鍵になることが、準備済み PSO が描画で見つかる条件。
/// @note PSO の作成・キャッシュ命中そのものはデバイスが要るため GraphicsStandalone 側の範囲 (ここでは検証しない)。
#include <TestKit/TestKit.hpp>
#include "Renderer/Platform/DX12/DX12PipelineResolver.hpp"

namespace fbzz::tests {
namespace {

namespace r = renderer;
using r::DX12PipelineResolver;

constexpr DXGI_FORMAT BACK_BUFFER = DXGI_FORMAT_R8G8B8A8_UNORM; ///< バックバッファの形式 (DX12SwapChain::BACK_BUFFER_FORMAT)。

class DX12PipelineResolverTest : public testkit::Fixture {
protected:
    r::PipelineStateDesc m_state; ///< 既定の状態 (ステンシルなし)。
};
} /// @note namespace

/// @brief 描画先なしの描画はバックバッファの形式・1 枚で作る。
TEST_F(DX12PipelineResolverTest, DrawWithoutTargetUsesBackBuffer)
{
    const auto inputs = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 0, nullptr);
    ASSERT_TRUE(inputs.has_value());
    EXPECT_EQ(inputs->renderTargetFormat, BACK_BUFFER);
    EXPECT_EQ(inputs->renderTargetCount, 1u);
    EXPECT_FALSE(inputs->reversedZ);
    EXPECT_FALSE(inputs->withStencil);
}

/// @brief ステンシルを要求したのに S8 が無い描画先なら、作成せず捨てる。
TEST_F(DX12PipelineResolverTest, StencilRequestWithoutStencilTargetIsRejected)
{
    m_state.stencil = r::StencilMode::SHADE_NONZERO;
    const r::DX12TargetObservation noStencil{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, false};
    EXPECT_FALSE(DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 0, &noStencil));
    EXPECT_FALSE(DX12PipelineResolver::MakeRequestInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, nullptr, &noStencil));

    const r::DX12TargetObservation withStencil{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, true};
    const auto inputs = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 0, &withStencil);
    ASSERT_TRUE(inputs.has_value());
    EXPECT_TRUE(inputs->withStencil);
}

/// @brief layout の無い要求は、同じ描画先から作った描画と同じ入力になる。
TEST_F(DX12PipelineResolverTest, RequestWithoutLayoutMatchesDrawForTheSameTarget)
{
    const r::DX12TargetObservation target{DXGI_FORMAT_R11G11B10_FLOAT, 1, true, false};
    const auto drawn = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 0, &target);
    const auto requested = DX12PipelineResolver::MakeRequestInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, nullptr, &target);
    ASSERT_TRUE(drawn.has_value());
    ASSERT_TRUE(requested.has_value());
    EXPECT_EQ(requested->renderTargetFormat, drawn->renderTargetFormat);
    EXPECT_EQ(requested->renderTargetCount, drawn->renderTargetCount);
    EXPECT_EQ(requested->reversedZ, drawn->reversedZ);
    EXPECT_EQ(requested->withStencil, drawn->withStencil);
}

/// @brief layout を明示した MRT の要求は、明示 MRT の描画と同じ入力になる (資源を引かない)。
TEST_F(DX12PipelineResolverTest, ExplicitMrtLayoutMatchesBoundMrtDraw)
{
    const auto layout = r::PipelineTargetLayout::ColorOnly(r::Format::RGBA16F, 3);
    const r::DX12TargetObservation first{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, true}; ///< 先頭の面の資源 (深度の性質は無視される)。
    const auto requested = DX12PipelineResolver::MakeRequestInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, &layout, nullptr);
    const auto drawn = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 3, &first);
    ASSERT_TRUE(requested.has_value());
    ASSERT_TRUE(drawn.has_value());
    EXPECT_EQ(requested->renderTargetFormat, drawn->renderTargetFormat);
    EXPECT_EQ(requested->renderTargetCount, 3u);
    EXPECT_EQ(drawn->renderTargetCount, 3u);
    EXPECT_FALSE(drawn->reversedZ);
    EXPECT_FALSE(drawn->withStencil);
}

/// @brief トポロジーとメッシュシェーダー経路はそのまま入力へ渡る。
TEST_F(DX12PipelineResolverTest, TopologyAndMeshShaderFlagArePassedThrough)
{
    const auto inputs = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::LINE_LIST, true, 0, nullptr);
    ASSERT_TRUE(inputs.has_value());
    EXPECT_EQ(inputs->topology, r::PrimitiveTopology::LINE_LIST);
    EXPECT_TRUE(inputs->meshShader);
}

} // namespace fbzz::tests
