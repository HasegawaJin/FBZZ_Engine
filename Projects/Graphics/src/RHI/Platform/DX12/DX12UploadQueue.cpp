/// @file    DX12UploadQueue.cpp
/// @brief   DirectX 12 のテクスチャ・バッファの GPU への転送 (コピーキューを含む) と転送完了の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12UploadQueue.hpp"
#include "DX12ResourceDescs.hpp"
#include "DX12CheckResult.hpp"
#include "DX12ObjectNaming.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @note 描画用定数の容量を圧迫しないよう、バッファ転送の常駐枠を分ける。
/// 1 フレームあたり 4 MiB。
constexpr size_t UPLOAD_QUEUE_BUFFER_COPY_ARENA_BYTES_PER_FRAME = 4u * 1024u * 1024u;

/// @brief CPU 側の各ミップを検査し、矩形画像の端数を含めて D3D12 の段数・行幅に合わせる。
bool DescribeTextureMips(std::span<const DX12UploadQueue::TextureMip> mips, DXGI_FORMAT format, D3D12_RESOURCE_DESC& desc,
                         std::vector<D3D12_SUBRESOURCE_DATA>& sources)
{
    // CPU 上のミップ画像 (縮小画像の連なり) を検査し、GPU のテクスチャの説明 (desc) と転送元データの一覧 (sources) を作る。
    // ミップは 1 段下がるごとに幅・高さが半分になるので、各段の大きさが期待どおりかも確認する。
    // 形式は 8 ビット RGBA か、4x4 画素を 16 バイトにまとめる BC7 (ブロック圧縮)。
    const bool blockCompressed = format == DXGI_FORMAT_BC7_UNORM;
    if (!blockCompressed && format != DXGI_FORMAT_R8G8B8A8_UNORM) {
        return false;
    }
    const TexturePixelFormat pixelFormat = blockCompressed ? TexturePixelFormat::BC7 : TexturePixelFormat::RGBA8;
    // ミップが 1 枚も無い、または D3D12 が許す最大数を超える場合は作れない。
    if (mips.empty() || mips.size() > D3D12_REQ_MIP_LEVELS) {
        return false;
    }
    uint32_t width = mips.front().width;
    uint32_t height = mips.front().height;
    // 大きさが 0、または D3D12 の 2D テクスチャの最大寸法を超える場合は作れない。
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        return false;
    }
    // ブロック圧縮では 0 段目をブロックで割り切れないと、デバイスがテクスチャの作成を断る。小さいミップは端数があってよい。
    // @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/unaligned-block-texture-support Unaligned block texture support
    if (blockCompressed && (width % TEXTURE_BLOCK_SIZE != 0 || height % TEXTURE_BLOCK_SIZE != 0)) {
        return false;
    }
    // GPU に伝える 2D テクスチャの設定。ミップ数は渡された枚数、サンプル数 1 は MSAA (アンチエイリアス) を使わない普通のテクスチャの意味。
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = static_cast<UINT16>(mips.size());
    desc.Format = format;
    desc.SampleDesc.Count = 1;

    sources.reserve(mips.size());
    // 各ミップを検査して転送元データの一覧へ積む。行幅 (rowPitch) は 1 行のバイト数で、隙間なく詰めた 1 行以上である必要がある。BC7 では縦 4 画素ぶんのブロックの並びを 1 行と数える。
    // 掛け算が溢れないかも確認する。
    for (const auto& mip : mips) {
        const uint32_t rowCount = TextureMipRowCount(pixelFormat, height);
        if (!mip.pixels || mip.width != width || mip.height != height
            || mip.rowPitch < TextureMipRowBytes(pixelFormat, width)
            || mip.rowPitch > static_cast<size_t>(INTPTR_MAX) / rowCount) {
            return false;
        }
        sources.push_back({mip.pixels, static_cast<LONG_PTR>(mip.rowPitch), static_cast<LONG_PTR>(mip.rowPitch * rowCount)});
        // 次のミップは幅・高さが半分。1 ピクセルより小さくはならない。
        width = (std::max)(1u, width / 2);
        height = (std::max)(1u, height / 2);
    }
    return true;
}

