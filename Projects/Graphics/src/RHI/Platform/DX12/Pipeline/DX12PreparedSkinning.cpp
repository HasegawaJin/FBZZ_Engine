/// @file    DX12PreparedSkinning.cpp
/// @brief   元入力を閉じた DIRECT 列へ記録し、需要が発生した時だけ投入する。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12PreparedSkinning.hpp"
#include "../Resources/DX12Buffer.hpp"
#include "../DX12Context.hpp"
#include "DX12PsoCache.hpp"
#include "DX12Shader.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/ExternalCallbackBoundary.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <array>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <utility>

namespace fbzz::renderer {
namespace {
using Microsoft::WRL::ComPtr;
// このファイルは、スキニング (骨の動きに合わせてメッシュの頂点を変形する処理) をコンピュートシェーダー (GPU 上の汎用計算) で先に済ませ、結果を頂点バッファとして描画へ渡す。
// MAX_SLOTS は同時に貸し出せる作業枠 (スロット) の数。MAX_BYTES はプール全体、MAX_TICKET_BYTES は 1 回の依頼で使えるメモリの上限で、GPU メモリを使いすぎないための歯止め。
constexpr size_t MAX_SLOTS = 16;
constexpr size_t MAX_BYTES = 256u * 1024u * 1024u;
constexpr size_t MAX_TICKET_BYTES = 32u * 1024u * 1024u;
// 256 バイトの倍数へ切り上げる。定数バッファは 256 バイト境界に置く決まりのため。
size_t Align256(size_t bytes) { return (bytes + 255u) & ~size_t{255}; }

/// @note 分割 list の途中 fence ではなく、physical frame の最後の提出だけが値を確定する。
// 1 フレーム分の「GPU が終わった目印」。フレームの最後の提出で確定した fence 値 (GPU の進行番号) を入れておき、この値まで GPU が進めばスロットを再利用してよい。
struct FrameRetirement {
    std::atomic<uint64_t> actualFence{0};  ///< physical frame の最後の提出で確定した fence 値。
};

// スキニング結果を書き込む出力バッファ 1 つぶんの情報。スロットが借りて持ち続け、次の依頼で大きさが足りれば使い回す。
struct OutputLease {
    ResourceHandle<BufferTag> handle;  ///< 出力バッファのハンドル。
    ComPtr<ID3D12Resource> resource;  ///< 出力バッファの D3D12 資源。
    std::shared_ptr<prepared_skinning_detail::BufferWriteVersion> version;  ///< 書き込みバージョンの共有状態。
    std::shared_ptr<prepared_skinning_detail::ResourceOwner> owner;  ///< 資源の所有者。寿命を保つために共有する。
    uint32_t bytes = 0, srv = INVALID_BINDLESS_INDEX;  ///< 出力のバイト数と SRV の bindless 番号。
};

/// @note Native 入力の完全一致世代だけを所有する。出力や GPU 成功状態は保持しない。
// 変形前の頂点データ (CPU 側の複製)。元のバッファが変わっていなければ、同じ複製を使い回してコピーの手間を省く。
struct SourceSnapshot {
    ResourceHandle<BufferTag> source;  ///< 元頂点バッファのハンドル。
    uint64_t resourceInstance = 0, contentVersion = 0;  ///< 資源インスタンスと内容バージョン。
    ResourceEpoch resourceEpoch;  ///< 複製時点の資源世代。
    uint32_t vertexCount = 0, largestBone = 0;  ///< 頂点数と最大のボーン番号。
    std::vector<uint8_t> bytes;  ///< 複製した元頂点のバイト列。
};

// 作業枠 1 つぶん。コマンドアロケーター・コマンドリスト・フェンス・アップロードバッファなど、1 回のスキニングに要る D3D12 のオブジェクトをまとめて持つ。
struct PreparedSlot {
    std::atomic<bool> leased{false};  ///< スロットを呼び出し側へ貸し出し中か。
    std::atomic<uint32_t> submitted{0};  ///< 提出済みの回数。
    uint64_t fenceValue = 0, nextFenceValue = 1;  ///< 待つ対象の fence 値と、次に使う fence 値。
    std::shared_ptr<prepared_skinning_detail::ResourceOwner> owner;  ///< 資源の所有者。実行が終わるまで資源の寿命を保つ。
    std::shared_ptr<FrameRetirement> frameRetirement;  ///< フレーム終了時の fence 値を共有する印。
    ComPtr<ID3D12CommandAllocator> allocator;  ///< コマンドアロケーター。
    ComPtr<ID3D12GraphicsCommandList> commands;  ///< スキニングを記録するコマンドリスト。
    ComPtr<ID3D12Fence> fence;  ///< 完了を待つフェンス。
    ComPtr<ID3D12Resource> upload;  ///< ボーンパレットなどのアップロード資源。
    ComPtr<ID3D12DescriptorHeap> descriptors;  ///< スキニング用のディスクリプタヒープ。
    ComPtr<ID3D12PipelineState> pipeline;  ///< スキニングのコンピュート PSO。
    ComPtr<ID3D12RootSignature> root;  ///< スキニングのルートシグネチャ。
    size_t uploadCapacity = 0;  ///< upload の容量 [byte]。
    std::array<SourceSnapshot, 4> sourceSnapshots;  ///< 元頂点の複製を保持する枠。
    size_t nextSourceSnapshot = 0;  ///< 次に使う sourceSnapshots の位置。
    uint32_t descriptorCapacity = 0;  ///< descriptors の容量 (ディスクリプタ数)。
    std::vector<OutputLease> outputs;  ///< このスロットが書き込む出力バッファ。
    std::vector<PreparedSkinningWrite> writes;  ///< このスロットの書き込み結果の記録。
};

// CPU から書き込める Upload ヒープのバッファを作る。ボーン行列・変形前の頂点・定数をここへ置き、コンピュートシェーダーが読む。
bool CreateUpload(ID3D12Device* device, size_t bytes, ComPtr<ID3D12Resource>& resource)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&resource)));
}

