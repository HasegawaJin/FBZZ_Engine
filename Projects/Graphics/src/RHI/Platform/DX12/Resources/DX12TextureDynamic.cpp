/// @file    DX12TextureDynamic.cpp
/// @brief   DX12Texture の動的テクスチャ (CPU から矩形単位で書き換える) の作成と、矩形のアップロード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Texture.hpp"
#include "../DX12ObjectNaming.hpp"
#include "../DX12ResourceDescs.hpp"
#include <Graphics/RHI/IRenderer.hpp>

#include "../DX12Context.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include "../../../Resources/Buffers/BufferStateReadScope.hpp"
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

// CPU から一部分ずつ書き足せるテクスチャを作る (フォントのグリフを溜めるアトラスなど)。R8 (1 チャンネル) か RGBA8 を選べる。
bool DX12Texture::InitDynamic(DX12Context* context, DX12StateTracker* tracker,
                              uint32_t width, uint32_t height, DynamicTextureFormat format)
{
    if (!context || width == 0 || height == 0) {
        return false;
    }
    ID3D12Device* device = context->GetDevice();
    if (!device) {
        return false;
    }

    m_context        = context;
    m_isDynamic      = true;
    // 1 画素のバイト数と形式を、R8 なら 1 バイト、それ以外は RGBA8 の 4 バイトにする。アトラスは多数の文字を持つので、1 チャンネルなら使うメモリが 4 分の 1 で済む。
    m_bytesPerPixel  = (format == DynamicTextureFormat::R8) ? 1u : 4u;
    m_format         = (format == DynamicTextureFormat::R8)
        ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;

    // GPU 専用メモリに置く。更新は後で転送コマンドで行う。
    D3D12_HEAP_PROPERTIES defaultHeap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = width;
    desc.Height           = height;
    desc.DepthOrArraySize = 1;
    // 動的アトラスはミップを持たない
    desc.MipLevels        = 1;
    desc.Format           = m_format;
    desc.SampleDesc.Count = 1;
    // テクスチャのメモリ配置は GPU に任せる (UNKNOWN)。2D テクスチャの標準的な指定。
    desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    // 作成直後の状態を COPY_DEST (コピーの書き込み先) にしておくと、すぐ転送できる。
    if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_resource)))) {
        FBZZ_LOG_ERROR("DX12Texture::InitDynamic: failed to create the resource (%ux%u)", width, height);
        return false;
    }

    m_width  = width;
    m_height = height;

    RegisterState(tracker, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!CreateSrv(context, m_format)) {
        return false;
    }
    m_contentVersion = 1;
    // 描画スレッドの外では、まだ登録していない実体への命令を積めない。登録した窓口が、後で ClearDynamicContents を呼ぶ。
    const IRenderer* const executor = context->GetCpuExecutor();
    const bool clearsLater = executor && !executor->IsRenderThread();
    return clearsLater || ClearDynamicContents();
}

/// @brief 作ったばかりの動的テクスチャの中身を 0 にする。
/// @note DEFAULT ヒープの中身は未定義で、まだ焼いていない領域のゴミが、フォントアトラスでは「字の周りの謎の模様」として見える。
bool DX12Texture::ClearDynamicContents()
{
    if (!m_isDynamic || std::exchange(m_isCleared, true)) {
        return m_isDynamic;
    }
    IRenderer* const executor = m_context->GetCpuExecutor();
    if (!executor || executor->IsRenderThread()) {
        return ClearOnRenderThread();
    }
    const buffer_state_detail::BufferStatePreservingTransferScope preserving(*executor);
    return executor->RecordResourceUpdate([this] {
        if (!ClearOnRenderThread()) {
            FBZZ_LOG_ERROR("DX12Texture::ClearDynamicContents: failed to clear %ux%u", m_width, m_height);
        }
    });
}