void CopyTextureRows(uint8_t* base, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout, UINT rows,
                     size_t rowBytes, const D3D12_SUBRESOURCE_DATA& source)
{
    // テクスチャ 1 サブリソース (1 枚のミップ) のピクセル行を、アップロード用バッファの決められた位置へ 1 行ずつコピーする。
    // GPU が要求する行の間隔 (RowPitch) は元画像の行幅と違うことがあるので、行ごとにコピーして間隔を合わせる。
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
    // テクスチャ転送の元になるアップロードバッファを作り、全ミップのピクセルを GPU が読める配置で詰める。
    // フットプリント (GetCopyableFootprints が教える、各ミップのバッファ内の置き場所と行幅) に従って並べる。
    // GPU がコピーできる配置 (各サブリソースの位置・行数・行のバイト数・合計サイズ) をドライバーに尋ねる。
    // テクスチャのメモリ配置は GPU ごとに異なるため、自分で計算せず必ず問い合わせる。
    const auto count = static_cast<UINT>(sources.size());
    footprints.resize(count);
    std::vector<UINT> rowCounts(count);
    std::vector<UINT64> rowSizes(count);
    UINT64 uploadSize = 0;
    device.GetCopyableFootprints(&textureDesc, 0, count, 0, footprints.data(), rowCounts.data(),
                                    rowSizes.data(), &uploadSize);
    // 合計サイズが 0 や不正なら、その設定のテクスチャは転送できない。
    if (uploadSize == 0 || uploadSize == UINT64_MAX) {
        return false;
    }
    // 元画像の行幅・スライスの大きさが、GPU の要求する 1 行のバイト数を満たしているか確認する。足りないと範囲外を読んでしまう。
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

    // アップロード用ヒープ (CPU から書けて GPU が読める) に、合計サイズのバッファを作る。
    D3D12_HEAP_PROPERTIES uploadHeap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC uploadDesc = MakeBufferResourceDesc(uploadSize);
    if (FAILED(device.CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    SetObjectName(upload.Get(), "Texture Upload");
    // バッファを CPU のアドレス空間へ対応付け (Map) して、ミップごとに行をコピーし、終わったら対応付けを外す (Unmap)。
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
    // リソースバリアを 1 つ作る。テクスチャを before 状態から「ピクセルシェーダーで読む」状態へ切り替える指定。
    // バリアは GPU に、用途の切り替えと、その前後の作業の順序を伝える命令。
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
    // 転送の仕組みを初期化する。コピーキューを作れれば、描画と並行して動く専用キューでテクスチャを転送できる。
    // また、バッファ転送用のアリーナ (小さな転送を溜めておく領域) を確保する。
    m_device = device;
    m_frameSync = &frameSync;

    // 非同期テクスチャ転送の専用コピーキュー。作れなくても起動は止めず、描画キューでの転送へ倒す。
    // `FBZZ_COPY_QUEUE=0` で使わない構成を試せる (検証レイヤーでの切り分け用)。
    // COPY 種別のキューは、コピー専用で描画やコンピュートはできないが、GPU の専用 DMA エンジンで動くので描画の邪魔をしない。
    D3D12_COMMAND_QUEUE_DESC copyDesc{};
    copyDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    if (SUCCEEDED(m_device->CreateCommandQueue(&copyDesc, IID_PPV_ARGS(&m_copyQueue)))
        && SUCCEEDED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_copyFence)))) {
        SetObjectName(m_copyQueue.Get(), "Copy Queue");
        SetObjectName(m_copyFence.Get(), "Copy Fence");
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"FBZZ_COPY_QUEUE", value, 8) > 0 && value[0] == L'0') {
            m_useCopyQueue = false;
        }
        FBZZ_LOG_INFO("DX12Context: copy queue %s", m_useCopyQueue ? "enabled" : "disabled (FBZZ_COPY_QUEUE=0)");
    } else {
        m_copyQueue.Reset();
        m_copyFence.Reset();
        FBZZ_LOG_WARN("DX12Context: cannot create the copy queue. Texture uploads run on the graphics queue");
    }

    // 確保できないときは転送ごとの Upload Heap で継続する。
    // バッファー転送は固定予算を保ち、超過分は従来どおりフェンス付きの一時転送へ回す。
    // アリーナを確保する。失敗しても起動は続け、転送ごとに専用のアップロードバッファを作る方式へ切り替わる。
    (void)m_bufferCopyArena.Initialize(m_device, UPLOAD_QUEUE_BUFFER_COPY_ARENA_BYTES_PER_FRAME,
        UPLOAD_QUEUE_BUFFER_COPY_ARENA_BYTES_PER_FRAME);
    return true;
}