// リソースバリア (リソースの使い方の切り替え命令) を作る。GPU が書いている最中のものを読んだり、その逆が起きたりしないよう、使い方が変わる境目で出す。
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}
} // namespace

/// @note Slot は ticket と描画 fence の両方が退役した後だけ再利用する。Prepare と停止は描画 executor 上で直列。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/CPUEfficiency.html Command lists do not retain resource references.
// スロットの集まり。スキニングの依頼ごとに空いているスロットを 1 つ貸し出す。
// スロットは、依頼の結果を使い終え (ticket)、かつ GPU の描画も終わったあとでないと再利用しない。
class DX12PreparedSkinningPool final {
public:
    // デバイスやキュー、フェンスなど、描画側の持ち物を借りてくる。フレームの目印は先に作っておく。
    explicit DX12PreparedSkinningPool(DX12Context& context) : device(context.GetDevice()), queue(context.GetFrameSync().GetCommandQueue()),
        computeQueue(context.GetFrameSync().GetComputeCommandQueue()), frameFence(context.GetFrameSync().GetFrameRetirementFence()), heap(context.GetDescriptors().GetResourceSrvHeap())
    {
        for (auto& marker : frameMarkers) {
            marker = std::make_shared<FrameRetirement>();
        }
    }
    std::atomic<bool> alive{true};  ///< プールが稼働中か。停止後は新しい作業を受け付けない。
    ComPtr<ID3D12Device> device;  ///< D3D12 デバイス。
    ComPtr<ID3D12CommandQueue> queue;  ///< 直接キュー。
    ComPtr<ID3D12CommandQueue> computeQueue;  ///< コンピュートキュー。
    ComPtr<ID3D12Fence> frameFence;  ///< フレーム終了を知らせるフェンス。
    ComPtr<ID3D12DescriptorHeap> heap;  ///< ディスクリプタヒープ。
    std::array<PreparedSlot, MAX_SLOTS> slots;  ///< 貸し出し用のスロット。
    std::array<std::shared_ptr<FrameRetirement>, MAX_SLOTS + 1> frameMarkers;  ///< フレームの終了印。スロットごとに 1 つ多く持つ。
    std::atomic<std::shared_ptr<FrameRetirement>> currentFrame;  ///< 現在のフレームの終了印。
    std::atomic<bool> frameOpen{false};  ///< フレームが開いているか。
};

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
    const void* OutputResource(size_t row) const noexcept override
    { return row < writes.size() && m_pool->alive.load(std::memory_order_acquire)
        && m_pool->slots[m_index].owner && m_pool->slots[m_index].owner->alive.load(std::memory_order_acquire)
        && m_pool->slots[m_index].submitted.load(std::memory_order_acquire) == 2
        && writes[row].recorded && m_pool->slots[m_index].outputs[row].version->value.load(std::memory_order_acquire) == writes[row].resultingVersion
        ? m_pool->slots[m_index].outputs[row].resource.Get() : nullptr; }
    // 出力バッファの GPU アドレスを返す (加速構造の構築などで頂点として使うため)。
    uint64_t OutputAddress(size_t row) const noexcept override
    {
        const auto* resource = static_cast<const ID3D12Resource*>(OutputResource(row));
        return resource ? const_cast<ID3D12Resource*>(resource)->GetGPUVirtualAddress() : 0;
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

namespace {
/// @brief 1 回の依頼 (チケット) で受け付けるスキニング要求の最大件数。配置計画の配列の大きさでもある。
constexpr size_t MAX_REQUESTS = 256;
/// @brief 1 要求ぶんの定数領域 [byte]。256 バイトずつ、スキニング定数・bindless 番号・空の定数の 3 つぶん。
constexpr size_t CONSTANT_BYTES_PER_REQUEST = 768;
/// @brief 1 要求が使うディスクリプターの数。変形前の頂点の SRV、ボーンの SRV、出力の UAV。
constexpr size_t DESCRIPTORS_PER_REQUEST = 3;
/// @brief ルートシグネチャが持つ定数バッファ (b0〜b13) の数。使わないものにも有効なアドレスを入れる。
constexpr uint32_t ROOT_CONSTANT_BUFFER_COUNT = 14;
/// @brief SkinningCompute.cs.hlsl の numthreads と同じ値。1 グループが処理する頂点数。
constexpr uint32_t SKINNING_GROUP_SIZE = 64;

/// @brief 変形前の頂点データを、アップロードバッファのどこに置くかの計画。同じ元データを何度も参照する依頼があれば、1 つにまとめる。
struct SourceLayout {
    ResourceHandle<BufferTag> handle;  ///< 元頂点バッファのハンドル。
    uint64_t version = 0;  ///< 元頂点の内容バージョン。
    uint32_t count = 0, largestBone = 0;  ///< 頂点数と最大のボーン番号。
    size_t offset = 0;  ///< アップロード資源内の書き込み位置 [byte]。
    bool copied = false;  ///< アップロード資源へコピー済みか。
};

/// @brief アップロードバッファの配置計画。先頭はボーン行列、その次に変形前の頂点、最後に定数を並べる。
struct UploadPlan {
    std::array<SourceLayout, MAX_REQUESTS> sources{};  ///< 重複を除いた元頂点の配置。
    std::array<size_t, MAX_REQUESTS> requestSources{};  ///< 各要求が使う sources の番号。
    size_t sourceCount = 0;  ///< sources の使用数。
    size_t constantsStart = 0;  ///< 定数領域の開始位置 [byte]。256 バイト境界。
    size_t uploadBytes = 0;  ///< アップロードバッファ全体の大きさ [byte]。
    size_t outputBytes = 0;  ///< 全出力バッファの合計 [byte]。
};

/// @brief 途中で失敗して抜けても、コマンドリストが Close されないまま残らないようにする見張り。
struct RecordingGuard {
    ID3D12GraphicsCommandList* commands;  ///< 記録中のコマンドリスト。
    bool closed = false;  ///< コマンドリストを Close 済みか。
    ~RecordingGuard()
    {
        if (!closed) {
            commands->Close();
        }
    }
};

/// @brief 1 回の PrepareDX12Skinning の間じゅう共有する状態。分割した各段階へ長い引数列を渡さずに済ませるためにまとめる。
struct SkinningJob {
    const DX12PreparedSkinningRefs& refs;  ///< 描画側の持ち物 (コンテキスト・状態追跡・リソース管理)。
    ID3D12Device* device;  ///< D3D12 デバイス。
    PreparedSlot& slot;  ///< 借りたスロット。
    const std::shared_ptr<prepared_skinning_detail::ResourceOwner>& owner;  ///< 資源の所有者。
    const bool& callbackObserved;  ///< 外部コールバックが割り込んだか。true なら作業を捨てる。
    std::span<const CapturedSkinningRequest> requests;  ///< スキニング要求。
    std::span<const math::Matrix4> matrices;  ///< 全要求のボーン行列。
    UploadPlan& plan;  ///< アップロードバッファの配置計画。
    uint8_t* mapped = nullptr;  ///< Map したアップロードバッファの CPU アドレス。
    uint32_t descriptorIncrement = 0;  ///< ディスクリプター 1 つぶんの間隔 [byte]。
    size_t accountedBytes = 0;  ///< プール全体で数えたメモリ使用量 [byte]。
    size_t slotSourceBytes = 0;  ///< このスロットの元頂点の複製が持つメモリ [byte]。

    /// @brief 資源の所有者がまだ生きているか。
    bool OwnerAlive() const { return owner->alive.load(std::memory_order_acquire); }
    /// @brief 外部コールバックの割り込みが無く、所有者も生きているか。
    bool Alive() const { return !callbackObserved && OwnerAlive(); }
};

/// @brief 依頼を受け付けてよい前提条件 (プール稼働中・bindless 対応・フレーム記録中・件数) を満たすか。
bool CanStartPreparing(const std::shared_ptr<DX12PreparedSkinningPool>& pool, DX12Context& context, size_t requestCount)
{
    if (!pool || !pool->alive.load(std::memory_order_acquire) || !context.SupportsBindless()) {
        return false;
    }
    if (!context.GetFrameSync().IsFrameOpen() || context.GetFrameSync().IsComputeListOpen()) {
        return false;
    }
    return requestCount != 0 && requestCount <= MAX_REQUESTS;
}

/// @brief スロットを再利用してよいか。前回の使用が GPU で終わっているときだけ true。
/// @note フレーム終端で確定した fence 値と、スキニング専用の fence の両方が、記録した値まで進んでいるかを確かめる。
bool IsSlotRetired(const DX12PreparedSkinningPool& pool, const PreparedSlot& candidate)
{
    if (candidate.frameRetirement) {
        const uint64_t frameFenceValue = candidate.frameRetirement->actualFence.load(std::memory_order_acquire);
        if (frameFenceValue == 0 || frameFenceValue == UINT64_MAX) {
            return false;
        }
        if (pool.frameFence->GetCompletedValue() < frameFenceValue) {
            return false;
        }
    }
    if (candidate.fenceValue != 0) {
        if (candidate.fenceValue == (std::numeric_limits<uint64_t>::max)() || !candidate.fence) {
            return false;
        }
        if (candidate.fence->GetCompletedValue() < candidate.fenceValue) {
            return false;
        }
    }
    return true;
}

/// @brief 空いているスロットの番号を返す (無ければ MAX_SLOTS)。
/// @note 同時に、全スロットが保持しているメモリの合計を totalBytes へ数える (予算の上限を超えないか調べるため)。
size_t SelectSlot(const DX12PreparedSkinningPool& pool, size_t& totalBytes)
{
    size_t index = MAX_SLOTS;
    for (size_t i = 0; i < pool.slots.size(); ++i) {
        const auto& candidate = pool.slots[i];
        totalBytes += candidate.uploadCapacity;
        for (const auto& snapshot : candidate.sourceSnapshots) {
            totalBytes += snapshot.bytes.capacity();
        }
        for (const auto& output : candidate.outputs) {
            totalBytes += output.bytes;
        }
        // 予算の集計は全枠で行い、再利用の検査はまだ候補が決まっていないときだけ行う。
        if (index != MAX_SLOTS || candidate.leased.load(std::memory_order_acquire)) {
            continue;
        }
        if (IsSlotRetired(pool, candidate)) {
            index = i;
        }
    }
    return index;
}

/// @brief 依頼を 1 件ずつ検査し、同じ元頂点を使うものはまとめて配置を決める。頂点数やボーン数が不正なら false。
bool PlanUpload(std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices, UploadPlan& plan)
{
    size_t inputCursor = Align256(matrices.size_bytes());
    for (size_t row = 0; row < requests.size(); ++row) {
        const auto& request = requests[row];
        if (request.outputVertices.IsValid() || !request.vertexCount || request.vertexCount > 65535u * 64u
            || !request.boneCount || request.boneOffset > matrices.size()
            || request.boneCount > matrices.size() - request.boneOffset) {
            return false;
        }
        size_t sourceIndex = 0;
        while (sourceIndex < plan.sourceCount && !(plan.sources[sourceIndex].handle == request.sourceVertices
            && plan.sources[sourceIndex].version == request.sourceVersion && plan.sources[sourceIndex].count == request.vertexCount)) {
            ++sourceIndex;
        }
        if (sourceIndex == plan.sourceCount) {
            // 構造化バッファは 1 要素の大きさの倍数の位置から始める必要があるので、切り上げて位置を揃える。
            inputCursor = (inputCursor + sizeof(SkinnedVertex) - 1u) / sizeof(SkinnedVertex) * sizeof(SkinnedVertex);
            plan.sources[plan.sourceCount++] = {request.sourceVertices, request.sourceVersion, request.vertexCount, 0, inputCursor, false};
            inputCursor += static_cast<size_t>(request.vertexCount) * sizeof(SkinnedVertex);
        }
        plan.requestSources[row] = sourceIndex;
        plan.outputBytes += static_cast<size_t>(request.vertexCount) * sizeof(Vertex);
    }
    // 定数バッファは 256 バイト境界から。
    plan.constantsStart = Align256(inputCursor);
    plan.uploadBytes = plan.constantsStart + requests.size() * CONSTANT_BYTES_PER_REQUEST;
    return true;
}

/// @brief アロケーター・フェンス・コマンドリストを、まだ無ければ作り、記録できる状態 (Reset 済み) にする。
bool ResetCommandList(ID3D12Device* device, PreparedSlot& slot)
{
    if (!slot.allocator && FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))) {
        return false;
    }
    if (!slot.fence && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.fence)))) {
        return false;
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandallocator-reset GPU completion precedes allocator reuse.
    // アロケーターを再利用するには、GPU がそれを使い終わっている必要がある。スロット選びで完了を確かめてある。
    if (FAILED(slot.allocator->Reset())) {
        return false;
    }
    if (slot.commands) {
        return SUCCEEDED(slot.commands->Reset(slot.allocator.Get(), slot.pipeline.Get()));
    }
    return SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
        slot.pipeline.Get(), IID_PPV_ARGS(&slot.commands)));
}

