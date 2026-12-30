/// @file    DX12StructuredBuffer.cpp
/// @brief   CPU更新用Upload Buffer、読み取り専用Default Buffer、GPU書き込み用Default Bufferの生成。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12StructuredBuffer.hpp"
#include "../DX12ObjectNaming.hpp"
#include "../DX12ResourceDescs.hpp"

#include "../DX12Context.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include <Core/Logger/Logger.hpp>
#include <cstring>
#include <algorithm>

namespace fbzz::renderer {

// 後始末。GPU がまだ使っているかもしれないリソースは、フェンス (GPU の進行番号) が追いついてから解放するよう予約する (DeferRelease)。
DX12StructuredBuffer::~DX12StructuredBuffer()
{
    if (m_resource && m_mapped) {
        m_resource->Unmap(0, nullptr);
    }
    m_mapped = nullptr;
    // 状態追跡 (リソースの現在の用途の記録) から外す。残すと、同じアドレスに作られた別のリソースの状態を取り違える。
    if (m_tracker) {
        m_tracker->Remove(m_resource.Get());
    }
    if (m_context) {
        m_context->GetDescriptors().FreeCpuResourceDescriptor(m_srvCpuIndex);
        m_context->GetDescriptors().FreeCpuResourceDescriptor(m_uavCpuIndex);
        // リソース本体と同じフェンスで守る (DX12Texture のデストラクタと同じ理由)。
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessIndex);
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessUavIndex);
        m_context->GetFrameSync().DeferRelease(m_resource);
    }
}