void DX12UploadQueue::Shutdown()
{
    // 終了処理。コピーキューの完了を待ち、保持していた転送用資源を全部解放する。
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
    // フレームの開始時に呼ぶ。このフレームスロットが保持していた転送用資源 (前回の描画が終わっているので不要) を解放し、
    // コピーキューで終わったテクスチャを読める状態へ切り替えるバリアを記録する。
    m_frameResources[frameIndex].clear();
    m_bufferCopyArena.BeginFrame(frameIndex);
    RecordPostCopyBarriers();
}

void DX12UploadQueue::CollectCompletedUploads()
{
    // GPU が完了した転送の記録を、保留リストから外して資源を解放する。
    // コピーキューの転送と描画キューの転送は、別々のフェンスの進み具合で判断する。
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
    // RGBA の 1 枚画像からテクスチャを作って転送する。ミップ 1 枚だけのテクスチャとして扱う。
    const TextureMip mip{ rgba, width, height, static_cast<std::size_t>(width) * 4 };
    return UploadTexture2DMips(std::span<const TextureMip>(&mip, 1), DXGI_FORMAT_R8G8B8A8_UNORM, texture);
}

bool DX12UploadQueue::UploadTexture2DMips(std::span<const TextureMip> mips, DXGI_FORMAT format,
                                      Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    // ミップ付きのテクスチャを作って転送する (完了まで待つ同期版)。
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (!DescribeTextureMips(mips, format, description, sources)) {
        texture.Reset();
        return false;
    }
    return UploadTextureSubresources(description, sources, texture);
}

bool DX12UploadQueue::UploadTextureSubresources(const D3D12_RESOURCE_DESC& description,
    std::span<const D3D12_SUBRESOURCE_DATA> sources, Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    // テクスチャを GPU へ転送し、完了まで待つ。
    // まず転送を投入し、コピーキューを使ったなら描画キュー側で読み取り状態へ切り替え、最後に CPU が完了を待つ。
    // 転送を GPU へ投入する (コピーキューが使えればそちらを優先)。
    PendingUpload upload;
    if (!SubmitPreferredTextureUpload(description, sources, texture, upload)) {
        return false;
    }

    // 描画中の登録でも、呼び出し元が直後の Draw で読める状態まで進める。
    // コピーキューは資源の状態遷移 (バリア) を記録できない。そこで描画キューに状態を切り替えるだけの短いリストを出す。
    PendingUpload transition;
    if (upload.onCopyQueue && !SubmitTextureReadBarrier(upload, transition)) {
        m_pendingUploads.push_back(std::move(upload));
        texture.Reset();
        return false;
    }
    // 同期版なので、投入済みの作業が終わるまで CPU が待つ。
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
    // コピーキューで転送したテクスチャを、描画キューで読める状態へ切り替える短いコマンドリストを作って投入する。
    // 描画キューは先にコピーキューの完了を GPU 側で待つので、CPU は止まらない。
    if (!CheckResult(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(&transition.allocator)), "CreateCommandAllocator (texture transition)")) {
        return false;
    }
    if (!CheckResult(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, transition.allocator.Get(),
            nullptr, IID_PPV_ARGS(&transition.list)), "CreateCommandList (texture transition)")) {
        return false;
    }
    SetObjectName(transition.allocator.Get(), "Texture Transition Allocator");
    SetObjectName(transition.list.Get(), "Texture Transition List");
    // コピーキューの資源は転送後 COMMON 状態に戻っている。そこから PIXEL_SHADER_RESOURCE へ切り替えるバリアを記録する。
    const auto barrier = TextureReadBarrier(copy.destination.Get(), D3D12_RESOURCE_STATE_COMMON);
    transition.list->ResourceBarrier(1, &barrier);
    if (!CheckResult(transition.list->Close(), "Close (texture transition)", m_device)) {
        return false;
    }

    // COPY の完了と DIRECT の遷移を GPU 上で順序付ける。CPU は最後の描画側フェンスだけを待つ。
    // 描画キューに「コピーキューのフェンスがこの値になるまで、以降の命令を始めないで」と依頼する。GPU 同士の待ち合わせで CPU は待たない。
    if (!CheckResult(m_frameSync->GetCommandQueue()->Wait(m_copyFence.Get(), copy.fenceValue), "Wait (texture copy)", m_device)) {
        return false;
    }
    transition.destination = copy.destination;
    ID3D12CommandList* lists[] = {transition.list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    return true;
}

