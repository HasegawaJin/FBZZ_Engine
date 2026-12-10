/// @file    DX12PipelineResolverTests.cpp
/// @brief   DX12PipelineResolver の PSO 作成入力 (鍵) の決定規則を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 先回り (PrecompileDraw) と描画 (ResolveDraw) はどちらも MakeDrawInputs を通るので、同じ描画先なら同じ鍵になる。
/// @note PSO の作成・キャッシュ命中そのものはデバイスが要るため GraphicsStandalone 側の範囲 (ここでは検証しない)。
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/DX12/DX12PipelineResolver.hpp"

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

    const r::DX12TargetObservation withStencil{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, true};
    const auto inputs = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 0, &withStencil);
    ASSERT_TRUE(inputs.has_value());
    EXPECT_TRUE(inputs->withStencil);
}

/// @brief 束縛した描画先の資源から、形式・枚数・Reversed-Z・ステンシルを鍵へ写す。
TEST_F(DX12PipelineResolverTest, BoundTargetDecidesTheKey)
{
    const r::DX12TargetObservation hdr{DXGI_FORMAT_R11G11B10_FLOAT, 2, true, true};
    const auto inputs = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 0, &hdr);
    ASSERT_TRUE(inputs.has_value());
    EXPECT_EQ(inputs->renderTargetFormat, DXGI_FORMAT_R11G11B10_FLOAT);
    EXPECT_EQ(inputs->renderTargetCount, 2u);
    EXPECT_TRUE(inputs->reversedZ);
    EXPECT_TRUE(inputs->withStencil);
}

/// @brief MRT を明示した描画は深度を束縛しないので、枚数は明示した数、Reversed-Z とステンシルは先頭の面に依らず false。
TEST_F(DX12PipelineResolverTest, ExplicitMrtUsesTheBoundCountAndIgnoresDepth)
{
    const r::DX12TargetObservation first{DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, true}; ///< 先頭の面の資源。
    const auto drawn = DX12PipelineResolver::MakeDrawInputs(nullptr, m_state, r::PrimitiveTopology::TRIANGLE_LIST, false, 3, &first);
    ASSERT_TRUE(drawn.has_value());
    EXPECT_EQ(drawn->renderTargetFormat, DXGI_FORMAT_R16G16B16A16_FLOAT);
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
