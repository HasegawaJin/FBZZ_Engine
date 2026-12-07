/// @file    DX12UploadQueue.cpp
/// @brief   DirectX 12 のテクスチャ・バッファの GPU への転送 (コピーキューを含む) と転送完了の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12UploadQueue.hpp"
#include "DX12CheckResult.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cstring>
#include <vector>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @note 描画用定数の容量を圧迫しないよう、バッファ転送の常駐枠を分ける。
constexpr size_t UPLOAD_QUEUE_BUFFER_COPY_ARENA_BYTES_PER_FRAME = 4u * 1024u * 1024u;

/// @brief CPU 側の各ミップを検査し、矩形画像の端数を含めて D3D12 の段数・行幅に合わせる。
bool DescribeTextureMips(std::span<const DX12UploadQueue::TextureMip> mips, D3D12_RESOURCE_DESC& desc,
                         std::vector<D3D12_SUBRESOURCE_DATA>& sources)
{
    if (mips.empty() || mips.size() > D3D12_REQ_MIP_LEVELS) {
        return false;
    }
    uint32_t width = mips.front().width;
    uint32_t height = mips.front().height;
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        return false;
    }
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = static_cast<UINT16>(mips.size());
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;

    sources.reserve(mips.size());
    for (const auto& mip : mips) {
        if (!mip.rgba || mip.width != width || mip.height != height || mip.rowPitch < static_cast<size_t>(width) * 4
            || mip.rowPitch > static_cast<size_t>(INTPTR_MAX) / height) {
            return false;
        }
        sources.push_back({mip.rgba, static_cast<LONG_PTR>(mip.rowPitch), static_cast<LONG_PTR>(mip.rowPitch * height)});
        width = (std::max)(1u, width / 2);
        height = (std::max)(1u, height / 2);
    }
    return true;
}

void CopyTextureRows(uint8_t* base, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout, UINT rows,
                     size_t rowBytes, const D3D12_SUBRESOURCE_DATA& source)
{
    const auto* pixels = static_cast<const uint8_t*>(source.pData);
    const size_t destinationSlicePitch = static_cast<size_t>(layout.Footprint.RowPitch) * rows;
    for (UINT slice = 0; slice < layout.Footprint.Depth; ++slice) {
        auto* destination = base + layout.Offset + slice * destinationSlicePitch;
        const auto* sourceSlice = pixels + slice * source.SlicePitch;
        for (UINT row = 0; row < rows; ++row) {
            std::memcpy(destination + static_cast<size_t>(row) * layout.Footprint.RowPitch,
                        sourceSlice + row * source.RowPitch, rowBytes);
        }
    }
}

/// @brief 元画像の行幅を検査し、GPU がコピーできる配置に行・深度スライスを詰める。
bool StageTextureSubresources(ID3D12Device& device, const D3D12_RESOURCE_DESC& textureDesc,
    std::span<const D3D12_SUBRESOURCE_DATA> sources, std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT>& footprints,
    Microsoft::WRL::ComPtr<ID3D12Resource>& upload)
{
    const auto count = static_cast<UINT>(sources.size());
    footprints.resize(count);
    std::vector<UINT> rowCounts(count);
    std::vector<UINT64> rowSizes(count);
    UINT64 uploadSize = 0;
    device.GetCopyableFootprints(&textureDesc, 0, count, 0, footprints.data(), rowCounts.data(),
                                    rowSizes.data(), &uploadSize);
    if (uploadSize == 0 || uploadSize == UINT64_MAX) {
        return false;
    }
    for (UINT index = 0; index < count; ++index) {
        const auto& source = sources[index];
        if (!source.pData || source.RowPitch <= 0 || source.SlicePitch <= 0 || rowCounts[index] == 0) {
            return false;
        }
        // 最終行の末尾に余白は不要。除算で確認し、行数とピッチの積のオーバーフローも避ける。
        const auto rowPitch = static_cast<UINT64>(source.RowPitch);
        const auto slicePitch = static_cast<UINT64>(source.SlicePitch);
        const auto rowBytes = rowSizes[index];
        if (rowBytes > rowPitch || rowBytes > slicePitch || rowCounts[index] - 1 > (slicePitch - rowBytes) / rowPitch) {
            return false;
        }
    }

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC uploadDesc{};
    uploadDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    uploadDesc.Width = uploadSize;
    uploadDesc.Height = 1;
    uploadDesc.DepthOrArraySize = 1;
    uploadDesc.MipLevels = 1;
    uploadDesc.SampleDesc.Count = 1;
    uploadDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device.CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    for (UINT index = 0; index < count; ++index) {
        CopyTextureRows(static_cast<uint8_t*>(mapped), footprints[index], rowCounts[index],
                        static_cast<size_t>(rowSizes[index]), sources[index]);
    }
    upload->Unmap(0, nullptr);
    return true;
}