void DX12UploadQueue::FlushCopyQueue()
{
    // コピーキューへ投入した作業がすべて終わるまで CPU が待つ。終了時などに使う。
    if (!m_copyQueue || !m_copyFence) {
        return;
    }
    const uint64_t value = m_nextCopyFenceValue++;
    if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), value), "Signal (copy flush)", m_device)) {
        (void)WaitForSubmittedFence(*m_copyFence.Get(), value);
    }
}

void DX12UploadQueue::RecordPostCopyBarriers()
{
    // コピーキューでの転送が終わった非同期テクスチャを、今フレームの先頭で読み取り状態へ切り替えるバリアをまとめて記録する。
    // コピーキューは遷移を記録できず、非同期の転送は描画キューで遷移を出す機会が他に無いため。
    if (m_pendingPostCopyBarriers.empty()) {
        return;
    }
    const uint64_t completed = m_copyFence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        return;
    }

    // COPY の Signal 順に登録しているため、完了した先頭部分だけを取り出す。
    // 生ポインターを記録する前に所有権をこのフレームへ移し、描画完了まで保持する。
    // 完了した分だけをバリアにして、所有権を今フレームへ移す (描画が終わるまで資源を生かしておくため)。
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
    // テクスチャ転送を、使えるならコピーキューで、だめなら描画キューで投入する。
    // コピーキューで投入した後に Signal (完了の目印) だけ失敗した場合は、資源を保持したまま失敗として返す。
    texture.Reset();
    // コピーキューを使える設定なら、まずそちらで試す。
    if (UsesCopyQueue() && RecordTextureUpload(textureDesc, sources, upload, true)) {
        if (!ExecuteOnCopyQueue(upload)) {
            return false;
        }
        texture = upload.destination;
        return true;
    }
    upload = {};
    if (!m_frameSync->GetCommandQueue() || !RecordTextureUpload(textureDesc, sources, upload, false)) {
        return false;
    }
    ID3D12CommandList* lists[] = {upload.list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    texture = upload.destination;
    return true;
}

bool DX12UploadQueue::ExecuteOnCopyQueue(PendingUpload& upload)
{
    ID3D12CommandList* lists[] = {upload.list.Get()};
    m_copyQueue->ExecuteCommandLists(1, lists);
    // コピーキューに「ここまで終わったらフェンスをこの値に」と頼み、完了の目印にする。
    upload.fenceValue = m_nextCopyFenceValue++;
    if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), upload.fenceValue), "Signal (texture copy)", m_device)) {
        return true;
    }
    // コピーはすでに投入済み。同じキューの後続 Signal かデバイス破棄まで資源を保持する。
    m_pendingUploads.push_back(std::move(upload));
    return false;
}

uint64_t DX12UploadQueue::RetainCopyUpload(PendingUpload upload)
{
    // コピーキューは読み取り状態へ切り替えられないので、完了後のバリアを次のフレームの先頭で記録するよう予約する。
    m_pendingPostCopyBarriers.push_back({upload.destination, upload.fenceValue});
    // トークンの最上位ビットで、コピーキューのフェンスか描画キューのフェンスかを区別する。
    const uint64_t token = upload.fenceValue | kCopyQueueTokenBit;
    m_pendingUploads.push_back(std::move(upload));
    return token;
}

bool DX12UploadQueue::StageTexture2DMips(std::span<const TextureMip> mips, DXGI_FORMAT format, StagedTexture& staged) const
{
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    return UsesCopyQueue() && DescribeTextureMips(mips, format, description, sources)
        && RecordTextureUpload(description, sources, staged.m_upload, true);
}

bool DX12UploadQueue::SubmitStagedTexture(StagedTexture& staged, Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
                                          uint64_t& outFenceValue)
{
    outFenceValue = 0;
    texture.Reset();
    PendingUpload upload = std::exchange(staged.m_upload, {});
    if (!upload.list || !m_copyQueue || !ExecuteOnCopyQueue(upload)) {
        return false;
    }
    texture = upload.destination;
    outFenceValue = RetainCopyUpload(std::move(upload));
    return true;
}