/// @brief アップロードバッファとディスクリプターヒープが足りなければ、大きいものを作り直す。
bool EnsureUploadResources(SkinningJob& job)
{
    auto& slot = job.slot;
    if (slot.uploadCapacity < job.plan.uploadBytes) {
        slot.upload.Reset();
        if (!CreateUpload(job.device, job.plan.uploadBytes, slot.upload)) {
            return false;
        }
        slot.uploadCapacity = job.plan.uploadBytes;
    }
    // ディスクリプターヒープ (ビューを置く表) は、依頼 1 件につき 3 つ要るので、足りなければ作り直す。シェーダーから見える (SHADER_VISIBLE) 指定が要る。
    const size_t descriptorCount = job.requests.size() * DESCRIPTORS_PER_REQUEST;
    if (slot.descriptorCapacity < descriptorCount) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = static_cast<UINT>(descriptorCount);
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        slot.descriptors.Reset();
        if (FAILED(job.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&slot.descriptors)))) {
            return false;
        }
        slot.descriptorCapacity = desc.NumDescriptors;
    }
    return true;
}

/// @brief アップロードバッファを CPU から書けるようにして (Map)、先頭へボーン行列を書き込む。
bool MapUploadBuffer(SkinningJob& job)
{
    void* memory = nullptr;
    // 読み取り範囲を空にして、CPU が読まないことを伝える。
    const D3D12_RANGE readRange{0, 0};
    if (FAILED(job.slot.upload->Map(0, &readRange, &memory))) {
        return false;
    }
    job.mapped = static_cast<uint8_t*>(memory);
    std::memcpy(job.mapped, job.matrices.data(), job.matrices.size_bytes());
    job.descriptorIncrement = job.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}

