/// @file    DX12ContextUpload.cpp
/// @brief   DirectX 12 のテクスチャ・バッファの GPU への転送 (コピーキューを含む) と転送完了の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Context.hpp"
#include "DX12ContextSupport.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Core/Profiler/FrameTimeline.hpp>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Platform/RuntimePackageValidation.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <vector>
#include <pix3.h>
#if defined(FBZZ_GPU_VALIDATION)
#include <d3d12sdklayers.h>
#endif

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @brief CPU 側の各ミップを検査し、矩形画像の端数を含めて D3D12 の段数・行幅に合わせる。
bool DescribeTextureMips(std::span<const DX12Context::TextureMip> mips, D3D12_RESOURCE_DESC& desc,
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

bool DX12Context::UploadTexture2D(const uint8_t* rgba, uint32_t width, uint32_t height,
                                  Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    const TextureMip mip{ rgba, width, height, static_cast<std::size_t>(width) * 4 };
    return UploadTexture2DMips(std::span<const TextureMip>(&mip, 1), texture);
}

bool DX12Context::UploadTexture2DMips(std::span<const TextureMip> mips,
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

bool DX12Context::UploadTextureSubresources(const D3D12_RESOURCE_DESC& description,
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
    if (WaitForSynchronousQueue()) {
        return true;
    }

    // 提出済みのコマンドが使う所有物は、対応するキューの後続フェンスまで返さない。
    if (!upload.onCopyQueue) {
        upload.fenceValue = m_nextFenceValue;
    }
    m_pendingUploads.push_back(std::move(upload));
    if (transition.list) {
        transition.fenceValue = m_nextFenceValue;
        m_pendingUploads.push_back(std::move(transition));
    }
    texture.Reset();
    return false;
}

bool DX12Context::SubmitTextureReadBarrier(const PendingUpload& copy, PendingUpload& transition)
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
    if (!CheckResult(m_commandQueue->Wait(m_copyFence.Get(), copy.fenceValue), "Wait (texture copy)")) {
        return false;
    }
    transition.destination = copy.destination;
    ID3D12CommandList* lists[] = {transition.list.Get()};
    m_commandQueue->ExecuteCommandLists(1, lists);
    return true;
}

void DX12Context::FlushCopyQueue()
{
    if (!m_copyQueue || !m_copyFence) {
        return;
    }
    const uint64_t value = m_nextCopyFenceValue++;
    if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), value), "Signal (copy flush)")) {
        (void)WaitForSubmittedFence(*m_copyFence.Get(), value);
    }
}

void DX12Context::RecordPostCopyBarriers()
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
        m_frameResources[m_frameIndex].push_back(std::move(pending->resource));
        ++pending;
    }
    m_pendingPostCopyBarriers.erase(m_pendingPostCopyBarriers.begin(), pending);
    if (!barriers.empty()) {
        m_commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }
}

bool DX12Context::SubmitPreferredTextureUpload(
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

bool DX12Context::UploadTexture2DMipsAsync(std::span<const TextureMip> mips,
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

bool DX12Context::SubmitTextureRegionUpload(Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator,
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list, Microsoft::WRL::ComPtr<ID3D12Resource> upload,
    Microsoft::WRL::ComPtr<ID3D12Resource> destination)
{
    if (!m_commandQueue || !m_fence || m_recordingPhase == RecordingPhase::FAILED) {
        return false;
    }

    // フレームが開かない間も、完了した転送を回収してから次の転送を投入する。
    const bool frameOpen = IsFrameOpen();
    if (!frameOpen) {
        CollectDeferredReleases();
    }
    ID3D12CommandList* lists[] = {list.Get()};
    m_commandQueue->ExecuteCommandLists(1, lists);
    const uint64_t retirementFence = RetainDirectTextureUpload({std::move(allocator), std::move(list),
        std::move(upload), std::move(destination)});
    return retirementFence != 0 && (!frameOpen || WaitForSynchronousQueue());
}

uint64_t DX12Context::RetainDirectTextureUpload(PendingUpload upload)
{
    // 記録中の描画が使う資源を早期に退役させないよう、フレーム内では末尾の Signal を共有する。
    upload.fenceValue = m_nextFenceValue;
    uint64_t retirementFence = upload.fenceValue;
    if (!IsFrameOpen()) {
        ++m_nextFenceValue;
        if (!CheckResult(m_commandQueue->Signal(m_fence.Get(), upload.fenceValue), "Signal (texture upload)")) {
            retirementFence = 0;
        }
    }

    // Signal に失敗しても、後続 Signal の通過かデバイス破棄まで投入済み資源を生かす。
    m_pendingUploads.push_back(std::move(upload));
    return retirementFence;
}

UploadStatus DX12Context::GetUploadStatus(uint64_t token) const
{
    if (token == 0) {
        return UploadStatus::COMPLETE;
    }
    const bool onCopyQueue = (token & kCopyQueueTokenBit) != 0;
    auto* fence = onCopyQueue ? m_copyFence.Get() : m_fence.Get();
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
    const bool needsFrameBarrier = onCopyQueue && IsFrameOpen() && !m_pendingPostCopyBarriers.empty()
        && m_pendingPostCopyBarriers.front().copyFenceValue <= value;
    return needsFrameBarrier ? UploadStatus::PENDING : UploadStatus::COMPLETE;
}

bool DX12Context::SubmitTextureUpload(
    const D3D12_RESOURCE_DESC& textureDesc, std::span<const D3D12_SUBRESOURCE_DATA> sources,
    Microsoft::WRL::ComPtr<ID3D12Resource>& texture, PendingUpload& outUpload, bool onCopyQueue)
{
    const size_t arraySize = textureDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : textureDesc.DepthOrArraySize;
    if (sources.empty() || sources.size() != arraySize * textureDesc.MipLevels || !m_device || !m_commandQueue) {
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
    if (!StageTextureSubresources(*m_device.Get(), textureDesc, sources, footprints, upload)) {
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
    (onCopyQueue ? m_copyQueue : m_commandQueue)->ExecuteCommandLists(1, lists);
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

bool DX12Context::CreateDefaultBuffer(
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
    m_commandQueue->ExecuteCommandLists(1, lists);
    Flush();
    return true;
}

bool DX12Context::StageBufferCopy(
    ID3D12Resource* destination, const void* data, size_t sizeBytes, size_t destinationOffset)
{
    if (!IsFrameOpen() || !destination || !data || sizeBytes == 0) {
        return false;
    }
    if (m_bufferCopyArena.TryStageCopy(*m_commandList.Get(), *destination, destinationOffset, data, sizeBytes)) {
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
    m_commandList->CopyBufferRegion(destination, destinationOffset, upload.Get(), 0, sizeBytes);
    // GPU 実行完了まで Upload リソースをフレームスロットに保持する。
    m_frameResources[m_frameIndex].push_back(std::move(upload));
    return true;
}

} // namespace fbzz::renderer