D3D12_RESOURCE_BARRIER TextureReadBarrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    return barrier;
}

} // namespace

bool DX12UploadQueue::Initialize(ID3D12Device* device, DX12FrameSync& frameSync)
{
    m_device = device;
    m_frameSync = &frameSync;

    // 非同期テクスチャ転送の専用コピーキュー。作れなくても起動は止めず、描画キューでの転送へ倒す。
    // `FBZZ_COPY_QUEUE=0` で使わない構成を試せる (検証レイヤーでの切り分け用)。
    D3D12_COMMAND_QUEUE_DESC copyDesc{};
    copyDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    if (SUCCEEDED(m_device->CreateCommandQueue(&copyDesc, IID_PPV_ARGS(&m_copyQueue)))
        && SUCCEEDED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_copyFence)))) {
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"FBZZ_COPY_QUEUE", value, 8) > 0 && value[0] == L'0') {
            m_useCopyQueue = false;
        }
        FBZZ_LOG_INFO("DX12Context: コピーキュー %s", m_useCopyQueue ? "有効" : "無効 (FBZZ_COPY_QUEUE=0)");
    } else {
        m_copyQueue.Reset();
        m_copyFence.Reset();
        FBZZ_LOG_WARN("DX12Context: コピーキューを作れません。テクスチャ転送は描画キューで行います");
    }

    // 確保できないときは転送ごとの Upload Heap で継続する。
    // バッファー転送は固定予算を保ち、超過分は従来どおりフェンス付きの一時転送へ回す。
    (void)m_bufferCopyArena.Initialize(m_device, UPLOAD_QUEUE_BUFFER_COPY_ARENA_BYTES_PER_FRAME,
        UPLOAD_QUEUE_BUFFER_COPY_ARENA_BYTES_PER_FRAME);
    return true;
}

void DX12UploadQueue::Shutdown()
{
    FlushCopyQueue();
    m_pendingPostCopyBarriers.clear();
    m_copyFence.Reset();
    m_copyQueue.Reset();
    for (auto& uploads : m_frameResources) {
        uploads.clear();
    }
    m_bufferCopyArena.Shutdown();
    m_pendingUploads.clear();
    m_frameSync = nullptr;
    m_device = nullptr;
}

void DX12UploadQueue::BeginFrame(uint32_t frameIndex)
{
    m_frameResources[frameIndex].clear();
    m_bufferCopyArena.BeginFrame(frameIndex);
    RecordPostCopyBarriers();
}

void DX12UploadQueue::CollectCompletedUploads()
{
    const uint64_t completed = m_frameSync->GetCompletedFenceValue();
    const uint64_t copyCompleted = m_copyFence ? m_copyFence->GetCompletedValue() : 0;
    const auto firstUploading = std::remove_if(
        m_pendingUploads.begin(), m_pendingUploads.end(),
        [completed, copyCompleted](const PendingUpload& entry) {
            const uint64_t reached = entry.onCopyQueue ? copyCompleted : completed;
            return ClassifyFenceValue(reached, entry.fenceValue) == UploadStatus::COMPLETE;
        });
    m_pendingUploads.erase(firstUploading, m_pendingUploads.end());
}

bool DX12UploadQueue::UploadTexture2D(const uint8_t* rgba, uint32_t width, uint32_t height,
                                  Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    const TextureMip mip{ rgba, width, height, static_cast<std::size_t>(width) * 4 };
    return UploadTexture2DMips(std::span<const TextureMip>(&mip, 1), texture);
}

bool DX12UploadQueue::UploadTexture2DMips(std::span<const TextureMip> mips,
                                      Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (!DescribeTextureMips(mips, description, sources)) {
        texture.Reset();
        return false;
    }
    return UploadTextureSubresources(description, sources, texture);
}