/// @brief ヒープ内の entry 番目のディスクリプターの CPU 側の位置を求める。
D3D12_CPU_DESCRIPTOR_HANDLE DescriptorAt(const SkinningJob& job, size_t entry)
{
    auto handle = job.slot.descriptors->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += entry * job.descriptorIncrement;
    return handle;
}

/// @brief 頂点が参照する最大のボーン番号を調べる。ボーン行列の数を超えていたら、範囲外を読むので依頼を断る材料になる。
uint32_t FindLargestBone(const std::vector<uint8_t>& bytes, uint32_t vertexCount)
{
    const auto* vertices = static_cast<const SkinnedVertex*>(static_cast<const void*>(bytes.data()));
    uint32_t largestBone = 0;
    for (uint32_t vertex = 0; vertex < vertexCount; ++vertex) {
        for (uint32_t bone : vertices[vertex].boneIndices) {
            largestBone = (std::max)(largestBone, bone);
        }
    }
    return largestBone;
}

/// @brief 複製バッファの容量を sourceBytes 以上にする。スロット単位とプール全体の両方の上限を超えるなら false。
bool ReserveSnapshotBytes(SkinningJob& job, SourceSnapshot& captured, size_t sourceBytes)
{
    if (captured.bytes.capacity() >= sourceBytes) {
        captured.bytes.resize(sourceBytes);
        return true;
    }
    const size_t oldCapacity = captured.bytes.capacity();
    const size_t retainedSlotBytes = job.slotSourceBytes - oldCapacity;
    const size_t retainedPoolBytes = job.accountedBytes - oldCapacity;
    if (sourceBytes > MAX_TICKET_BYTES - retainedSlotBytes || sourceBytes > MAX_BYTES - retainedPoolBytes) {
        return false;
    }
    // 旧容量を解放してから確保し、vector の実 capacity を公開前に両上限へ照合する。
    // 容量の増減を、スロット単位とプール全体の両方の上限で確かめながら行う。
    std::vector<uint8_t>().swap(captured.bytes);
    job.slotSourceBytes = retainedSlotBytes;
    job.accountedBytes = retainedPoolBytes;
    std::vector<uint8_t> bytes(sourceBytes);
    if (bytes.capacity() > MAX_TICKET_BYTES - job.slotSourceBytes || bytes.capacity() > MAX_BYTES - job.accountedBytes) {
        return false;
    }
    job.slotSourceBytes += bytes.capacity();
    job.accountedBytes += bytes.capacity();
    captured.bytes.swap(bytes);
    return true;
}