/// @brief 描画スレッドで全面へ 0 を送り、コピー先だった状態を、シェーダーが読む状態へ移す。
bool DX12Texture::ClearOnRenderThread()
{
    const uint32_t rowPitch = m_width * m_bytesPerPixel;
    const std::vector<uint8_t> zeros(static_cast<size_t>(rowPitch) * m_height, 0u);
    return UploadRegionInternal({0, 0, m_width, m_height}, zeros.data(), rowPitch, D3D12_RESOURCE_STATE_COPY_DEST);
}

/// @brief 動的テクスチャの一部分 (x, y から width x height) を新しい画素で書き換える。
/// @note D3D12 のコマンド記録は 1 スレッドで行うので、描画スレッド以外から呼ばれたときは命令列へ積む。
bool DX12Texture::UpdateRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                               const void* pixels, uint32_t srcRowPitch)
{
    if (!m_isDynamic || !m_resource || !m_context || !pixels) {
        return false;
    }
    if (width == 0 || height == 0) {
        return true;
    }

    // 矩形がテクスチャからはみ出すと、GPU のコピーが不正になるので弾く。
    if (x + width > m_width || y + height > m_height) {
        FBZZ_LOG_ERROR("DX12Texture::UpdateRegion: region (%u,%u,%u,%u) exceeds texture %ux%u",
                       x, y, width, height, m_width, m_height);
        return false;
    }

    const DX12TextureRegion region{x, y, width, height};
    IRenderer* const executor = m_context->GetCpuExecutor();
    const bool accepted = executor && !executor->IsRenderThread()
        ? QueueRegionUpload(*executor, region, pixels, srcRowPitch)
        : UploadRegionOnRenderThread(region, pixels, srcRowPitch);
    if (!accepted) {
        return false;
    }
    ++m_contentVersion;
    return true;
}

/// @brief 矩形の画素を写して、描画スレッドの命令列へ転送を積む。
/// @note 前のフレームの描画が終わるのを待たないので、毎フレーム書き換える画像でも CPU が止まらない。
bool DX12Texture::QueueRegionUpload(IRenderer& executor, const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch)
{
    // 呼び出し元は戻った後に画素を書き換えられる。矩形ぶんだけを詰めて写す。
    const size_t rowBytes = static_cast<size_t>(region.width) * m_bytesPerPixel;
    std::vector<uint8_t> owned;
    owned.reserve(rowBytes * region.height);
    for (uint32_t row = 0; row < region.height; ++row) {
        const auto* const source = static_cast<const uint8_t*>(pixels) + static_cast<size_t>(row) * srcRowPitch;
        owned.insert(owned.end(), source, source + rowBytes);
    }

    // テクスチャの解放は、積んだ命令を流し切ってから描画スレッドで行われる (ResourceRegistry::ReleaseOnRenderThread)。this は転送が済むまで残る。
    const buffer_state_detail::BufferStatePreservingTransferScope preserving(executor);
    return executor.RecordResourceUpdate([this, region, rowBytes, owned = std::move(owned)] {
        if (!UploadRegionOnRenderThread(region, owned.data(), static_cast<uint32_t>(rowBytes))) {
            FBZZ_LOG_ERROR("DX12Texture::UpdateRegion: failed to upload region (%u,%u,%u,%u)",
                           region.x, region.y, region.width, region.height);
        }
    });
}

/// @brief 描画スレッドで、矩形の画素を GPU へ送る。
bool DX12Texture::UploadRegionOnRenderThread(const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch)
{
    // 前のパスがコンピュートで読んだ場合も、実際に記録した状態から転送へ移行する。
    // 転送の前後で状態を切り替えるため、現在の状態を調べる。
    auto currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (m_tracker && !m_context->GetFrameSync().IsFrameOpen()) {
        (void)m_tracker->ReadState(m_resource.Get(), currentState);
    }
    return UploadRegionInternal(region, pixels, srcRowPitch, currentState);
}

