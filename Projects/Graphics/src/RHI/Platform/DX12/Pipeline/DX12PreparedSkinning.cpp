/// @file    DX12PreparedSkinning.cpp
/// @brief   事前スキニングのプール (作業枠の貸し出し・フレームの終了印) と、記録済みコマンドリストの投入。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#include "DX12PreparedSkinningInternal.hpp"
#include "../DX12Context.hpp"
#include <Core/Profiler/FrameTimeline.hpp>
#include <limits>
#include <utility>

namespace fbzz::renderer {

using dx12_skinning_detail::FrameRetirement;

// デバイスやキュー、フェンスなど、描画側の持ち物を借りてくる。フレームの目印は先に作っておく。
DX12PreparedSkinningPool::DX12PreparedSkinningPool(DX12Context& context)
    : device(context.GetDevice()),
      queue(context.GetFrameSync().GetCommandQueue()),
      computeQueue(context.GetFrameSync().GetComputeCommandQueue()),
      frameFence(context.GetFrameSync().GetFrameRetirementFence()),
      heap(context.GetDescriptors().GetResourceSrvHeap())
{
    for (auto& marker : frameMarkers) {
        marker = std::make_shared<FrameRetirement>();
    }
}

namespace {

// 投入待ちのスキニング作業 1 件。Submit で GPU へ送り、結果のバッファや番号を OutputResource などで返す。
// 壊れたり使えなくなったりしたら、呼び出し側が通常の経路 (full fallback) へ切り替える。
class DX12PreparedWork final : public prepared_skinning_detail::NativeWork {
public:
    DX12PreparedWork(std::shared_ptr<DX12PreparedSkinningPool> pool, size_t index)
        : m_pool(std::move(pool)), m_index(index) {}
    // 作業が不要になったら、スロットを貸し出し中でなくして再利用できるようにする。
    ~DX12PreparedWork() override { m_pool->slots[m_index].leased.store(false, std::memory_order_release); }
    // 記録済みのコマンドリストを GPU へ送る (1 回だけ)。すでに送った作業では、同じ結果がまだ有効かだけを確かめる。
    // 送る前に、出力バッファの版が記録したときのままか (誰かが先に書き換えていないか) を確かめる。
    bool Submit() noexcept override
    {
        auto& slot = m_pool->slots[m_index];
        if (!m_pool->alive.load(std::memory_order_acquire) || !slot.owner
            || !slot.owner->alive.load(std::memory_order_acquire)) {
            return false;
        }
        // submitted は 0 = 未投入、1 = 投入中、2 = 投入済み、3 = 失敗。CAS (比較して交換する不可分な操作) で、最初に来た 1 回だけが投入する。
        uint32_t expected = 0;
        if (!slot.submitted.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
            if (expected != 2) {
                return false;
            }
            for (size_t i = 0; i < writes.size(); ++i) {
                if (!writes[i].recorded || slot.outputs[i].version->value.load(std::memory_order_acquire) != writes[i].resultingVersion) {
                    return false;
                }
            }
            auto currentFrame = m_pool->currentFrame.load(std::memory_order_acquire);
            if (currentFrame) {
                slot.frameRetirement = std::move(currentFrame);
            }
            else if (m_pool->frameOpen.load(std::memory_order_acquire)) {
                return false;
            }
            return true;
        }
        for (size_t i = 0; i < writes.size(); ++i) {
            if (slot.outputs[i].version->value.load(std::memory_order_acquire) != writes[i].previousVersion) {
                slot.submitted.store(3, std::memory_order_release);
                return false;
            }
        }
        slot.frameRetirement = m_pool->currentFrame.load(std::memory_order_acquire);
        if (!slot.frameRetirement && m_pool->frameOpen.load(std::memory_order_acquire)) {
            slot.submitted.store(3, std::memory_order_release);
            return false;
        }
        // 専用 fence は Context の未提出 main list の退役値を完了させない。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization Fence timelines.
        // 専用のコマンドキューへコマンドリストを送り、GPU に実行させる。
        ID3D12CommandList* lists[] = {slot.commands.Get()};
        const profiler::frame_timeline::Scope timelineSubmit(profiler::frame_timeline::Event::QUEUE_SUBMIT, {}, writes.size());
        m_pool->queue->ExecuteCommandLists(1, lists);
        // GPU がここまで実行したら進むフェンスに、新しい番号を割り当てて Signal (完了の合図) を積む。この番号をあとで待てば、この作業が終わったと分かる。
        slot.fenceValue = slot.nextFenceValue++;
        if (FAILED(m_pool->queue->Signal(slot.fence.Get(), slot.fenceValue))) {
            // 投入済みの失敗は再利用しない。Logger/待機を呼べない境界なので呼出し元が full fallback を選ぶ。
            slot.fenceValue = (std::numeric_limits<uint64_t>::max)();
            slot.submitted.store(3, std::memory_order_release);
            return false;
        }
        // private 列は CPU input だけを読み、開いた main/compute list に依存しない。後続 compute 消費だけをこの private fence へ繋ぐ。
        // コンピュートキューにこのフェンスを待たせる。これで、スキニング結果を読む後続のコンピュート処理が、結果が書き終わってから動く。
        if (m_pool->computeQueue && FAILED(m_pool->computeQueue->Wait(slot.fence.Get(), slot.fenceValue))) {
            slot.submitted.store(3, std::memory_order_release);
            return false;
        }
        for (size_t i = 0; i < writes.size(); ++i) {
            // 出力バッファの内容の版を 1 進める。結果を使う側は、この版で「最新の結果か」を判定する。
            writes[i].resultingVersion = writes[i].previousVersion + 1u;
            slot.outputs[i].version->value.store(writes[i].resultingVersion, std::memory_order_release);
            writes[i].recorded = true;
        }
        slot.submitted.store(2, std::memory_order_release);
        return true;
    }
    // row 番目の依頼の出力バッファを返す。投入済みで、まだ誰にも上書きされていない場合に限る。そうでなければ nullptr。
    void* OutputResource(size_t row) const noexcept override
    { return row < writes.size() && m_pool->alive.load(std::memory_order_acquire)
        && m_pool->slots[m_index].owner && m_pool->slots[m_index].owner->alive.load(std::memory_order_acquire)
        && m_pool->slots[m_index].submitted.load(std::memory_order_acquire) == 2
        && writes[row].recorded && m_pool->slots[m_index].outputs[row].version->value.load(std::memory_order_acquire) == writes[row].resultingVersion
        ? m_pool->slots[m_index].outputs[row].resource.Get() : nullptr; }
    // 出力バッファの GPU アドレスを返す (加速構造の構築などで頂点として使うため)。
    uint64_t OutputAddress(size_t row) const noexcept override
    {
        auto* resource = static_cast<ID3D12Resource*>(OutputResource(row));
        return resource ? resource->GetGPUVirtualAddress() : 0;
    }
    // 出力のバイト数を返す。
    uint32_t OutputBytes(size_t row) const noexcept override
    {
        return row < writes.size() && writes[row].recorded ? m_pool->slots[m_index].outputs[row].bytes : 0;
    }
    // 出力バッファを読むためのビュー (SRV) の bindless 番号を返す。描画シェーダーはこの番号で頂点を引く。
    uint32_t OutputSrv(size_t row) const noexcept override
    {
        return row < writes.size() && writes[row].recorded ? m_pool->slots[m_index].outputs[row].srv : INVALID_BINDLESS_INDEX;
    }
    // どのデバイスで作った結果かを返す。別のデバイスのものを取り違えないための印。
    const void* DeviceIdentity() const noexcept override { return m_pool->device.Get(); }

private:
    std::shared_ptr<DX12PreparedSkinningPool> m_pool;  ///< 所属するプール。
    size_t m_index;  ///< プール内のスロット番号。
};

} // namespace

std::unique_ptr<prepared_skinning_detail::NativeWork> dx12_skinning_detail::CreatePreparedWork(
    std::shared_ptr<DX12PreparedSkinningPool> pool, size_t index)
{
    return std::make_unique<DX12PreparedWork>(std::move(pool), index);
}

// プールを作る。すでにフレームが始まっていれば、そのフレームの目印も用意する。
std::shared_ptr<DX12PreparedSkinningPool> CreatePreparedSkinningPool(DX12Context& context)
{
    auto pool = std::make_shared<DX12PreparedSkinningPool>(context);
    if (context.GetFrameSync().IsFrameOpen()) {
        BeginPreparedSkinningFrame(pool);
    }
    return pool;
}

// プールを停止する。以後は新しい作業を受け付けない。
void StopPreparedSkinningPool(const std::shared_ptr<DX12PreparedSkinningPool>& pool)
{
    if (pool) {
        pool->alive.store(false, std::memory_order_release);
    }
}

// フレームの開始を記録し、使われていない目印を 1 つ選んで現在のフレームの目印にする。
void BeginPreparedSkinningFrame(const std::shared_ptr<DX12PreparedSkinningPool>& pool)
{
    if (!pool) {
        return;
    }
    pool->frameOpen.store(true, std::memory_order_release);
    pool->currentFrame.store({}, std::memory_order_release);
    for (const auto& marker : pool->frameMarkers) {
        // 参照数は marker の CPU 値の所有だけを判定する。native slot の再利用は別途両 fence の完了を必須とする。
        // 参照が自分だけなら、どのスロットも使っていない目印なので再利用してよい。
        if (marker.use_count() == 1) {
            marker->actualFence.store(0, std::memory_order_release);
            pool->currentFrame.store(marker, std::memory_order_release);
            return;
        }
    }
}

// フレームの終了を記録する。目印に、このフレームが完了したと分かる fence 値を書き込む。0 は未確定を表すので、値が無ければ最大値で埋めて、そのフレームを使ったスロットは再利用しない扱いにする。
void EndPreparedSkinningFrame(const std::shared_ptr<DX12PreparedSkinningPool>& pool, uint64_t actualFence)
{
    if (!pool) {
        return;
    }
    if (auto marker = pool->currentFrame.exchange({}, std::memory_order_acq_rel)) {
        marker->actualFence.store(actualFence ? actualFence : UINT64_MAX, std::memory_order_release);
    }
    pool->frameOpen.store(false, std::memory_order_release);
}

} // namespace fbzz::renderer
