/// @file    DX12BindlessSlotAllocatorTests.cpp
/// @brief   永続 bindless 記述子の枠台帳 (確保・返却待ち・フェンス通過後の再利用・枯渇) を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note DX12DescriptorHeaps から台帳を分けたのは、この規則をデバイスなしで検証するため。
#include <TestKit/TestKit.hpp>
#include "Renderer/Platform/DX12/DX12BindlessSlotAllocator.hpp"

namespace fbzz::tests {
namespace {

using renderer::DX12BindlessSlotAllocator;

class DX12BindlessSlotAllocatorTest : public testkit::Fixture {
protected:
    DX12BindlessSlotAllocator m_slots; ///< 検証する台帳。
};
} /// @note namespace

/// @brief 未使用の先頭から昇順に配る。
TEST_F(DX12BindlessSlotAllocatorTest, AllocatesAscendingFromTheFront)
{
    m_slots.Reset(4);
    EXPECT_EQ(m_slots.Allocate(), 0u);
    EXPECT_EQ(m_slots.Allocate(), 1u);
    EXPECT_EQ(m_slots.GetUsage(), 2u);
    EXPECT_EQ(m_slots.GetCapacity(), 4u);
}

/// @brief 枯渇すると INVALID_INDEX を返し、縮退しても台帳は壊れない。
TEST_F(DX12BindlessSlotAllocatorTest, ExhaustionReturnsInvalidIndex)
{
    m_slots.Reset(2);
    EXPECT_NE(m_slots.Allocate(), DX12BindlessSlotAllocator::INVALID_INDEX);
    EXPECT_NE(m_slots.Allocate(), DX12BindlessSlotAllocator::INVALID_INDEX);
    EXPECT_EQ(m_slots.Allocate(), DX12BindlessSlotAllocator::INVALID_INDEX);
    EXPECT_EQ(m_slots.Allocate(), DX12BindlessSlotAllocator::INVALID_INDEX);
    EXPECT_EQ(m_slots.GetUsage(), 2u);
}

/// @brief フェンスを通過するまで返却した枠は再利用されない。
TEST_F(DX12BindlessSlotAllocatorTest, FreedSlotIsNotReusedBeforeTheFenceCompletes)
{
    m_slots.Reset(1);
    const uint32_t slot = m_slots.Allocate();
    m_slots.Free(slot, 5);
    EXPECT_EQ(m_slots.GetPendingFreeCount(), 1u);

    m_slots.CollectCompleted(4);
    EXPECT_EQ(m_slots.Allocate(), DX12BindlessSlotAllocator::INVALID_INDEX);
    EXPECT_EQ(m_slots.GetPendingFreeCount(), 1u);

    m_slots.CollectCompleted(5); ///< 完了値と同じ値で通過とみなす。
    EXPECT_EQ(m_slots.GetPendingFreeCount(), 0u);
    EXPECT_EQ(m_slots.Allocate(), slot);
}

/// @brief 返却待ちは使用中に数え、通過済みの分だけ再利用へ回る。
TEST_F(DX12BindlessSlotAllocatorTest, OnlyCompletedFreesAreCollected)
{
    m_slots.Reset(4);
    const uint32_t a = m_slots.Allocate();
    const uint32_t b = m_slots.Allocate();
    m_slots.Free(a, 1);
    m_slots.Free(b, 3);
    EXPECT_EQ(m_slots.GetUsage(), 2u);

    m_slots.CollectCompleted(2);
    EXPECT_EQ(m_slots.GetPendingFreeCount(), 1u);
    EXPECT_EQ(m_slots.GetUsage(), 1u);
    EXPECT_EQ(m_slots.Allocate(), a);
}

/// @brief 無効な枠・容量外の枠の返却は無視する。
TEST_F(DX12BindlessSlotAllocatorTest, FreeIgnoresInvalidAndOutOfRangeIndices)
{
    m_slots.Reset(2);
    m_slots.Free(DX12BindlessSlotAllocator::INVALID_INDEX, 1);
    m_slots.Free(2, 1);
    EXPECT_EQ(m_slots.GetPendingFreeCount(), 0u);
}

/// @brief Reset は返却待ちも捨て、再初期化後に古い枠を配らない。
TEST_F(DX12BindlessSlotAllocatorTest, ResetDropsPendingFrees)
{
    m_slots.Reset(2);
    m_slots.Free(m_slots.Allocate(), 9);
    m_slots.Reset(2);
    EXPECT_EQ(m_slots.GetPendingFreeCount(), 0u);
    EXPECT_EQ(m_slots.GetUsage(), 0u);
    m_slots.CollectCompleted(100);
    EXPECT_EQ(m_slots.Allocate(), 0u);
    EXPECT_EQ(m_slots.Allocate(), 1u);
    EXPECT_EQ(m_slots.Allocate(), DX12BindlessSlotAllocator::INVALID_INDEX);
}

} // namespace fbzz::tests
