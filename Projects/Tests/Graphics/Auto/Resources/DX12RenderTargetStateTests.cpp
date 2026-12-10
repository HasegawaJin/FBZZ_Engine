/// @file    DX12RenderTargetStateTests.cpp
/// @brief   DX12RenderTargetState の描画先選択・ビューポート・シザーの規則を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note ResolveRenderTarget 等の資源を引く関数は ResourceManager を要るため対象外 (ここは値だけの規則)。
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/DX12/DX12RenderTargetState.hpp"

#include <array>

namespace fbzz::tests {
namespace {

using renderer::DX12RenderTargetState;

class DX12RenderTargetStateTest : public testkit::Fixture {
protected:
    DX12RenderTargetState m_state; ///< 検証する描画先の記憶。
};
} /// @note namespace

/// @brief フレーム開始でバックバッファ全面のビューポートとシザーに戻る。
TEST_F(DX12RenderTargetStateTest, ResetForFrameSelectsBackBufferAndFullRegion)
{
    m_state.SetRasterRegion(10, 20, 30, 40);
    m_state.ResetForFrame(1280, 720);
    EXPECT_EQ(m_state.GetColorAttachmentCount(), 0u);
    EXPECT_FALSE(m_state.HasCubeFace());
    EXPECT_FLOAT_EQ(m_state.GetViewport().Width, 1280.0f);
    EXPECT_FLOAT_EQ(m_state.GetViewport().Height, 720.0f);
    EXPECT_EQ(m_state.GetScissor().right, 1280);
    EXPECT_EQ(m_state.GetScissor().bottom, 720);
}

/// @brief SetRasterRegion のシザーは右端・下端を含めない矩形で、ビューポートと同じ範囲を指す。
TEST_F(DX12RenderTargetStateTest, RasterRegionUsesExclusiveScissorEdges)
{
    m_state.SetRasterRegion(10, 20, 30, 40);
    EXPECT_FLOAT_EQ(m_state.GetViewport().TopLeftX, 10.0f);
    EXPECT_FLOAT_EQ(m_state.GetViewport().TopLeftY, 20.0f);
    EXPECT_FLOAT_EQ(m_state.GetViewport().Width, 30.0f);
    EXPECT_FLOAT_EQ(m_state.GetViewport().Height, 40.0f);
    EXPECT_EQ(m_state.GetScissor().left, 10);
    EXPECT_EQ(m_state.GetScissor().top, 20);
    EXPECT_EQ(m_state.GetScissor().right, 40);
    EXPECT_EQ(m_state.GetScissor().bottom, 60);
}

/// @brief キューブ面を選ぶと RTV・面・ミップを覚え、通常の描画先へ戻すと忘れる。
TEST_F(DX12RenderTargetStateTest, CubeFaceSelectionIsClearedBySelectingAnotherTarget)
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    rtv.ptr = 0x1000;
    m_state.SelectCubeFace({}, 7, rtv, 3, 2);
    EXPECT_TRUE(m_state.HasCubeFace());
    EXPECT_EQ(m_state.GetCubeRtv().ptr, 0x1000u);
    EXPECT_EQ(m_state.GetCubeFace(), 3u);
    EXPECT_EQ(m_state.GetCubeMip(), 2u);
    EXPECT_EQ(m_state.GetRenderTargetOwner(), 7u);

    m_state.SelectRenderTarget({}, 8);
    EXPECT_FALSE(m_state.HasCubeFace());
    EXPECT_EQ(m_state.GetCubeMip(), 0u);
    EXPECT_EQ(m_state.GetRenderTargetOwner(), 8u);

    m_state.SelectBackBuffer();
    EXPECT_EQ(m_state.GetRenderTargetOwner(), 0u);
}

/// @brief 独立した色面の束縛は枚数を覚え、通常の描画先を選び直すと枚数が 0 に戻る。
TEST_F(DX12RenderTargetStateTest, ColorAttachmentCountFollowsTheLastSelection)
{
    std::array<renderer::RenderTargetColorAttachment, 2> colors{};
    m_state.SelectColorAttachments(colors, 5);
    EXPECT_EQ(m_state.GetColorAttachmentCount(), 2u);
    EXPECT_EQ(m_state.GetRenderTargetOwner(), 5u);

    m_state.SelectBackBuffer();
    EXPECT_EQ(m_state.GetColorAttachmentCount(), 0u);
}

} // namespace fbzz::tests