bool DX12UploadQueue::UploadTexture2DMipsAsync(std::span<const TextureMip> mips, DXGI_FORMAT format,
                                           Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
                                           uint64_t& outFenceValue)
{
    // ミップ付きテクスチャの転送を投入して、完了を待たずに戻る (非同期版)。
    // 呼び出し側は outFenceValue (トークン) で後から完了を確認する。
    outFenceValue = 0;
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (!DescribeTextureMips(mips, format, description, sources)) {
        texture.Reset();
        return false;
    }
    PendingUpload upload;
    if (!SubmitPreferredTextureUpload(description, sources, texture, upload)) {
        return false;
    }

    if (upload.onCopyQueue) {
        outFenceValue = RetainCopyUpload(std::move(upload));
        return true;
    }

    // 描画キューで転送した場合は、フレームの完了フェンスで完了を判断する。
    outFenceValue = RetainDirectUpload(std::move(upload));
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
    // コマンドリストの用意まで終わっている転送を描画キューへ投入し、完了まで資源を保持する。
    if (!m_frameSync->GetCommandQueue() || !m_frameSync->GetFrameRetirementFence() || m_frameSync->IsFailed()) {
        return false;
    }

    // フレームが開かない間も、完了した転送を回収してから次の転送を投入する。
    // フレームの外にいる間は誰も回収しないので、先に完了済みの転送と解放待ちを回収する。
    const bool frameOpen = m_frameSync->IsFrameOpen();
    if (!frameOpen) {
        m_frameSync->CollectDeferredReleases();
        CollectCompletedUploads();
    }
    // 転送のコマンドリストを描画キューで実行する。
    ID3D12CommandList* lists[] = {list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    const uint64_t retirementFence = RetainDirectUpload({std::move(allocator), std::move(list),
        std::move(upload), std::move(destination)});
    return retirementFence != 0 && (!frameOpen || m_frameSync->WaitForSynchronousQueue());
}

uint64_t DX12UploadQueue::RetainDirectUpload(PendingUpload upload)
{
    // 描画キューで投入した転送の資源 (アロケーター・コマンドリスト・アップロードバッファ) を、完了するまで保持リストへ入れる。
    // 記録中のフレームがあれば、そのフレームの末尾のフェンスを共有する。戻り値は完了を判断するフェンス値 (失敗時は 0)。
    // 記録中の描画が使う資源を早期に退役させないよう、フレーム内では末尾の Signal を共有する。
    upload.fenceValue = m_frameSync->GetPendingFenceValue();
    uint64_t retirementFence = upload.fenceValue;
    if (!m_frameSync->IsFrameOpen()) {
        uint64_t signaledValue = 0;
        if (!m_frameSync->SignalNextFence(signaledValue, "Signal (direct upload)")) {
            retirementFence = 0;
        }
    }

    // Signal に失敗しても、後続 Signal の通過かデバイス破棄まで投入済み資源を生かす。
    m_pendingUploads.push_back(std::move(upload));
    return retirementFence;
}

UploadStatus DX12UploadQueue::GetUploadStatus(uint64_t token) const
{
    // トークンが指す転送が完了したか (COMPLETE / PENDING / FAILED) を返す。0 は転送不要で完了扱い。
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
    // コピーキューの転送が終わっていても、読み取り状態への切り替えがまだ記録されていなければ、描画では使えない。その間は PENDING とする。
    const bool needsFrameBarrier = onCopyQueue && m_frameSync->IsFrameOpen() && !m_pendingPostCopyBarriers.empty()
        && m_pendingPostCopyBarriers.front().copyFenceValue <= value;
    return needsFrameBarrier ? UploadStatus::PENDING : UploadStatus::COMPLETE;
}

bool DX12UploadQueue::RecordTextureUpload(
    const D3D12_RESOURCE_DESC& textureDesc, std::span<const D3D12_SUBRESOURCE_DATA> sources,
    PendingUpload& outUpload, bool onCopyQueue) const
{
    // テクスチャ資源を GPU 専用メモリに作り、アップロードバッファから CopyTextureRegion で全ミップをコピーする命令を記録する。
    // onCopyQueue ならコピー専用キュー、そうでなければ描画キューで実行するリストになる。
    // ミップ数 × 配列数 だけのサブリソース (転送データ) が揃っていなければ転送できない。3D テクスチャは配列ではないので 1 とする。
    const size_t arraySize = textureDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : textureDesc.DepthOrArraySize;
    if (sources.empty() || sources.size() != arraySize * textureDesc.MipLevels || !m_device) {
        return false;
    }
    if (onCopyQueue && !m_copyQueue) {
        return false;
    }
    // コピーキューで使う資源は COMMON から暗黙に COPY_DEST へ昇格させ、実行後は COMMON へ戻る (decay)。
    // 遷移の命令はコピーキューに記録できないので、PIXEL_SHADER_RESOURCE への遷移は描画側で行う。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 «Implicit state transitions»
    // コピーキュー用か描画キュー用かでコマンドリストの種類と、資源の初期状態が変わる。
    const D3D12_COMMAND_LIST_TYPE listType = onCopyQueue ? D3D12_COMMAND_LIST_TYPE_COPY : D3D12_COMMAND_LIST_TYPE_DIRECT;
    const D3D12_RESOURCE_STATES initialState = onCopyQueue ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST;
    const UINT count = static_cast<UINT>(sources.size());
    // DEFAULT ヒープ (GPU 専用メモリ) にテクスチャを作る。GPU から最速で読めるが CPU からは直接書けないので、アップロードバッファ経由でコピーする。
    D3D12_HEAP_PROPERTIES defaultHeap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc,
            initialState, nullptr, IID_PPV_ARGS(&texture)))) {
        return false;
    }
    // 登録されるまでの仮の名前。転送の途中で止まったときに、転送先だと分かるようにする。
    SetObjectName(texture.Get(), "Uploading Texture");

    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    // アップロードバッファを作り、ピクセルを詰める。
    if (!StageTextureSubresources(*m_device, textureDesc, sources, footprints, upload)) {
        return false;
    }

    // 転送専用のコマンドアロケーターとコマンドリストを作る。
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(m_device->CreateCommandAllocator(listType, IID_PPV_ARGS(&allocator)))
        || FAILED(m_device->CreateCommandList(0, listType, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))) {
        return false;
    }
    SetObjectName(allocator.Get(), "Texture Copy Allocator");
    SetObjectName(list.Get(), "Texture Copy List");
    // ミップごとに、アップロードバッファのその位置 (PLACED_FOOTPRINT) から、テクスチャのサブリソースへのコピーを記録する。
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
    // 描画キューで転送する場合は、コピー先状態から読み取り状態へ切り替えるバリアも同じリストに入れる。
    if (!onCopyQueue) {
        const auto barrier = TextureReadBarrier(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(1, &barrier);
    }
    if (FAILED(list->Close())) {
        return false;
    }
    // アロケーター・upload バッファ・転送先は GPU が読み書きし終えるまで生かす。投入する側がフェンスを決める。
    // 転送先まで持つのは、転送中に候補が捨てられても (DeferRelease は描画キューのフェンスしか見ない)
    // コピーキューが書き終えるまで実体を消さないため。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    outUpload.allocator = std::move(allocator);
    outUpload.list = std::move(list);
    outUpload.upload = std::move(upload);
    outUpload.destination = std::move(texture);
    outUpload.onCopyQueue = onCopyQueue;
    return true;
}