// 画素データを一時の Upload バッファへ詰め、GPU でテクスチャの一部へコピーする。
// フレームの記録中なら同じコマンドリストへ、そうでなければ専用のコマンドリストを作って送る。
bool DX12Texture::UploadRegionInternal(const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch,
                                       D3D12_RESOURCE_STATES currentState)
{
    // 転送元の Upload バッファを作り、画素を詰める。
    DX12TextureRegionUpload regionUpload;
    if (!CreateRegionUpload(region, pixels, srcRowPitch, regionUpload)) {
        return false;
    }

    // 描画中の更新は同じリストへ記録し、前後の描画がそれぞれの時点の画素を読むようにする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/uploading-resources Upload storage must outlive GPU consumption.
    if (m_context->GetFrameSync().IsFrameOpen() && !m_context->GetFrameSync().IsComputeListOpen() && m_tracker) {
        return RecordRegionCopyInFrame(region, regionUpload);
    }
    return SubmitRegionCopyStandalone(region, regionUpload, currentState);
}

/// 矩形ぶんの Upload バッファ (CPU が書ける転送元) を作り、画素を D3D12 の行の間隔へ詰め替えて書き込む。
bool DX12Texture::CreateRegionUpload(const DX12TextureRegion& region, const void* pixels, uint32_t srcRowPitch,
                                     DX12TextureRegionUpload& result)
{
    const uint32_t width = region.width;
    const uint32_t height = region.height;
    ID3D12Device* device = m_context->GetDevice();
    if (!device) {
        return false;
    }

    // 更新矩形ぶんだけのフットプリントを作る。アトラス全面ではなく矩形だけをアップロード
    // バッファに詰めることで、2048x2048 のアトラスでもグリフ 1 個の追記が数 KB の転送で済む。
    // 更新する矩形と同じ大きさのテクスチャを仮に記述し、GetCopyableFootprints でコピー用のメモリ配置 (行の幅の揃えなど) を求める。
    D3D12_RESOURCE_DESC regionDesc{};
    regionDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    regionDesc.Width            = width;
    regionDesc.Height           = height;
    regionDesc.DepthOrArraySize = 1;
    regionDesc.MipLevels        = 1;
    regionDesc.Format           = m_format;
    regionDesc.SampleDesc.Count = 1;
    regionDesc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = result.footprint;
    UINT   rowCount   = 0;
    UINT64 rowSize    = 0;
    UINT64 uploadSize = 0;
    // テクスチャの 1 行は D3D12 の決まりで 256 バイト境界に揃える必要がある。そのため、行間の隙間を含めた配置と必要な総バイト数を GPU ドライバーへ問い合わせる。
    // @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-getcopyablefootprints GetCopyableFootprints
    device->GetCopyableFootprints(&regionDesc, 0, 1, 0, &footprint, &rowCount, &rowSize, &uploadSize);

    // CPU が書き込める Upload ヒープに、転送元のバッファを作る。
    D3D12_HEAP_PROPERTIES uploadHeap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC uploadDesc = MakeBufferResourceDesc(uploadSize);

    Microsoft::WRL::ComPtr<ID3D12Resource>& upload = result.upload;
    if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    SetObjectName(upload.Get(), "Texture Region Upload");

    void* mapped = nullptr;
    // バッファを CPU から書けるようにする (Map)。
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    {
        // 1 行ずつ、元の行の間隔 (srcRowPitch) から、D3D12 の行の間隔 (footprint.Footprint.RowPitch) へ詰め替える。
        auto* destination = static_cast<uint8_t*>(mapped) + footprint.Offset;
        const auto* source = static_cast<const uint8_t*>(pixels);
        const size_t copyBytes = static_cast<size_t>(width) * m_bytesPerPixel;
        for (UINT row = 0; row < rowCount; ++row) {
            std::memcpy(destination + static_cast<size_t>(row) * footprint.Footprint.RowPitch,
                        source + static_cast<size_t>(row) * srcRowPitch,
                        copyBytes);
        }
    }
    // 書き込みが終わったので、Map を解除する。
    upload->Unmap(0, nullptr);
    return true;
}