// シェーダーがこのバッファを SRV (読み取りビュー) として「番号」で引けるようにする (バインドレス: 大きな表の番号で参照する方式)。
// 初回だけ表の枠を借りて SRV をコピーし、以後は同じ番号を返す。使えない場合は INVALID_BINDLESS_INDEX を返す。
uint32_t DX12StructuredBuffer::GetBindlessIndex() const
{
    if (m_bindlessIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessIndex;
    }
    if (!m_context || m_srvCpuIndex == INVALID_BINDLESS_INDEX || !m_context->GetFeatures().SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    const uint32_t slot = m_context->GetDescriptors().AllocateBindlessSlot();
    if (slot == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }

    // CPU 側で作った SRV を、シェーダーから見える大きな表 (バインドレスヒープ) の枠へコピーする。
    m_context->GetDevice()->CopyDescriptorsSimple(
        1, m_context->GetDescriptors().GetBindlessCpu(slot), GetSrv(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_bindlessIndex = slot;
    return slot;
}

// バッファの一部分 (offsetBytes から sizeBytes) を新しい内容で書き換える。範囲外・GPU 専用の読み取り専用バッファでは false。
bool DX12StructuredBuffer::UpdateRegion(const void* data, size_t sizeBytes, size_t offsetBytes)
{
    if (!data || sizeBytes==0 || offsetBytes>GetSize() || sizeBytes>GetSize()-offsetBytes || m_gpuLocalReadOnly) {
        return false;
    }
    // CPU から直接書ける Upload バッファは、Map 済みのメモリへそのままコピーできる。
    if (!m_readWrite) {
        std::memcpy(m_mapped + offsetBytes, data, sizeBytes);
        return true;
    }
    // GPU 専用 (読み書き可) のバッファへは、コマンドリストでコピー命令を出す必要がある。フレームの記録中でなければ出せないので失敗にする。
    if (!m_context || !m_context->GetFrameSync().IsFrameOpen()) {
        return false;
    }
    // リソースバリア: コピーの書き込み先 (COPY_DEST) の状態へ切り替える。切り替えずにコピーすると、GPU が他の用途と衝突して不定の結果になる。
    m_tracker->Transition(m_context->GetFrameSync().GetCommandList(),m_resource.Get(),D3D12_RESOURCE_STATE_COPY_DEST);
    // 転送用メモリへデータを置き、GPU 上のバッファへコピーする命令を記録する。
    const bool copied=m_context->GetUploads().StageBufferCopy(m_resource.Get(),data,sizeBytes,offsetBytes);
    // コピーが終わったので COMMON (どのキューからでも使える既定の状態) へ戻す。
    m_tracker->Transition(m_context->GetFrameSync().GetCommandList(),m_resource.Get(),D3D12_RESOURCE_STATE_COMMON);
    return copied;
}

// 行ごとに間隔 (destinationPitch) を空けて配置されたデータを書き込む。2D のデータを 1 次元のバッファへ、行の先頭を揃えて並べるときに使う。
// 行の間隔と行の長さが同じなら、隙間がないので通常の更新へ任せる。
bool DX12StructuredBuffer::UpdateRows(const void* data, size_t rowBytes, size_t rowCount,
    size_t destinationPitch, size_t offsetBytes)
{
    if (!m_readWrite || rowBytes == destinationPitch) {
        return IStructuredBuffer::UpdateRows(data, rowBytes, rowCount, destinationPitch, offsetBytes);
    }
    // 最初の行が収まることを確認してから、符号なしの差分で残りの行の容量を調べる。
    const size_t size = GetSize();
    // 引数の妥当性と、全行が buffer に収まるかを調べる。最後の行まで足し算すると桁あふれするので、割り算で比べる。
    if (!data || rowBytes == 0 || rowCount == 0 || destinationPitch < rowBytes) {
        return false;
    }
    if (offsetBytes > size || rowBytes > size - offsetBytes) {
        return false;
    }
    const size_t availableAfterFirstRow = size - offsetBytes - rowBytes;
    if (rowCount - 1 > availableAfterFirstRow / destinationPitch) {
        return false;
    }

    // 転送と状態遷移は、描画用コマンドリストの記録中だけ行う。
    // コピー命令は描画用のコマンドリストへ記録する。フレームの記録中でない、またはコンピュート用リストが開いている間は記録先が違うので行わない。
    if (!m_context || !m_context->GetFrameSync().IsFrameOpen() || m_context->GetFrameSync().IsComputeListOpen()) {
        return false;
    }

    // 全行を COPY_DEST で転送してから、後続の描画へ公開する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states Using resource barriers to synchronize resource states.
    auto* commands = m_context->GetFrameSync().GetCommandList();
    m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
    const auto* source = static_cast<const uint8_t*>(data);
    bool copied = true;
    // 1 行ずつ、転送元の連続した位置から、転送先の間隔を空けた位置へコピーする。
    for (size_t row = 0; row < rowCount; ++row) {
        if (m_context->GetUploads().StageBufferCopy(m_resource.Get(), source + row * rowBytes,
                rowBytes, offsetBytes + row * destinationPitch)) {
            continue;
        }
        copied = false;
        break;
    }
    // 全行のコピーが終わったので COMMON へ戻し、後続の描画やコンピュートで使えるようにする。
    m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_COMMON);
    return copied;
}

// シェーダーがこのバッファを UAV (読み書きビュー) として番号で引けるようにする。初回だけ表の枠を借りて UAV をコピーする。
uint32_t DX12StructuredBuffer::GetBindlessUavIndex() const
{
    if (m_bindlessUavIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessUavIndex;
    }
    // 読み取り専用で作られたバッファは UAV ディスクリプタを持たない。ここで弾かないと
    // GetUav() が SRV 枠を指し、「書けるつもりの SRV」を配ってしまう。
    if (!m_context || !m_readWrite || m_uavCpuIndex == INVALID_BINDLESS_INDEX || !m_context->GetFeatures().SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    const uint32_t slot = m_context->GetDescriptors().AllocateBindlessSlot();
    if (slot == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }

    m_context->GetDevice()->CopyDescriptorsSimple(
        1, m_context->GetDescriptors().GetBindlessCpu(slot), GetUav(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_bindlessUavIndex = slot;
    return slot;
}

void DX12StructuredBuffer::SetDebugName(std::string_view name)
{
    SetObjectName(m_resource.Get(), name);
}

// StructuredBuffer (構造体の配列としてシェーダーが読み書きするバッファ) を作る。
// 種類は 3 つ。(1) CPU が毎フレーム書き換える Upload バッファ、(2) 作成後は変わらない読み取り専用の DEFAULT バッファ、(3) コンピュートシェーダーが書き込む読み書き可能な DEFAULT バッファ。
bool DX12StructuredBuffer::Init(DX12Context* context, DX12StateTracker* tracker, const void* data,
                                uint32_t elementCount, uint32_t stride, DX12StructuredBufferKind kind)
{
    if (!context || !tracker || elementCount == 0 || stride == 0) {
        return false;
    }
    // 種類から、読み書き可能か・GPU 専用の読み取り専用かを決める。
    const bool readWrite = kind == DX12StructuredBufferKind::READ_WRITE;
    const bool gpuLocalReadOnly = kind == DX12StructuredBufferKind::GPU_LOCAL_READ_ONLY;
    m_tracker = tracker;
    m_context = context;
    m_elementCount = elementCount;
    m_stride = stride;
    m_readWrite = readWrite;
    m_gpuLocalReadOnly = gpuLocalReadOnly;
    const size_t sizeBytes = GetSize();
    ID3D12Device* device = context->GetDevice();
    // DEFAULT ヒープは GPU 専用で読み書きが速い。CPU から触れないので、初期データは転送経由で入れる。
    if (readWrite || gpuLocalReadOnly) {
        // 初期データは一度だけ Upload Heap を経由し、以後の SRV 読み取りは DEFAULT Heap から行う
        // (immutable なスキニング入力を CPU 可視メモリへ置き続ける必要はない)。
        // フレーム記録中なら、作成と同じコマンドリストでコピーしてしまい、その場で同期して待つ処理を避ける。
        const bool stageUpload = gpuLocalReadOnly && data && context->GetFrameSync().IsFrameOpen() && !context->GetFrameSync().IsComputeListOpen();
        if (!context->GetUploads().CreateDefaultBuffer(stageUpload ? nullptr : data, sizeBytes, m_resource)) {
            return false;
        }
        // 状態追跡へ登録する。DEFAULT ヒープのバッファは COMMON 状態で始まる。
        tracker->Register(m_resource.Get(), D3D12_RESOURCE_STATE_COMMON);
        if (stageUpload) {
            // 同じ描画リストの後続 SRV より先に転送し、草のパッチ追加ごとの同期投入を省く。
            auto* commands = context->GetFrameSync().GetCommandList();
            tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
            const bool copied = context->GetUploads().StageBufferCopy(m_resource.Get(), data, sizeBytes);
            tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_COMMON);
            if (!copied) {
                return false;
            }
        }
    } else {
        // CPU が書き込む Upload バッファは、UPLOAD ヒープに置き、Map したままにしておく。
        D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
        // バッファの記述。幅 = バイト数、高さ・奥行き・ミップ = 1、レイアウトは行優先と決まっている。
        D3D12_RESOURCE_DESC desc = MakeBufferResourceDesc(sizeBytes);
        // リソースとヒープをまとめて作る。UPLOAD ヒープのリソースは GENERIC_READ 状態で作る決まり。
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_resource)))) {
            FBZZ_LOG_ERROR("DX12StructuredBuffer: Upload resource allocation failed (bytes=%zu count=%u stride=%u bindless=%u/%u)",
                sizeBytes, elementCount, stride, context->GetDescriptors().GetBindlessUsage(), context->GetDescriptors().GetBindlessCapacity());
            return false;
        }
        void* mapped = nullptr;
        // CPU から書き込めるアドレスを得る。
        if (FAILED(m_resource->Map(0, nullptr, &mapped))) {
            FBZZ_LOG_ERROR("DX12StructuredBuffer: Upload mapping failed (bytes=%zu count=%u stride=%u)",
                sizeBytes, elementCount, stride);
            return false;
        }
        m_mapped = static_cast<uint8_t*>(mapped);
        if (data) {
            std::memcpy(m_mapped, data, sizeBytes);
        }
        tracker->Register(m_resource.Get(), D3D12_RESOURCE_STATE_GENERIC_READ);
    }

    // SRV / UAV を書き込むディスクリプター (ビューの記述子) の枠を借りる。
    m_srvCpuIndex = context->GetDescriptors().AllocateCpuResourceDescriptor();
    if (m_srvCpuIndex == INVALID_BINDLESS_INDEX) {
        return false;
    }
    if (readWrite) {
        m_uavCpuIndex = context->GetDescriptors().AllocateCpuResourceDescriptor();
        if (m_uavCpuIndex == INVALID_BINDLESS_INDEX) {
            return false;
        }
    }
    // SRV の記述。構造体の配列なので、形式は UNKNOWN、1 要素の大きさ (StructureByteStride) と要素数を指定する。
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_UNKNOWN;
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.NumElements = elementCount;
    srv.Buffer.StructureByteStride = stride;
    device->CreateShaderResourceView(m_resource.Get(), &srv, GetSrv());
    if (readWrite) {
        // 読み書き可能な場合だけ UAV (シェーダーが書き込めるビュー) も作る。
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_UNKNOWN;
        uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = elementCount;
        uav.Buffer.StructureByteStride = stride;
        device->CreateUnorderedAccessView(m_resource.Get(), nullptr, &uav, GetUav());
    }
    return true;
}