/// @brief 元頂点の複製を返す。以前に複製した同じ内容があればそれを使い、なければ複製枠を 1 つ選び (古いものから順に上書き)、元のバッファの内容を複製する。失敗なら nullptr。
SourceSnapshot* AcquireSnapshot(SkinningJob& job, const CapturedSkinningRequest& request, DX12Buffer& source, size_t sourceBytes)
{
    auto& resources = job.refs.resources;
    auto& slot = job.slot;
    for (auto& snapshot : slot.sourceSnapshots) {
        if (snapshot.source == request.sourceVertices && snapshot.resourceInstance == resources.GetInstanceId() && snapshot.resourceEpoch.IsCurrent(resources) && snapshot.contentVersion == request.sourceVersion && snapshot.vertexCount == request.vertexCount) {
            return &snapshot;
        }
    }
    SourceSnapshot* captured = &slot.sourceSnapshots[slot.nextSourceSnapshot];
    slot.nextSourceSnapshot = (slot.nextSourceSnapshot + 1u) % slot.sourceSnapshots.size();
    captured->source = {};
    if (!ReserveSnapshotBytes(job, *captured, sourceBytes)) {
        return nullptr;
    }
    if (!source.CopyData(0, sourceBytes, captured->bytes.data()) || source.GetContentVersion() != request.sourceVersion || !job.OwnerAlive()) {
        return nullptr;
    }
    captured->resourceInstance = resources.GetInstanceId();
    captured->resourceEpoch = resources.Lifetime().CurrentEpoch();
    captured->contentVersion = request.sourceVersion;
    captured->vertexCount = request.vertexCount;
    captured->largestBone = FindLargestBone(captured->bytes, request.vertexCount);
    captured->source = request.sourceVertices;
    return captured;
}

/// @brief この要求の元頂点を、まだアップロードバッファへ写していなければ写す。
/// @note 元のバッファが今も同じ内容 (版) であることを確かめてから写す。
bool StageSource(SkinningJob& job, const CapturedSkinningRequest& request, SourceLayout& layout)
{
    if (layout.copied) {
        return true;
    }
    const size_t sourceBytes = static_cast<size_t>(request.vertexCount) * sizeof(SkinnedVertex);
    auto* source = static_cast<DX12Buffer*>(job.refs.resources.Get(request.sourceVertices));
    if (!job.Alive() || !source || source->IsGpuWritable() || source->GetStride() != sizeof(SkinnedVertex) || source->GetDataSize() < sourceBytes || source->GetContentVersion() != request.sourceVersion) {
        return false;
    }
    SourceSnapshot* captured = AcquireSnapshot(job, request, *source, sourceBytes);
    if (!captured) {
        return false;
    }
    // 完全一致 hit も native 版と owner を再検証し、UPLOAD は CPU 書込み先に限定する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12resource-map Simple Usage Models: avoid CPU reads from UPLOAD heaps.
    // 複製した頂点を、アップロードバッファの決めた位置へコピーする。
    std::memcpy(job.mapped + layout.offset, captured->bytes.data(), sourceBytes);
    if (!job.Alive() || source->GetContentVersion() != request.sourceVersion) {
        return false;
    }
    layout.largestBone = captured->largestBone;
    layout.copied = true;
    return true;
}