/// フレーム記録中のコマンドリストへ、矩形のコピーを記録する。
bool DX12Texture::RecordRegionCopyInFrame(const DX12TextureRegion& region, DX12TextureRegionUpload& regionUpload)
{
    const uint32_t x = region.x;
    const uint32_t y = region.y;
    const auto& footprint = regionUpload.footprint;
    auto& upload = regionUpload.upload;
    // フレーム記録中のコマンドリストを使う場合: 状態を COPY_DEST へ → 矩形をコピー → 読み取り状態へ戻す、の順に記録する。
    auto* commands = m_context->GetFrameSync().GetCommandList();
    if (!commands) {
        return false;
    }
    m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = m_resource.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = upload.Get();
    source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    source.PlacedFootprint = footprint;
    // Upload バッファの内容を、テクスチャの (x, y) の位置へコピーする命令。
    commands->CopyTextureRegion(&destination, x, y, 0, &source, nullptr);
    m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
        | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // Upload バッファは GPU のコピーが終わるまで残す必要があるので、フェンスが追いついてから解放する予約をする。
    m_context->GetFrameSync().DeferRelease(upload);
    return true;
}

/// この転送専用のコマンドアロケーターとコマンドリストを作り、矩形のコピーを描画キューへ送る。
bool DX12Texture::SubmitRegionCopyStandalone(const DX12TextureRegion& region, DX12TextureRegionUpload& regionUpload,
                                             D3D12_RESOURCE_STATES currentState)
{
    const uint32_t x = region.x;
    const uint32_t y = region.y;
    const auto& footprint = regionUpload.footprint;
    auto& upload = regionUpload.upload;
    ID3D12Device* device = m_context->GetDevice();
    // この転送専用のコマンドアロケーター (命令を置くメモリ) とコマンドリストを作る。
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
                                            nullptr, IID_PPV_ARGS(&list)))) {
        return false;
    }
    SetObjectName(allocator.Get(), "Texture Region Copy Allocator");
    SetObjectName(list.Get(), "Texture Region Copy List");

    // すでに COPY_DEST でなければ、バリアでコピー先の状態へ切り替える。
    const bool needsTransition = (currentState != D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource   = m_resource.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    if (needsTransition) {
        barrier.Transition.StateBefore = currentState;
        barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        list->ResourceBarrier(1, &barrier);
    }

    // コピー元 (Upload バッファの配置) とコピー先 (テクスチャ) を記述して、コピー命令を記録する。
    D3D12_TEXTURE_COPY_LOCATION destinationLocation{};
    destinationLocation.pResource        = m_resource.Get();
    destinationLocation.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    destinationLocation.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION sourceLocation{};
    sourceLocation.pResource       = upload.Get();
    sourceLocation.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    sourceLocation.PlacedFootprint = footprint;
    list->CopyTextureRegion(&destinationLocation, x, y, 0, &sourceLocation, nullptr);

    // コピー後は、シェーダーが読める PIXEL_SHADER_RESOURCE 状態へ戻す。
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);

    // コマンドリストの記録を終える (Close)。閉じないと GPU へ送れない。
    if (FAILED(list->Close())) {
        return false;
    }

    // ゲーム更新からの転送は同じ描画キューに積み、資源の寿命はフェンスで管理する。
    // 描画キューへ送る。アロケーターと Upload バッファの寿命は、フェンスで管理される。
    if (!m_context->GetUploads().SubmitTextureRegionUpload(std::move(allocator), std::move(list), std::move(upload), m_resource)) {
        return false;
    }

    // 後続コマンドが使う転送後の状態を登録する。
    if (m_tracker) {
        m_tracker->Register(m_resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    return true;
}

} // namespace fbzz::renderer