bool DX12UploadQueue::CreateDefaultBuffer(
    const void* data, size_t sizeBytes, Microsoft::WRL::ComPtr<ID3D12Resource>& buffer)
{
    // コンピュート用の従来の契約を維持する。容量予約だけなら転送も待機も発生しない。
    PendingUpload transfer;
    if (!SubmitInitialBuffer(data, sizeBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, transfer)) {
        return false;
    }
    if (data) {
        m_frameSync->Flush();
    }
    buffer = std::move(transfer.destination);
    return true;
}

bool DX12UploadQueue::CreateDefaultMeshBuffer(
    const void* data, size_t sizeBytes, Microsoft::WRL::ComPtr<ID3D12Resource>& buffer)
{
    // コンピュート側が待つ描画フェンスは記録開始時に決まる。その後の転送は同じ区間から安全に読めない。
    if (!data || !m_frameSync || m_frameSync->IsFailed() || m_frameSync->IsComputeListOpen()
        || !m_frameSync->HasCommandQueue() || !m_frameSync->GetFrameRetirementFence()) {
        return false;
    }

    // 起動時の一括読み込みでも先に完了した転送領域を回収し、全メッシュ分を初回描画まで残さない。
    if (!m_frameSync->IsFrameOpen()) {
        CollectCompletedUploads();
    }
    PendingUpload transfer;
    if (!SubmitInitialBuffer(data, sizeBytes, D3D12_RESOURCE_FLAG_NONE, transfer)) {
        return false;
    }

    // 作成直後に呼び出し元がメッシュを捨てても転送先が生きるよう、キューにも参照を残す。
    auto destination = transfer.destination;
    if (RetainDirectUpload(std::move(transfer)) == 0) {
        return false;
    }
    buffer = std::move(destination);
    return true;
}