bool DX12UploadQueue::UploadTextureSubresources(const D3D12_RESOURCE_DESC& description,
    std::span<const D3D12_SUBRESOURCE_DATA> sources, Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    PendingUpload upload;
    if (!SubmitPreferredTextureUpload(description, sources, texture, upload)) {
        return false;
    }

    // 描画中の登録でも、呼び出し元が直後の Draw で読める状態まで進める。
    PendingUpload transition;
    if (upload.onCopyQueue && !SubmitTextureReadBarrier(upload, transition)) {
        m_pendingUploads.push_back(std::move(upload));
        texture.Reset();
        return false;
    }
    if (m_frameSync->WaitForSynchronousQueue()) {
        return true;
    }

    // 提出済みのコマンドが使う所有物は、対応するキューの後続フェンスまで返さない。
    if (!upload.onCopyQueue) {
        upload.fenceValue = m_frameSync->GetPendingFenceValue();
    }
    m_pendingUploads.push_back(std::move(upload));
    if (transition.list) {
        transition.fenceValue = m_frameSync->GetPendingFenceValue();
        m_pendingUploads.push_back(std::move(transition));
    }
    texture.Reset();
    return false;
}

bool DX12UploadQueue::SubmitTextureReadBarrier(const PendingUpload& copy, PendingUpload& transition)
{
    if (!CheckResult(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(&transition.allocator)), "CreateCommandAllocator (texture transition)")) {
        return false;
    }
    if (!CheckResult(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, transition.allocator.Get(),
            nullptr, IID_PPV_ARGS(&transition.list)), "CreateCommandList (texture transition)")) {
        return false;
    }
    const auto barrier = TextureReadBarrier(copy.destination.Get(), D3D12_RESOURCE_STATE_COMMON);
    transition.list->ResourceBarrier(1, &barrier);
    if (!CheckResult(transition.list->Close(), "Close (texture transition)")) {
        return false;
    }

    // COPY の完了と DIRECT の遷移を GPU 上で順序付ける。CPU は最後の描画側フェンスだけを待つ。
    if (!CheckResult(m_frameSync->GetCommandQueue()->Wait(m_copyFence.Get(), copy.fenceValue), "Wait (texture copy)")) {
        return false;
    }
    transition.destination = copy.destination;
    ID3D12CommandList* lists[] = {transition.list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    return true;
}

void DX12UploadQueue::FlushCopyQueue()
{
    if (!m_copyQueue || !m_copyFence) {
        return;
    }
    const uint64_t value = m_nextCopyFenceValue++;
    if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), value), "Signal (copy flush)")) {
        (void)WaitForSubmittedFence(*m_copyFence.Get(), value);
    }
}

void DX12UploadQueue::RecordPostCopyBarriers()
{
    if (m_pendingPostCopyBarriers.empty()) {
        return;
    }
    const uint64_t completed = m_copyFence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        return;
    }

    // COPY の Signal 順に登録しているため、完了した先頭部分だけを取り出す。
    // 生ポインターを記録する前に所有権をこのフレームへ移し、描画完了まで保持する。
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    auto pending = m_pendingPostCopyBarriers.begin();
    while (pending != m_pendingPostCopyBarriers.end() && pending->copyFenceValue <= completed) {
        barriers.push_back(TextureReadBarrier(pending->resource.Get(), D3D12_RESOURCE_STATE_COMMON));
        m_frameResources[m_frameSync->GetFrameIndex()].push_back(std::move(pending->resource));
        ++pending;
    }
    m_pendingPostCopyBarriers.erase(m_pendingPostCopyBarriers.begin(), pending);
    if (!barriers.empty()) {
        m_frameSync->GetCommandList()->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }
}

bool DX12UploadQueue::SubmitPreferredTextureUpload(
    const D3D12_RESOURCE_DESC& textureDesc, std::span<const D3D12_SUBRESOURCE_DATA> sources,
    Microsoft::WRL::ComPtr<ID3D12Resource>& texture, PendingUpload& upload)
{
    texture.Reset();
    if (UsesCopyQueue() && SubmitTextureUpload(textureDesc, sources, texture, upload, true)) {
        upload.fenceValue = m_nextCopyFenceValue++;
        if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), upload.fenceValue), "Signal (texture copy)")) {
            return true;
        }
        // コピーはすでに投入済み。同じキューの後続 Signal かデバイス破棄まで資源を保持する。
        m_pendingUploads.push_back(std::move(upload));
        texture.Reset();
        return false;
    }
    texture.Reset();
    if (SubmitTextureUpload(textureDesc, sources, texture, upload, false)) {
        return true;
    }
    texture.Reset();
    return false;
}