/// @brief 古い出力バッファを手放し、GPU が書き込める頂点バッファ (UAV 付き) と Raw SRV を作り直す。
bool RebuildOutput(SkinningJob& job, OutputLease& output, uint32_t required)
{
    auto& resources = job.refs.resources;
    auto& descriptors = job.refs.context.GetDescriptors();
    if (output.srv != INVALID_BINDLESS_INDEX) {
        descriptors.FreeBindlessSlot(output.srv);
    }
    job.refs.tracker.Remove(output.resource.Get());
    output = {};
    output.srv = INVALID_BINDLESS_INDEX;
    output.handle = resources.Buffers().CreateGpuWritableVertex(required, sizeof(Vertex));
    if (!job.Alive()) {
        return false;
    }
    auto* buffer = static_cast<DX12Buffer*>(resources.Get(output.handle));
    if (!buffer || !buffer->IsGpuWritable()) {
        return false;
    }
    output.resource = buffer->GetResource();
    output.owner = job.owner;
    output.version = buffer->RetainPreparedWriteVersion();
    output.bytes = required;
    output.srv = descriptors.AllocateBindlessSlot();
    if (output.srv == INVALID_BINDLESS_INDEX) {
        return false;
    }
    // 出力を描画シェーダーから読めるよう、4 バイト単位の Raw SRV を作って bindless の表の枠へ書き込む。
    D3D12_SHADER_RESOURCE_VIEW_DESC raw{};
    raw.Format = DXGI_FORMAT_R32_TYPELESS;
    raw.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    raw.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    raw.Buffer.NumElements = required / sizeof(uint32_t);
    raw.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    job.device->CreateShaderResourceView(output.resource.Get(), &raw, descriptors.GetBindlessCpu(output.srv));
    return true;
}

/// @brief 出力バッファを用意する。すでにあって大きさが足りれば使い回し、足りなければ解放して作り直す。
bool EnsureOutput(SkinningJob& job, const CapturedSkinningRequest& request, OutputLease& output)
{
    auto& resources = job.refs.resources;
    auto* buffer = output.owner == job.owner ? static_cast<DX12Buffer*>(resources.Get(output.handle)) : nullptr;
    if (!job.Alive()) {
        return false;
    }
    const auto required = static_cast<uint32_t>(request.vertexCount * sizeof(Vertex));
    if (buffer && output.resource && buffer->GetResource() == output.resource.Get()
        && output.version && output.bytes >= required) {
        return true;
    }
    if (output.handle.IsValid() && buffer && buffer->GetResource() == output.resource.Get()) {
        resources.Release(output.handle);
    }
    if (!job.Alive()) {
        return false;
    }
    return RebuildOutput(job, output, required);
}

/// @brief コンピュートシェーダーが読む入力のビューを作る。変形前の頂点 (構造化 SRV)、ボーン行列 (構造化 SRV)、書き込み先の出力 (UAV)。
/// @note 1 依頼につき連続した 3 つの枠を使う。
void WriteViews(const SkinningJob& job, size_t i, const CapturedSkinningRequest& request, size_t sourceOffset, const OutputLease& output)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC sourceDesc{};
    sourceDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    sourceDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sourceDesc.Buffer.NumElements = request.vertexCount;
    sourceDesc.Buffer.StructureByteStride = sizeof(SkinnedVertex);
    // 構造化 SRV の FirstElement は byte offset ではなく stride の倍数。
    sourceDesc.Buffer.FirstElement = sourceOffset / sizeof(SkinnedVertex);
    job.device->CreateShaderResourceView(job.slot.upload.Get(), &sourceDesc, DescriptorAt(job, i * DESCRIPTORS_PER_REQUEST));
    D3D12_SHADER_RESOURCE_VIEW_DESC bones{};
    bones.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    bones.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    bones.Buffer.NumElements = static_cast<UINT>(job.matrices.size());
    bones.Buffer.StructureByteStride = sizeof(math::Matrix4);
    job.device->CreateShaderResourceView(job.slot.upload.Get(), &bones, DescriptorAt(job, i * DESCRIPTORS_PER_REQUEST + 1));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = request.vertexCount;
    uav.Buffer.StructureByteStride = sizeof(Vertex);
    job.device->CreateUnorderedAccessView(output.resource.Get(), nullptr, &uav, DescriptorAt(job, i * DESCRIPTORS_PER_REQUEST + 2));
}