// バッファ全体の先頭から新しい内容を書き込む。種類によって経路が違う (Upload は直接コピー、読み書き可は GPU コピー、読み取り専用 DEFAULT は不可)。
void DX12StructuredBuffer::Update(const void* data, size_t sizeBytes)
{
    if (!data || sizeBytes == 0) {
        return;
    }
    if (m_gpuLocalReadOnly) {
        // immutable SRV の更新要求は契約違反。再生成による明示的な差し替えを要求する。
        FBZZ_LOG_WARN("DX12StructuredBuffer: a GPU-local read-only buffer cannot be updated");
        return;
    }
    if (m_readWrite) {
        // 読み書き可のバッファは GPU 専用メモリなので、コマンドリストへコピー命令を記録する。フレームの記録中でなければ記録できない。
        const size_t copySize = (std::min)(sizeBytes, GetSize());
        if (!m_context->GetFrameSync().IsFrameOpen()) {
            FBZZ_LOG_WARN("DX12StructuredBuffer: RW buffer updates must be made inside BeginFrame");
            return;
        }
        m_tracker->Transition(m_context->GetFrameSync().GetCommandList(), m_resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
        if (m_context->GetUploads().StageBufferCopy(m_resource.Get(), data, copySize)) {
            m_tracker->Transition(m_context->GetFrameSync().GetCommandList(), m_resource.Get(), D3D12_RESOURCE_STATE_COMMON);
        }
        return;
    }
    // Upload バッファは Map 済みなので、そのままコピーする。バッファより大きいデータは、バッファの大きさで切り詰める。
    std::memcpy(m_mapped, data, (std::min)(sizeBytes, GetSize()));
}

// SRV を書き込んだ CPU 側ディスクリプターのハンドルを返す。
D3D12_CPU_DESCRIPTOR_HANDLE DX12StructuredBuffer::GetSrv() const
{
    return m_context ? m_context->GetDescriptors().GetCpuResourceDescriptor(m_srvCpuIndex) : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

// UAV の CPU 側ディスクリプターのハンドルを返す。
D3D12_CPU_DESCRIPTOR_HANDLE DX12StructuredBuffer::GetUav() const
{
    return m_context ? m_context->GetDescriptors().GetCpuResourceDescriptor(m_uavCpuIndex) : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

} // namespace fbzz::renderer