bool DX12UploadQueue::UploadTexture2DMipsAsync(std::span<const TextureMip> mips,
                                           Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
                                           uint64_t& outFenceValue)
{
    outFenceValue = 0;
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (!DescribeTextureMips(mips, description, sources)) {
        texture.Reset();
        return false;
    }
    PendingUpload upload;
    if (!SubmitPreferredTextureUpload(description, sources, texture, upload)) {
        return false;
    }

    if (upload.onCopyQueue) {
        m_pendingPostCopyBarriers.push_back({texture, upload.fenceValue});
        outFenceValue = upload.fenceValue | kCopyQueueTokenBit;
        m_pendingUploads.push_back(std::move(upload));
        return true;
    }

    outFenceValue = RetainDirectTextureUpload(std::move(upload));
    if (outFenceValue == 0) {
        texture.Reset();
        return false;
    }
    return true;
}

bool DX12UploadQueue::SubmitTextureRegionUpload(Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator,
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list, Microsoft::WRL::ComPtr<ID3D12Resource> upload,
    Microsoft::WRL::ComPtr<ID3D12Resource> destination)
{
    if (!m_frameSync->GetCommandQueue() || !m_frameSync->GetFrameRetirementFence() || m_frameSync->IsFailed()) {
        return false;
    }

    // フレームが開かない間も、完了した転送を回収してから次の転送を投入する。
    const bool frameOpen = m_frameSync->IsFrameOpen();
    if (!frameOpen) {
        m_frameSync->CollectDeferredReleases();
        CollectCompletedUploads();
    }
    ID3D12CommandList* lists[] = {list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    const uint64_t retirementFence = RetainDirectTextureUpload({std::move(allocator), std::move(list),
        std::move(upload), std::move(destination)});
    return retirementFence != 0 && (!frameOpen || m_frameSync->WaitForSynchronousQueue());
}

uint64_t DX12UploadQueue::RetainDirectTextureUpload(PendingUpload upload)
{
    // 記録中の描画が使う資源を早期に退役させないよう、フレーム内では末尾の Signal を共有する。
    upload.fenceValue = m_frameSync->GetPendingFenceValue();
    uint64_t retirementFence = upload.fenceValue;
    if (!m_frameSync->IsFrameOpen()) {
        uint64_t signaledValue = 0;
        if (!m_frameSync->SignalNextFence(signaledValue, "Signal (texture upload)")) {
            retirementFence = 0;
        }
    }

    // Signal に失敗しても、後続 Signal の通過かデバイス破棄まで投入済み資源を生かす。
    m_pendingUploads.push_back(std::move(upload));
    return retirementFence;
}

UploadStatus DX12UploadQueue::GetUploadStatus(uint64_t token) const
{
    if (token == 0) {
        return UploadStatus::COMPLETE;
    }
    const bool onCopyQueue = (token & kCopyQueueTokenBit) != 0;
    auto* fence = onCopyQueue ? m_copyFence.Get() : m_frameSync->GetFrameRetirementFence();
    if (!fence) {
        return UploadStatus::FAILED;
    }
    const uint64_t value = token & ~kCopyQueueTokenBit;
    const auto status = ClassifyFenceValue(fence->GetCompletedValue(), value);
    if (status != UploadStatus::COMPLETE) {
        return status;
    }

    // フレーム途中でコピーが終わっても、そのフレームの先頭にはまだ読み取り遷移がない。
    // フレーム外での公開は、次の BeginFrame が最初の Draw より前に遷移を記録する。
    const bool needsFrameBarrier = onCopyQueue && m_frameSync->IsFrameOpen() && !m_pendingPostCopyBarriers.empty()
        && m_pendingPostCopyBarriers.front().copyFenceValue <= value;
    return needsFrameBarrier ? UploadStatus::PENDING : UploadStatus::COMPLETE;
}

bool DX12UploadQueue::SubmitTextureUpload(
    const D3D12_RESOURCE_DESC& textureDesc, std::span<const D3D12_SUBRESOURCE_DATA> sources,
    Microsoft::WRL::ComPtr<ID3D12Resource>& texture, PendingUpload& outUpload, bool onCopyQueue)
{
    const size_t arraySize = textureDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : textureDesc.DepthOrArraySize;
    if (sources.empty() || sources.size() != arraySize * textureDesc.MipLevels || !m_device || !m_frameSync->GetCommandQueue()) {
        return false;
    }
    if (onCopyQueue && !m_copyQueue) {
        return false;
    }
    // コピーキューで使う資源は COMMON から暗黙に COPY_DEST へ昇格させ、実行後は COMMON へ戻る (decay)。
    // 遷移の命令はコピーキューに記録できないので、PIXEL_SHADER_RESOURCE への遷移は描画側で行う。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 «Implicit state transitions»
    const D3D12_COMMAND_LIST_TYPE listType = onCopyQueue ? D3D12_COMMAND_LIST_TYPE_COPY : D3D12_COMMAND_LIST_TYPE_DIRECT;
    const D3D12_RESOURCE_STATES initialState = onCopyQueue ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST;
    const UINT count = static_cast<UINT>(sources.size());
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc,
            initialState, nullptr, IID_PPV_ARGS(&texture)))) {
        return false;
    }

    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (!StageTextureSubresources(*m_device, textureDesc, sources, footprints, upload)) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(m_device->CreateCommandAllocator(listType, IID_PPV_ARGS(&allocator)))
        || FAILED(m_device->CreateCommandList(0, listType, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))) {
        return false;
    }
    for (UINT level = 0; level < count; ++level) {
        D3D12_TEXTURE_COPY_LOCATION destinationLocation{};
        destinationLocation.pResource = texture.Get();
        destinationLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destinationLocation.SubresourceIndex = level;
        D3D12_TEXTURE_COPY_LOCATION sourceLocation{};
        sourceLocation.pResource = upload.Get();
        sourceLocation.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sourceLocation.PlacedFootprint = footprints[level];
        list->CopyTextureRegion(&destinationLocation, 0, 0, 0, &sourceLocation, nullptr);
    }
    if (!onCopyQueue) {
        const auto barrier = TextureReadBarrier(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(1, &barrier);
    }
    if (FAILED(list->Close())) {
        return false;
    }
    ID3D12CommandList* lists[] = {list.Get()};
    (onCopyQueue ? m_copyQueue.Get() : m_frameSync->GetCommandQueue())->ExecuteCommandLists(1, lists);
    // アロケーター・upload バッファ・転送先は GPU が読み書きし終えるまで生かす。呼び出し側がフェンスを決める。
    // 転送先まで持つのは、転送中に候補が捨てられても (DeferRelease は描画キューのフェンスしか見ない)
    // コピーキューが書き終えるまで実体を消さないため。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    outUpload.allocator = std::move(allocator);
    outUpload.list = std::move(list);
    outUpload.upload = std::move(upload);
    outUpload.destination = texture;
    outUpload.onCopyQueue = onCopyQueue;
    return true;
}

