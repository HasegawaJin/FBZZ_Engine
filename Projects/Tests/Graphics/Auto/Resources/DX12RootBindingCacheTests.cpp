/// @file    DX12RootBindingCacheTests.cpp
/// @brief   DX12RootBindingCache のルート束縛キャッシュ (CBV・ルートシグネチャ・PSO・ヒープ・外部世代) の規則を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/DX12/DX12RootBindingCache.hpp"

#include <bit>

namespace fbzz::tests {
namespace {

using renderer::DX12RootBindingCache;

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

class DX12RootBindingCacheTest : public testkit::Fixture {
protected:
    DX12RootBindingCache m_state; ///< 検証するルート束縛の記憶。
};
} /// @note namespace

/// @brief ルート CBV は、キャッシュが有効になるまで・アドレスが変わるまで束縛が必要。
TEST_F(DX12RootBindingCacheTest, RootCbvNeedsBindUntilCacheIsCompleteAndAddressUnchanged)
{
    constexpr D3D12_GPU_VIRTUAL_ADDRESS ADDRESS = 0x2000;
    m_state.Invalidate();
    EXPECT_TRUE(m_state.NeedsRootCbv(0, ADDRESS)); ///< 無効状態では同じ 0 番地でも必ず束縛する。

    m_state.NoteRootCbv(0, ADDRESS);
    EXPECT_TRUE(m_state.NeedsRootCbv(0, ADDRESS)); ///< 全スロットを束縛し終えるまでは再利用しない。

    m_state.NoteRootCbvsComplete();
    EXPECT_FALSE(m_state.NeedsRootCbv(0, ADDRESS));
    EXPECT_TRUE(m_state.NeedsRootCbv(0, ADDRESS + 256));
}

/// @brief 無効化はルートシグネチャ・PSO・ヒープ・CBV の記憶をすべて捨てる。
TEST_F(DX12RootBindingCacheTest, InvalidateDropsEveryRedundancyCache)
{
    m_state.NoteGraphicsRootSignature(FakeRoot(0x10));
    m_state.NotePipelineState(FakePso(0x20));
    m_state.NoteDescriptorHeap(FakeHeap(0x30));
    m_state.NoteRootCbv(1, 0x40);
    m_state.NoteRootCbvsComplete();
    EXPECT_FALSE(m_state.NeedsGraphicsRootSignature(FakeRoot(0x10)));
    EXPECT_FALSE(m_state.NeedsPipelineState(FakePso(0x20)));
    EXPECT_FALSE(m_state.NeedsDescriptorHeap(FakeHeap(0x30)));

    m_state.Invalidate();
    EXPECT_TRUE(m_state.NeedsGraphicsRootSignature(FakeRoot(0x10)));
    EXPECT_TRUE(m_state.NeedsPipelineState(FakePso(0x20)));
    EXPECT_TRUE(m_state.NeedsDescriptorHeap(FakeHeap(0x30)));
    EXPECT_TRUE(m_state.NeedsRootCbv(1, 0x40));
}

/// @brief 外部の記録 (ImGui・ベイカー) による世代の変化を検出したときだけ記憶を捨てる。
TEST_F(DX12RootBindingCacheTest, ExternalGenerationChangeInvalidatesOnce)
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
TEST_F(DX12RootBindingCacheTest, FrameDefaultAddressesRoundTrip)
{
    m_state.SetFrameDefaultAddresses(0x100, 0x200);
    EXPECT_EQ(m_state.GetNullConstantAddress(), 0x100u);
    EXPECT_EQ(m_state.GetInvalidBindlessAddress(), 0x200u);
}

} // namespace fbzz::tests