/// @brief この依頼用の定数 (頂点数とボーンの開始位置) とビューの番号の表をアップロードバッファへ書き、
/// @note ルートの定数バッファへ結び付けて、バリアで挟んだ Dispatch を記録する。
void RecordDispatch(const SkinningJob& job, size_t i, const CapturedSkinningRequest& request, const OutputLease& output)
{
    auto* mapped = job.mapped;
    ID3D12GraphicsCommandList* commands = job.slot.commands.Get();
    const auto constantOffset = job.plan.constantsStart + i * CONSTANT_BYTES_PER_REQUEST;
    std::memset(mapped + constantOffset, 0, CONSTANT_BYTES_PER_REQUEST);
    const uint32_t constants[4] = {request.vertexCount, request.boneOffset, 0, 0};
    std::memcpy(mapped + constantOffset, constants, sizeof(constants));
    const auto first = static_cast<uint32_t>(i * DESCRIPTORS_PER_REQUEST);
    BindlessIndicesConstants indices;
    indices.Reset();
    indices.pixel[srv::SKIN_SRC_VERTICES] = first;
    indices.pixel[srv::SKIN_BONES] = first + 1;
    indices.uav[uav::SKINNED_VERTICES] = first + 2;
    std::memcpy(mapped + constantOffset + 256u, &indices, sizeof(indices));
    const auto address = job.slot.upload->GetGPUVirtualAddress() + constantOffset;
    // ルートシグネチャの定数バッファ b0〜b13 には、使わなくても有効なアドレスを入れておく (空の領域を指させる)。スキニング用の b を上書きする。
    for (uint32_t cb = 0; cb < ROOT_CONSTANT_BUFFER_COUNT; ++cb) {
        commands->SetComputeRootConstantBufferView(cb, address + 512u);
    }
    commands->SetComputeRootConstantBufferView(cb::SKIN_COMPUTE, address);
    commands->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, address + 256u);
    // 出力バッファを、書き込み用の状態 (UNORDERED_ACCESS) へ切り替えてから、
    auto barrier = Transition(output.resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    commands->ResourceBarrier(1, &barrier);
    // コンピュートシェーダーを実行する。1 グループが 64 スレッド (SkinningCompute.cs.hlsl の numthreads) で、頂点 1 つを 1 スレッドが変形するので、頂点数を 64 で割って切り上げた数のグループを起動する。
    commands->Dispatch((request.vertexCount - 1u) / SKINNING_GROUP_SIZE + 1u, 1, 1);
    // 書き込みが終わったので COMMON へ戻す。次に読む側 (描画や加速構造の構築) が必要な状態へ切り替える。
    barrier = Transition(output.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    commands->ResourceBarrier(1, &barrier);
}

/// @brief i 番目の依頼を記録する。元頂点の写し・出力バッファの用意・ビューの作成・Dispatch の記録を順に行い、失敗したら false。
bool RecordRequest(SkinningJob& job, size_t i)
{
    const auto& request = job.requests[i];
    auto& layout = job.plan.sources[job.plan.requestSources[i]];
    if (!StageSource(job, request, layout)) {
        return false;
    }
    if (layout.largestBone >= request.boneCount) {
        return false;
    }
    auto& output = job.slot.outputs[i];
    if (!EnsureOutput(job, request, output)) {
        return false;
    }
    // 出力の内容の版 (書き込み前) を記録する。投入のときに、この版のままかを確かめる。
    const uint64_t previous = output.version->value.load(std::memory_order_acquire);
    if (previous == (std::numeric_limits<uint64_t>::max)()) {
        return false;
    }
    // 再利用した buffer は final-mainframe fence 完了済みで、ExecuteCommandLists 境界の buffer decay 後にある。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 State decay to COMMON.
    // 状態追跡へ COMMON の状態で登録し直す。前回の使用が終わっていれば、バッファは自動的に COMMON へ戻っている。
    job.refs.tracker.Register(output.resource.Get(), D3D12_RESOURCE_STATE_COMMON);
    WriteViews(job, i, request, layout.offset, output);
    RecordDispatch(job, i, request, output);
    job.slot.writes.push_back({output.handle, previous, previous, false, request.vertexCount});
    return true;
}
/// @brief スキニング用のコンピュートシェーダー (SkinningCompute.cs.hlsl) だけを受け付け、その PSO (シェーダーなどの設定一式) を返す。条件を満たさなければ nullptr。
ID3D12PipelineState* ResolveSkinningPso(const DX12PreparedSkinningRefs& refs, ResourceHandle<ShaderTag> shaderHandle,
    const std::shared_ptr<prepared_skinning_detail::ResourceOwner>& owner, const bool& callbackObserved)
{
    auto* shader = static_cast<DX12Shader*>(refs.resources.Get(shaderHandle));
    if (callbackObserved || !shader || !shader->IsCompute() || !shader->GetPath().ends_with("SkinningCompute.cs.hlsl")) {
        return nullptr;
    }
    auto* pso = refs.pipelines.GetOrCreateCompute(*shader);
    if (callbackObserved || !pso || !owner->alive.load(std::memory_order_acquire)) {
        return nullptr;
    }
    return pso;
}

/// @brief メモリ使用量の予算 (1 依頼の上限とプール全体の上限) に収まるか。
bool FitsMemoryBudget(const UploadPlan& plan, size_t totalBytes)
{
    return plan.uploadBytes <= MAX_TICKET_BYTES && plan.outputBytes <= MAX_TICKET_BYTES
        && totalBytes + plan.uploadBytes + plan.outputBytes <= MAX_BYTES;
}

/// @brief 借りたスロットの前回の状態を捨て、今回の所有者・PSO・ルートシグネチャを結び付ける。
void ResetSlotState(const std::shared_ptr<DX12PreparedSkinningPool>& pool, const SkinningJob& job, ID3D12PipelineState* pso)
{
    auto& slot = job.slot;
    slot.submitted.store(0, std::memory_order_release);
    slot.frameRetirement.reset();
    if (!pool->currentFrame.load(std::memory_order_acquire)) {
        BeginPreparedSkinningFrame(pool);
    }
    slot.owner = job.owner;
    slot.pipeline = pso;
    slot.root = job.refs.pipelines.GetComputeRootSignature();
}

/// @brief 出力の記録枠を用意し、コマンドリストへこのシェーダーが使うディスクリプターヒープとルートシグネチャを教える。
void BeginRecording(SkinningJob& job)
{
    auto& slot = job.slot;
    slot.outputs.resize((std::max)(slot.outputs.size(), job.requests.size()));
    slot.writes.clear();
    slot.writes.reserve(job.requests.size());
    ID3D12DescriptorHeap* heaps[] = {slot.descriptors.Get()};
    slot.commands->SetDescriptorHeaps(1, heaps);
    slot.commands->SetComputeRootSignature(slot.root.Get());
}

/// @brief 全依頼を順に記録し、アップロードバッファの Map を解除してコマンドリストを閉じる (Close)。閉じたものだけが GPU へ送れる。
/// @note どれか 1 件でも失敗したら false (全体を捨てる)。
bool RecordAllRequests(SkinningJob& job, RecordingGuard& recording)
{
    bool valid = true;
    for (size_t i = 0; i < job.requests.size() && valid; ++i) {
        valid = RecordRequest(job, i);
    }
    job.slot.upload->Unmap(0, nullptr);
    const HRESULT closeResult = job.slot.commands->Close();
    recording.closed = true;
    return valid && SUCCEEDED(closeResult) && job.Alive();
}
} // namespace

