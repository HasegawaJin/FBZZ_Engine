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

// スキニングの依頼を 1 つのコマンドリストへ記録して、作業 (NativeWork) として返す。GPU への投入は Submit で後から行う。
// 条件を満たさない (上限超過・不正な入力・空きスロット無し・コールバックから呼ばれたなど) ときは空を返し、呼び出し側が通常の経路へ切り替える。
std::unique_ptr<prepared_skinning_detail::NativeWork> PrepareDX12Skinning(
    const std::shared_ptr<DX12PreparedSkinningPool>& pool, DX12Context& context,
    DX12PsoCache& pipelines, DX12StateTracker& tracker, ResourceManager& resources,
    ResourceHandle<ShaderTag> shaderHandle, std::span<const CapturedSkinningRequest> requests,
    std::span<const math::Matrix4> matrices)
{
    if (!pool || !pool->alive.load(std::memory_order_acquire) || !context.SupportsBindless()
        || !context.GetFrameSync().IsFrameOpen() || context.GetFrameSync().IsComputeListOpen() || requests.empty() || requests.size() > 256) {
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
    // スキニング用のコンピュートシェーダー (SkinningCompute.cs.hlsl) だけを受け付ける。
    auto* shader = static_cast<DX12Shader*>(resources.Get(shaderHandle));
    if (callbackObserved || !shader || !shader->IsCompute() || !shader->GetPath().ends_with("SkinningCompute.cs.hlsl")) {
        return {};
    }
    // コンピュート用の PSO (シェーダーなどの設定一式) を取得する。
    auto* pso = pipelines.GetOrCreateCompute(*shader);
    if (callbackObserved || !pso || !owner->alive.load(std::memory_order_acquire)) {
        return {};
    }
    // 空いているスロットを探しながら、全スロットが保持しているメモリの合計も数える (予算の上限を超えないか調べるため)。
    size_t index = MAX_SLOTS;
    size_t totalBytes = 0;
    for (size_t i = 0; i < pool->slots.size(); ++i) {
        auto& candidate = pool->slots[i];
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

        // フレーム終端で確定した値と、個別の提出で記録した値の両方を待つ。
        // スロットを再利用してよいのは、前回の使用が GPU で終わっているときだけ。フレーム全体の fence と、スキニング専用の fence の両方が、記録した値まで進んでいるかを確かめる。
        if (candidate.frameRetirement) {
            const uint64_t frameFenceValue = candidate.frameRetirement->actualFence.load(std::memory_order_acquire);
            if (frameFenceValue == 0 || frameFenceValue == UINT64_MAX) {
                continue;
            }
            if (pool->frameFence->GetCompletedValue() < frameFenceValue) {
                continue;
            }
        }
        if (candidate.fenceValue != 0) {
            if (candidate.fenceValue == (std::numeric_limits<uint64_t>::max)() || !candidate.fence) {
                continue;
            }
            if (candidate.fence->GetCompletedValue() < candidate.fenceValue) {
                continue;
            }
        }
        index = i;
    }
    if (index == MAX_SLOTS) {
        return {};
    }
    auto& slot = pool->slots[index];
    // 変形前の頂点データを、アップロードバッファのどこに置くかの計画。同じ元データを何度も参照する依頼があれば、1 つにまとめる。
    struct SourceLayout {
        ResourceHandle<BufferTag> handle;  ///< 元頂点バッファのハンドル。
        uint64_t version = 0;  ///< 元頂点の内容バージョン。
        uint32_t count = 0, largestBone = 0;  ///< 頂点数と最大のボーン番号。
        size_t offset = 0;  ///< アップロード資源内の書き込み位置 [byte]。
        bool copied = false;  ///< アップロード資源へコピー済みか。
    };
    // アップロードバッファの配置を決める。先頭はボーン行列、その次に変形前の頂点、最後に定数を並べる。
    std::array<SourceLayout, 256> sources{};
    std::array<size_t, 256> requestSources{};
    size_t sourceCount = 0;
    size_t inputCursor = Align256(matrices.size_bytes());
    size_t outputBytes = 0;
    // 依頼を 1 件ずつ検査し、同じ元頂点を使うものはまとめて配置を決める。頂点数やボーン数が不正なら中止する。
    for (size_t row = 0; row < requests.size(); ++row) {
        const auto& request = requests[row];
        if (request.outputVertices.IsValid() || !request.vertexCount || request.vertexCount > 65535u * 64u
            || !request.boneCount || request.boneOffset > matrices.size()
            || request.boneCount > matrices.size() - request.boneOffset) {
            return {};
        }
        size_t sourceIndex = 0;
        while (sourceIndex < sourceCount && !(sources[sourceIndex].handle == request.sourceVertices
            && sources[sourceIndex].version == request.sourceVersion && sources[sourceIndex].count == request.vertexCount)) {
            ++sourceIndex;
        }
        if (sourceIndex == sourceCount) {
            // 構造化バッファは 1 要素の大きさの倍数の位置から始める必要があるので、切り上げて位置を揃える。
            inputCursor = (inputCursor + sizeof(SkinnedVertex) - 1u) / sizeof(SkinnedVertex) * sizeof(SkinnedVertex);
            sources[sourceCount++] = {request.sourceVertices, request.sourceVersion, request.vertexCount, 0, inputCursor, false};
            inputCursor += static_cast<size_t>(request.vertexCount) * sizeof(SkinnedVertex);
        }
        requestSources[row] = sourceIndex;
        outputBytes += static_cast<size_t>(request.vertexCount) * sizeof(Vertex);
    }
    // 定数バッファは 256 バイト境界から。1 依頼につき 768 バイトを使う (256 バイトずつ、スキニング定数・bindless 番号・空の定数の 3 つぶん)。
    const size_t constantsStart = Align256(inputCursor);
    const size_t uploadBytes = constantsStart + requests.size() * 768u;
    if (uploadBytes > MAX_TICKET_BYTES || outputBytes > MAX_TICKET_BYTES
        || totalBytes + uploadBytes + outputBytes > MAX_BYTES) {
        return {};
    }
    // メモリ使用量の予算を超える依頼は断る。
    size_t accountedBytes = totalBytes + uploadBytes + outputBytes;
    size_t slotSourceBytes = 0;
    for (const auto& snapshot : slot.sourceSnapshots) {
        slotSourceBytes += snapshot.bytes.capacity();
    }
    // ここからスロットを貸し出し中にする。
    slot.leased.store(true, std::memory_order_release);
    auto work = std::make_unique<DX12PreparedWork>(pool, index);
    slot.submitted.store(0, std::memory_order_release);
    slot.frameRetirement.reset();
    if (!pool->currentFrame.load(std::memory_order_acquire)) {
        BeginPreparedSkinningFrame(pool);
    }
    slot.owner = owner;
    slot.pipeline = pso;
    slot.root = pipelines.GetComputeRootSignature();
    // コマンドアロケーター (命令を置くメモリ)・フェンス・コマンドリストを、まだ無ければ作る。
    auto* device = context.GetDevice();
    if (!slot.allocator && FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))) {
        return {};
    }
    if (!slot.fence && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.fence)))) {
        return {};
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandallocator-reset GPU completion precedes allocator reuse.
    // アロケーターを再利用するには、GPU がそれを使い終わっている必要がある。上のスロット選びで完了を確かめてある。
    if (FAILED(slot.allocator->Reset())) {
        return {};
    }
    if (slot.commands) {
        if (FAILED(slot.commands->Reset(slot.allocator.Get(), slot.pipeline.Get()))) {
            return {};
        }
    } else if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
        slot.pipeline.Get(), IID_PPV_ARGS(&slot.commands)))) {
        return {};
    }
    // 途中で失敗して抜けても、コマンドリストが Close されないまま残らないようにする見張り。
    struct RecordingGuard {
        ID3D12GraphicsCommandList* commands;  ///< 記録中のコマンドリスト。
        bool closed = false;  ///< コマンドリストを Close 済みか。
        ~RecordingGuard()
        {
            if (!closed) {
                commands->Close();
            }
        }
    } recording{slot.commands.Get()};
    // アップロードバッファが足りなければ大きいものを作り直す。
    if (slot.uploadCapacity < uploadBytes) {
        slot.upload.Reset();
        if (!CreateUpload(device, uploadBytes, slot.upload)) {
            return {};
        }
        slot.uploadCapacity = uploadBytes;
    }
    // ディスクリプターヒープ (ビューを置く表) も、依頼 1 件につき 3 つ (変形前の頂点の SRV、ボーンの SRV、出力の UAV) 要るので、足りなければ作り直す。シェーダーから見える (SHADER_VISIBLE) 指定が要る。
    if (slot.descriptorCapacity < requests.size() * 3u) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = static_cast<UINT>(requests.size() * 3u);
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        slot.descriptors.Reset();
        if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&slot.descriptors)))) {
            return {};
        }
        slot.descriptorCapacity = desc.NumDescriptors;
    }
    void* memory = nullptr;
    const D3D12_RANGE readRange{0, 0};
    // アップロードバッファを CPU から書けるようにする (Map)。読み取り範囲を空にして、CPU が読まないことを伝える。
    if (FAILED(slot.upload->Map(0, &readRange, &memory))) {
        return {};
    }
    auto* mapped = static_cast<uint8_t*>(memory);
    std::memcpy(mapped, matrices.data(), matrices.size_bytes());
    const uint32_t increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    // ヒープ内の entry 番目のディスクリプターの位置を求めるラムダ。
    const auto cpu = [&](size_t entry) { auto handle = slot.descriptors->GetCPUDescriptorHandleForHeapStart(); handle.ptr += entry * increment; return handle; };
    slot.outputs.resize((std::max)(slot.outputs.size(), requests.size()));
    slot.writes.clear();
    slot.writes.reserve(requests.size());
    ID3D12DescriptorHeap* heaps[] = {slot.descriptors.Get()};
    // コマンドリストに、このシェーダーが使うディスクリプターヒープとルートシグネチャを教える。
    slot.commands->SetDescriptorHeaps(1, heaps);
    slot.commands->SetComputeRootSignature(slot.root.Get());
    // 依頼を 1 件ずつ処理して、記録とアップロード用データの準備を進める。どれか 1 件でも失敗したら、全体を捨てる。
    bool valid = true;
    for (size_t i = 0; i < requests.size() && valid; ++i) {
        const auto& request = requests[i];
        auto& capturedSource = sources[requestSources[i]];
        const size_t sourceOffset = capturedSource.offset;
        const size_t sourceBytes = static_cast<size_t>(request.vertexCount) * sizeof(SkinnedVertex);
        // この元頂点をまだアップロードバッファへ写していなければ、元のバッファが今も同じ内容 (版) であることを確かめてから写す。
        if (!capturedSource.copied) {
            auto* source = static_cast<DX12Buffer*>(resources.Get(request.sourceVertices));
            if (callbackObserved || !owner->alive.load(std::memory_order_acquire) || !source || source->IsGpuWritable() || source->GetStride() != sizeof(SkinnedVertex) || source->GetDataSize() < sourceBytes || source->GetContentVersion() != request.sourceVersion) {
                valid = false;
                break;
            }
            // 以前に複製した同じ内容があればそれを使う。なければ複製枠を 1 つ選び (古いものから順に上書き)、元のバッファの内容を複製する。
            SourceSnapshot* captured = nullptr;
            for (auto& snapshot : slot.sourceSnapshots) {
                if (snapshot.source == request.sourceVertices && snapshot.resourceInstance == resources.GetInstanceId() && snapshot.resourceEpoch.IsCurrent(resources) && snapshot.contentVersion == request.sourceVersion && snapshot.vertexCount == request.vertexCount) {
                    captured = &snapshot;
                    break;
                }
            }
            if (!captured) {
                captured = &slot.sourceSnapshots[slot.nextSourceSnapshot];
                slot.nextSourceSnapshot = (slot.nextSourceSnapshot + 1u) % slot.sourceSnapshots.size();
                captured->source = {};
                if (captured->bytes.capacity() < sourceBytes) {
                    const size_t oldCapacity = captured->bytes.capacity();
                    const size_t retainedSlotBytes = slotSourceBytes - oldCapacity;
                    const size_t retainedPoolBytes = accountedBytes - oldCapacity;
                    if (sourceBytes > MAX_TICKET_BYTES - retainedSlotBytes || sourceBytes > MAX_BYTES - retainedPoolBytes) {
                        valid = false;
                        break;
                    }
                    // 旧容量を解放してから確保し、vector の実 capacity を公開前に両上限へ照合する。
                    // 容量の増減を、スロット単位とプール全体の両方の上限で確かめながら行う。
                    std::vector<uint8_t>().swap(captured->bytes);
                    slotSourceBytes = retainedSlotBytes;
                    accountedBytes = retainedPoolBytes;
                    std::vector<uint8_t> bytes(sourceBytes);
                    if (bytes.capacity() > MAX_TICKET_BYTES - slotSourceBytes || bytes.capacity() > MAX_BYTES - accountedBytes) {
                        valid = false;
                        break;
                    }
                    slotSourceBytes += bytes.capacity();
                    accountedBytes += bytes.capacity();
                    captured->bytes.swap(bytes);
                } else {
                    captured->bytes.resize(sourceBytes);
                }
                if (!source->CopyData(0, sourceBytes, captured->bytes.data()) || source->GetContentVersion() != request.sourceVersion || !owner->alive.load(std::memory_order_acquire)) {
                    valid = false;
                    break;
                }
                // 頂点が参照する最大のボーン番号を調べる。ボーン行列の数を超えていたら、範囲外を読むので依頼を断る。
                const auto* vertices = static_cast<const SkinnedVertex*>(static_cast<const void*>(captured->bytes.data()));
                uint32_t largestBone = 0;
                for (uint32_t vertex = 0; vertex < request.vertexCount; ++vertex) {
                    for (uint32_t bone : vertices[vertex].boneIndices) {
                        largestBone = (std::max)(largestBone, bone);
                    }
                }
                captured->resourceInstance = resources.GetInstanceId();
                captured->resourceEpoch = resources.Lifetime().CurrentEpoch();
                captured->contentVersion = request.sourceVersion;
                captured->vertexCount = request.vertexCount;
                captured->largestBone = largestBone;
                captured->source = request.sourceVertices;
            }
            // 完全一致 hit も native 版と owner を再検証し、UPLOAD は CPU 書込み先に限定する。
            /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12resource-map Simple Usage Models: avoid CPU reads from UPLOAD heaps.
            // 複製した頂点を、アップロードバッファの決めた位置へコピーする。
            std::memcpy(mapped + sourceOffset, captured->bytes.data(), sourceBytes);
            if (callbackObserved || !owner->alive.load(std::memory_order_acquire) || source->GetContentVersion() != request.sourceVersion) {
                valid = false;
                break;
            }
            capturedSource.largestBone = captured->largestBone;
            capturedSource.copied = true;
        }
        if (capturedSource.largestBone >= request.boneCount) {
            valid = false;
        }
        if (!valid) {
            break;
        }
        // 出力バッファを用意する。すでにあって大きさが足りれば使い回し、足りなければ解放して GPU が書き込める頂点バッファ (UAV 付き) を作り直す。
        auto& output = slot.outputs[i];
        auto* buffer = output.owner == owner ? static_cast<DX12Buffer*>(resources.Get(output.handle)) : nullptr;
        if (callbackObserved || !owner->alive.load(std::memory_order_acquire)) {
            valid = false;
            break;
        }
        const auto required = static_cast<uint32_t>(request.vertexCount * sizeof(Vertex));
        if (!buffer || !output.resource || buffer->GetResource() != output.resource.Get()
            || !output.version || output.bytes < required) {
            if (output.handle.IsValid() && buffer && buffer->GetResource() == output.resource.Get()) {
                resources.Release(output.handle);
            }
            if (callbackObserved || !owner->alive.load(std::memory_order_acquire)) {
                valid = false;
                break;
            }
            if (output.srv != INVALID_BINDLESS_INDEX) {
                context.GetDescriptors().FreeBindlessSlot(output.srv);
            }
            tracker.Remove(output.resource.Get());
            output = {};
            output.srv = INVALID_BINDLESS_INDEX;
            output.handle = resources.Buffers().CreateGpuWritableVertex(required, sizeof(Vertex));
            if (callbackObserved || !owner->alive.load(std::memory_order_acquire)) {
                valid = false;
                break;
            }
            buffer = static_cast<DX12Buffer*>(resources.Get(output.handle));
            if (!buffer || !buffer->IsGpuWritable()) {
                valid = false;
                break;
            }
            output.resource = buffer->GetResource();
            output.owner = owner;
            output.version = buffer->RetainPreparedWriteVersion();
            output.bytes = required;
            output.srv = context.GetDescriptors().AllocateBindlessSlot();
            if (output.srv == INVALID_BINDLESS_INDEX) {
                valid = false;
                break;
            }
            // 出力を描画シェーダーから読めるよう、4 バイト単位の Raw SRV を作って bindless の表の枠へ書き込む。
            D3D12_SHADER_RESOURCE_VIEW_DESC raw{};
            raw.Format = DXGI_FORMAT_R32_TYPELESS;
            raw.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            raw.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            raw.Buffer.NumElements = required / sizeof(uint32_t);
            raw.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            device->CreateShaderResourceView(output.resource.Get(), &raw, context.GetDescriptors().GetBindlessCpu(output.srv));
        }
        // 出力の内容の版 (書き込み前) を記録する。投入のときに、この版のままかを確かめる。
        const uint64_t previous = output.version->value.load(std::memory_order_acquire);
        if (previous == (std::numeric_limits<uint64_t>::max)()) {
            valid = false;
            break;
        }
        // 再利用した buffer は final-mainframe fence 完了済みで、ExecuteCommandLists 境界の buffer decay 後にある。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 State decay to COMMON.
        // 状態追跡へ COMMON の状態で登録し直す。前回の使用が終わっていれば、バッファは自動的に COMMON へ戻っている。
        tracker.Register(output.resource.Get(), D3D12_RESOURCE_STATE_COMMON);
        // コンピュートシェーダーが読む入力のビューを作る。変形前の頂点 (構造化 SRV)、ボーン行列 (構造化 SRV)、書き込み先の出力 (UAV)。1 依頼につき連続した 3 つの枠を使う。
        D3D12_SHADER_RESOURCE_VIEW_DESC sourceDesc{};
        sourceDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sourceDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sourceDesc.Buffer.NumElements = request.vertexCount;
        sourceDesc.Buffer.StructureByteStride = sizeof(SkinnedVertex);
        // 構造化 SRV の FirstElement は byte offset ではなく stride の倍数。
        sourceDesc.Buffer.FirstElement = sourceOffset / sizeof(SkinnedVertex);
        device->CreateShaderResourceView(slot.upload.Get(), &sourceDesc, cpu(i * 3));
        D3D12_SHADER_RESOURCE_VIEW_DESC bones{};
        bones.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        bones.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        bones.Buffer.NumElements = static_cast<UINT>(matrices.size());
        bones.Buffer.StructureByteStride = sizeof(math::Matrix4);
        device->CreateShaderResourceView(slot.upload.Get(), &bones, cpu(i * 3 + 1));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = request.vertexCount;
        uav.Buffer.StructureByteStride = sizeof(Vertex);
        device->CreateUnorderedAccessView(output.resource.Get(), nullptr, &uav, cpu(i * 3 + 2));
        // この依頼用の定数 (頂点数とボーンの開始位置) と、ビューの番号の表を、アップロードバッファへ書く。
        const auto constantOffset = constantsStart + i * 768u;
        std::memset(mapped + constantOffset, 0, 768u);
        const uint32_t constants[4] = {request.vertexCount, request.boneOffset, 0, 0};
        std::memcpy(mapped + constantOffset, constants, sizeof(constants));
        BindlessIndicesConstants indices;
        indices.Reset();
        indices.pixel[srv::SKIN_SRC_VERTICES] = static_cast<uint32_t>(i * 3);
        indices.pixel[srv::SKIN_BONES] = static_cast<uint32_t>(i * 3 + 1);
        indices.uav[uav::SKINNED_VERTICES] = static_cast<uint32_t>(i * 3 + 2);
        std::memcpy(mapped + constantOffset + 256u, &indices, sizeof(indices));
        const auto address = slot.upload->GetGPUVirtualAddress() + constantOffset;
        // ルートシグネチャの定数バッファ b0〜b13 には、使わなくても有効なアドレスを入れておく (空の領域を指させる)。スキニング用の b を上書きする。
        for (uint32_t cb = 0; cb < 14; ++cb) {
            slot.commands->SetComputeRootConstantBufferView(cb, address + 512u);
        }
        slot.commands->SetComputeRootConstantBufferView(cb::SKIN_COMPUTE, address);
        slot.commands->SetComputeRootConstantBufferView(kBindlessIndicesRootParam, address + 256u);
        // 出力バッファを、書き込み用の状態 (UNORDERED_ACCESS) へ切り替えてから、
        auto barrier = Transition(output.resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        slot.commands->ResourceBarrier(1, &barrier);
        // コンピュートシェーダーを実行する。1 グループが 64 スレッド (SkinningCompute.cs.hlsl の numthreads) で、頂点 1 つを 1 スレッドが変形するので、頂点数を 64 で割って切り上げた数のグループを起動する。
        slot.commands->Dispatch((request.vertexCount - 1u) / 64u + 1u, 1, 1);
        // 書き込みが終わったので COMMON へ戻す。次に読む側 (描画や加速構造の構築) が必要な状態へ切り替える。
        barrier = Transition(output.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        slot.commands->ResourceBarrier(1, &barrier);
        slot.writes.push_back({output.handle, previous, previous, false, request.vertexCount});
    }
    // アップロードバッファへの書き込みが終わったので Map を解除し、コマンドリストを閉じる (Close)。閉じたものだけが GPU へ送れる。
    slot.upload->Unmap(0, nullptr);
    const HRESULT closeResult = slot.commands->Close();
    recording.closed = true;
    if (callbackObserved || !valid || FAILED(closeResult) || !owner->alive.load(std::memory_order_acquire)) {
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