bool DX12UploadQueue::SubmitInitialBuffer(
    const void* data, size_t sizeBytes, D3D12_RESOURCE_FLAGS flags, PendingUpload& transfer)
{
    if (!m_device || sizeBytes == 0) {
        return false;
    }

    // 初回のコピーで COMMON から COPY_DEST に暗黙昇格する。
    auto desc = MakeBufferResourceDesc(sizeBytes);
    desc.Flags = flags;
    const auto defaultHeap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&transfer.destination)))) {
        return false;
    }
    SetObjectName(transfer.destination.Get(), "Uploading Buffer");
    if (!data) {
        return true;
    }

    // 転送元は CPU が一度だけ書き込む。転送先にだけ必要な UAV フラグは引き継がない。
    const auto uploadHeap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&transfer.upload)))) {
        return false;
    }
    SetObjectName(transfer.upload.Get(), "Buffer Upload");
    const D3D12_RANGE noReads{0, 0};
    void* mapped = nullptr;
    if (FAILED(transfer.upload->Map(0, &noReads, &mapped))) {
        return false;
    }
    std::memcpy(mapped, data, sizeBytes);
    transfer.upload->Unmap(0, nullptr);

    // 描画と別の提出にする。バッファはこの提出の完了で COMMON に戻り、後続の描画で読み取りに昇格する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 State decay to common
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandqueue-executecommandlists ID3D12CommandQueue::ExecuteCommandLists
    constexpr auto TYPE = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(m_device->CreateCommandAllocator(TYPE, IID_PPV_ARGS(&transfer.allocator)))
        || FAILED(m_device->CreateCommandList(0, TYPE, transfer.allocator.Get(), nullptr, IID_PPV_ARGS(&transfer.list)))) {
        return false;
    }
    SetObjectName(transfer.allocator.Get(), "Buffer Copy Allocator");
    SetObjectName(transfer.list.Get(), "Buffer Copy List");
    transfer.list->CopyBufferRegion(transfer.destination.Get(), 0, transfer.upload.Get(), 0, sizeBytes);
    if (FAILED(transfer.list->Close())) {
        return false;
    }
    ID3D12CommandList* lists[] = {transfer.list.Get()};
    m_frameSync->GetCommandQueue()->ExecuteCommandLists(1, lists);
    return true;
}

bool DX12UploadQueue::StageBufferCopy(
    ID3D12Resource* destination, const void* data, size_t sizeBytes, size_t destinationOffset)
{
    // 記録中のコマンドリストの中で、バッファの一部を CPU のデータで更新するコピーを記録する。
    // まず共有アリーナを試し、入らなければ専用のアップロードバッファを作ってコピーする。
    if (!m_frameSync->IsFrameOpen() || !destination || !data || sizeBytes == 0) {
        return false;
    }
    if (m_bufferCopyArena.TryStageCopy(*m_frameSync->GetCommandList(), *destination, destinationOffset, data, sizeBytes)) {
        return true;
    }

    // 専用の転送領域へ切り替える場合も、同じバッファ範囲にだけコピーする。
    // コピー先が本当にバッファで、書き込み範囲が収まっているか確認する。範囲外へ書くと GPU が壊れる。
    const auto destinationDesc = destination->GetDesc();
    if (destinationDesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || destinationOffset > destinationDesc.Width) {
        return false;
    }
    if (sizeBytes > destinationDesc.Width - destinationOffset) {
        return false;
    }
    D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC desc = MakeBufferResourceDesc(sizeBytes);
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    SetObjectName(upload.Get(), "Buffer Region Upload");
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    std::memcpy(mapped, data, sizeBytes);
    upload->Unmap(0, nullptr);
    // 記録中のリストへコピー命令を積む。実際のコピーはリストの実行時。
    m_frameSync->GetCommandList()->CopyBufferRegion(destination, destinationOffset, upload.Get(), 0, sizeBytes);
    // GPU 実行完了まで Upload リソースをフレームスロットに保持する。
    m_frameResources[m_frameSync->GetFrameIndex()].push_back(std::move(upload));
    return true;
}

} // namespace fbzz::renderer
