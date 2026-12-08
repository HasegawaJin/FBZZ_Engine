/// @file    DX12RecordingStateTests.cpp
/// @brief   DX12RecordingState の描画先選択・ビューポート・ルート束縛キャッシュの規則を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note ResolveRenderTarget 等の資源を引く関数は ResourceManager を要るため対象外 (ここは値だけの規則)。
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/DX12/DX12RecordingState.hpp"

#include <array>
#include <bit>

namespace fbzz::tests {
namespace {

using renderer::DX12RecordingState;

/// @brief ポインタ比較にだけ使う偽の PSO / ルートシグネチャ / ヒープの番地。
ID3D12PipelineState* FakePso(uintptr_t value)
{
    return std::bit_cast<ID3D12PipelineState*>(value);
}
ID3D12RootSignature* FakeRoot(uintptr_t value)
{
    return std::bit_cast<ID3D12RootSignature*>(value);
}
ID3D12DescriptorHeap* FakeHeap(uintptr_t value)
{
    return std::bit_cast<ID3D12DescriptorHeap*>(value);
}

class DX12RecordingStateTest : public testkit::Fixture {
protected:
    DX12RecordingState m_state; ///< 検証する記録状態。
};
} /// @note namespace

/// @brief フレーム開始でバックバッファ全面のビューポートとシザーに戻る。
TEST_F(DX12RecordingStateTest, ResetForFrameSelectsBackBufferAndFullRegion)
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
TEST_F(DX12RecordingStateTest, RasterRegionUsesExclusiveScissorEdges)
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
TEST_F(DX12RecordingStateTest, CubeFaceSelectionIsClearedBySelectingAnotherTarget)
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
TEST_F(DX12RecordingStateTest, ColorAttachmentCountFollowsTheLastSelection)
{
    std::array<renderer::RenderTargetColorAttachment, 2> colors{};
    m_state.SelectColorAttachments(colors, 5);
    EXPECT_EQ(m_state.GetColorAttachmentCount(), 2u);
    EXPECT_EQ(m_state.GetRenderTargetOwner(), 5u);

    m_state.SelectBackBuffer();
    EXPECT_EQ(m_state.GetColorAttachmentCount(), 0u);
}

/// @brief ルート CBV は、キャッシュが有効になるまで・アドレスが変わるまで束縛が必要。
TEST_F(DX12RecordingStateTest, RootCbvNeedsBindUntilCacheIsCompleteAndAddressUnchanged)
{
    constexpr D3D12_GPU_VIRTUAL_ADDRESS ADDRESS = 0x2000;
    m_state.InvalidateRootBindings();
    EXPECT_TRUE(m_state.NeedsRootCbv(0, ADDRESS)); ///< 無効状態では同じ 0 番地でも必ず束縛する。

    m_state.NoteRootCbv(0, ADDRESS);
    EXPECT_TRUE(m_state.NeedsRootCbv(0, ADDRESS)); ///< 全スロットを束縛し終えるまでは再利用しない。

    m_state.NoteRootCbvsComplete();
    EXPECT_FALSE(m_state.NeedsRootCbv(0, ADDRESS));
    EXPECT_TRUE(m_state.NeedsRootCbv(0, ADDRESS + 256));
}

/// @brief 無効化はルートシグネチャ・PSO・ヒープ・CBV の記憶をすべて捨てる。
TEST_F(DX12RecordingStateTest, InvalidateDropsEveryRedundancyCache)
{
    m_state.NoteGraphicsRootSignature(FakeRoot(0x10));
    m_state.NotePipelineState(FakePso(0x20));
    m_state.NoteDescriptorHeap(FakeHeap(0x30));
    m_state.NoteRootCbv(1, 0x40);
    m_state.NoteRootCbvsComplete();
    EXPECT_FALSE(m_state.NeedsGraphicsRootSignature(FakeRoot(0x10)));
    EXPECT_FALSE(m_state.NeedsPipelineState(FakePso(0x20)));
    EXPECT_FALSE(m_state.NeedsDescriptorHeap(FakeHeap(0x30)));

    m_state.InvalidateRootBindings();
    EXPECT_TRUE(m_state.NeedsGraphicsRootSignature(FakeRoot(0x10)));
    EXPECT_TRUE(m_state.NeedsPipelineState(FakePso(0x20)));
    EXPECT_TRUE(m_state.NeedsDescriptorHeap(FakeHeap(0x30)));
    EXPECT_TRUE(m_state.NeedsRootCbv(1, 0x40));
}

/// @brief 外部の記録 (ImGui・ベイカー) による世代の変化を検出したときだけ記憶を捨てる。
TEST_F(DX12RecordingStateTest, ExternalGenerationChangeInvalidatesOnce)
{
    m_state.NotePipelineState(FakePso(0x20));
    EXPECT_FALSE(m_state.SyncExternalPipelineGeneration(0)); ///< 初期の世代と同じなら何もしない。
    EXPECT_FALSE(m_state.NeedsPipelineState(FakePso(0x20)));

    EXPECT_TRUE(m_state.SyncExternalPipelineGeneration(1));
    EXPECT_TRUE(m_state.NeedsPipelineState(FakePso(0x20)));

    m_state.NotePipelineState(FakePso(0x20));
    EXPECT_FALSE(m_state.SyncExternalPipelineGeneration(1)); ///< 同じ世代の再確認では捨てない。
    EXPECT_FALSE(m_state.NeedsPipelineState(FakePso(0x20)));
}

/// @brief フレーム既定アドレスは設定した値をそのまま返す。
TEST_F(DX12RecordingStateTest, FrameDefaultAddressesRoundTrip)
{
    m_state.SetFrameDefaultAddresses(0x100, 0x200);
    EXPECT_EQ(m_state.GetNullConstantAddress(), 0x100u);
    EXPECT_EQ(m_state.GetInvalidBindlessAddress(), 0x200u);
}

} // namespace fbzz::tests
