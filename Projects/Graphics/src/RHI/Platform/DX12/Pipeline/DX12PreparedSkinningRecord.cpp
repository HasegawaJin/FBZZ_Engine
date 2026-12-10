/// @file    DX12PreparedSkinningRecord.cpp
/// @brief   スキニングの依頼を、アップロードバッファの配置計画・出力の確保・コマンドリストへの記録まで進める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "DX12PreparedSkinning.hpp"
#include "DX12PreparedSkinningInternal.hpp"
#include "../DX12ResourceDescs.hpp"
#include "../Resources/DX12Buffer.hpp"
#include "../DX12Context.hpp"
#include "DX12PsoCache.hpp"
#include "DX12Shader.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/ExternalCallbackBoundary.hpp>
#include <array>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <utility>

namespace fbzz::renderer {

using dx12_skinning_detail::MAX_BYTES;
using dx12_skinning_detail::MAX_SLOTS;
using dx12_skinning_detail::MAX_TICKET_BYTES;
using dx12_skinning_detail::OutputLease;
using dx12_skinning_detail::PreparedSlot;
using dx12_skinning_detail::SourceSnapshot;

namespace {
using Microsoft::WRL::ComPtr;
// 256 バイトの倍数へ切り上げる。定数バッファは 256 バイト境界に置く決まりのため。
size_t Align256(size_t bytes) { return (bytes + 255u) & ~size_t{255}; }

// CPU から書き込める Upload ヒープのバッファを作る。ボーン行列・変形前の頂点・定数をここへ置き、コンピュートシェーダーが読む。
bool CreateUpload(ID3D12Device* device, size_t bytes, ComPtr<ID3D12Resource>& resource)
{
    D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC desc = MakeBufferResourceDesc(bytes);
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
    if (!pool || !pool->alive.load(std::memory_order_acquire) || !context.GetFeatures().SupportsBindless()) {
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
    auto work = dx12_skinning_detail::CreatePreparedWork(pool, index);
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