/// @brief スキニングの依頼を 1 つのコマンドリストへ記録して、作業 (NativeWork) として返す。GPU への投入は Submit で後から行う。
/// @note 条件を満たさない (上限超過・不正な入力・空きスロット無し・コールバックから呼ばれたなど) ときは空を返し、呼び出し側が通常の経路へ切り替える。
std::unique_ptr<prepared_skinning_detail::NativeWork> PrepareDX12Skinning(
    const DX12PreparedSkinningRefs& refs, ResourceHandle<ShaderTag> shaderHandle,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    const auto& pool = refs.pool;
    auto& resources = refs.resources;
    if (!CanStartPreparing(pool, refs.context, requests.size())) {
        return {};
    }
    // 外部コールバック (例えば C# から呼ばれる処理) が途中で割り込んだことを検出する印。割り込まれたら、状態が変わった恐れがあるので作業を捨てる。
    bool callbackObserved = false;
    const core::ExternalCallbackScope callbackScope([](void* state) {
        *static_cast<bool*>(state) = true;
        return false;
    }, &callbackObserved);
    // リソースの所有者を確保する。作業が終わるまで、リソースが解放されないようにするため。
    auto owner = prepared_skinning_detail::AcquireResourceOwner(resources);
    if (!owner) {
        return {};
    }
    auto* pso = ResolveSkinningPso(refs, shaderHandle, owner, callbackObserved);
    if (!pso) {
        return {};
    }
    size_t totalBytes = 0;
    const size_t index = SelectSlot(*pool, totalBytes);
    UploadPlan plan;
    if (index == MAX_SLOTS || !PlanUpload(requests, matrices, plan) || !FitsMemoryBudget(plan, totalBytes)) {
        return {};
    }
    auto& slot = pool->slots[index];
    SkinningJob job{refs, refs.context.GetDevice(), slot, owner, callbackObserved, requests, matrices, plan};
    job.accountedBytes = totalBytes + plan.uploadBytes + plan.outputBytes;
    for (const auto& snapshot : slot.sourceSnapshots) {
        job.slotSourceBytes += snapshot.bytes.capacity();
    }
    // ここからスロットを貸し出し中にする。work の寿命が尽きると貸し出しも自動的に解除される。
    slot.leased.store(true, std::memory_order_release);
    auto work = std::make_unique<DX12PreparedWork>(pool, index);
    ResetSlotState(pool, job, pso);
    if (!ResetCommandList(job.device, slot)) {
        return {};
    }
    RecordingGuard recording{slot.commands.Get()};
    if (!EnsureUploadResources(job) || !MapUploadBuffer(job)) {
        return {};
    }
    BeginRecording(job);
    if (!RecordAllRequests(job, recording)) {
        return {};
    }
    // 作業に、出力の記録と、作成時のリソースの世代を持たせて返す。あとで Submit するときに、リソースが差し替わっていないかを確かめるため。
    work->writes = slot.writes;
    work->instance = resources.GetInstanceId();
    work->epoch = resources.Lifetime().CurrentEpoch();
    work->frame = resources.Lifetime().FrameStamp();
    return work;
}
} // namespace fbzz::renderer