bool DX12UploadQueue::CreateDefaultBuffer(
    const void* data, size_t sizeBytes, Microsoft::WRL::ComPtr<ID3D12Resource>& buffer)
{
    if (sizeBytes == 0) {
        return false;
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = sizeBytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    // Buffer は COMMON で生成し、最初の CopyBufferRegion で COPY_DEST へ暗黙昇格する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 Common state promotion
    if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffer)))) {
        return false;
    }
    if (!data) {
        return true;
    }
    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    std::memcpy(mapped, data, sizeBytes);
    upload->Unmap(0, nullptr);
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&list)))) {
        return false;
    }
    list->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, sizeBytes);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = buffer.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    list->ResourceBarrier(1, &barrier);
    if (FAILED(list->Close())) {
        return false;
    }
    ID3D12CommandList* lists[] = {list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    m_frameSync->Flush();
    return true;
}

bool DX12UploadQueue::StageBufferCopy(
    ID3D12Resource* destination, const void* data, size_t sizeBytes, size_t destinationOffset)
{
    if (!m_frameSync->IsFrameOpen() || !destination || !data || sizeBytes == 0) {
        return false;
    }
    if (m_bufferCopyArena.TryStageCopy(*m_frameSync->GetCommandList(), *destination, destinationOffset, data, sizeBytes)) {
        return true;
    }

    // 専用の転送領域へ切り替える場合も、同じバッファ範囲にだけコピーする。
    const auto destinationDesc = destination->GetDesc();
    if (destinationDesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || destinationOffset > destinationDesc.Width) {
        return false;
    }
    if (sizeBytes > destinationDesc.Width - destinationOffset) {
        return false;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = sizeBytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    std::memcpy(mapped, data, sizeBytes);
    upload->Unmap(0, nullptr);
    m_frameSync->GetCommandList()->CopyBufferRegion(destination, destinationOffset, upload.Get(), 0, sizeBytes);
    // GPU 実行完了まで Upload リソースをフレームスロットに保持する。
    m_frameResources[m_frameSync->GetFrameIndex()].push_back(std::move(upload));
    return true;
}

} // namespace fbzz::renderer
