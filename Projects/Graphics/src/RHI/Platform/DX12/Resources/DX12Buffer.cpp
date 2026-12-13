/// @file    DX12Buffer.cpp
/// @brief   頂点・インデックスの更新内容を GPU 使用中のデータから分離する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Buffer.hpp"
#include "../DX12ResourceDescs.hpp"
#include "../DX12Context.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include "../Commands/DX12UploadArena.hpp"
#include "../../../Geometry/PreparedSkinningBackend.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include <cstring>
#include <algorithm>
#include <cassert>
#include <limits>
#include <utility>

namespace fbzz::renderer {

// バッファの後始末。GPU がまだ使っているかもしれないので、リソースやディスクリプターは「今すぐ」ではなくフェンス (GPU の進行を知らせる番号) が追いついてから解放する (DeferRelease) 予約をする。
DX12Buffer::~DX12Buffer()
{
    // Map したメモリは Unmap で CPU からの参照を解除する。
    if (m_resource && m_mapped) {
        m_resource->Unmap(0, nullptr);
    }
    m_mapped = nullptr;
    // 状態追跡から外してから解放する。残すと同アドレスへ載った別リソースの状態を誤認する。
    if (m_tracker && (!m_preparedWriteVersion || m_preparedWriteVersion.use_count() == 1)) {
        m_tracker->Remove(m_resource.Get());
    }
    // ディスクリプター (GPU にリソースの見方を教える小さな記述子) の枠を返す。
    if (m_context) {
        m_context->GetDescriptors().FreeCpuResourceDescriptor(m_uavCpuIndex);
        // リソース本体と同じフェンスで守る (DX12Texture のデストラクタと同じ理由)。
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessUavIndex);
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessSrvIndex);
        m_context->GetFrameSync().DeferRelease(m_srvResource);
        m_context->GetFrameSync().DeferRelease(m_resource);
    }
}

/// @brief 初期値のある大きなメッシュは GPU 側に置き、影や複数のビューで同じ頂点を再利用する。
bool DX12Buffer::Init(DX12Context* context, const void* data, size_t sizeBytes, uint32_t stride, Kind kind)
{
    if (!context || sizeBytes == 0) {
        return false;
    }
    m_context = context;
    ID3D12Device* device = context->GetDevice();
    m_size = sizeBytes;
    m_stride = stride;
    m_kind = kind;
    m_dataSize = data ? sizeBytes : 0;
    m_contentVersion = 1;

    // 直接 Map して一度だけ書く。メッシュごとの転送コマンドやフェンス待ちは発生しない。
    const auto desc = MakeBufferResourceDesc(sizeBytes);
    const auto createMapped = [&](D3D12_HEAP_TYPE type) {
        const auto heap = HeapProps(type);
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer)))) {
            return false;
        }
        const D3D12_RANGE noReads{0, 0};
        void* mapped = nullptr;
        if (FAILED(buffer->Map(0, type == D3D12_HEAP_TYPE_GPU_UPLOAD ? &noReads : nullptr, &mapped))) {
            return false;
        }
        m_mapped = static_cast<uint8_t*>(mapped);
        m_resource = std::move(buffer);
        return true;
    };

    // 初期値付きの大きなメッシュだけを常駐させる。直接書けない場合は DEFAULT へ初回だけ転送する。
    constexpr size_t MIN_RESIDENT_BYTES = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT / 4;
    if (data && sizeBytes >= MIN_RESIDENT_BYTES) {
        const bool direct = context->GetFeatures().UsesGpuUploadHeaps() && createMapped(D3D12_HEAP_TYPE_GPU_UPLOAD);
        if (direct || context->GetUploads().CreateDefaultMeshBuffer(data, sizeBytes, m_resource)) {
            // 索引の検証・読み戻し・部分更新は CPU 側で行い、VRAM を読み戻さない。
            const auto* bytes = static_cast<const uint8_t*>(data);
            m_cpuData.assign(bytes, bytes + sizeBytes);
            if (direct) {
                std::memcpy(m_mapped, data, sizeBytes);
            }
            return true;
        }
    }

    // 小容量・予約だけのバッファと、常駐用の確保や転送ができなかった場合は UPLOAD を使う。
    if (!createMapped(D3D12_HEAP_TYPE_UPLOAD)) {
        FBZZ_LOG_ERROR("DX12Buffer: failed to create a %zu byte buffer", sizeBytes);
        return false;
    }

    if (data) {
        std::memcpy(m_mapped, data, sizeBytes);
    }
    return true;
}

// コンピュートシェーダー (GPU 上の汎用計算) が書き込む頂点バッファを作る。スキニング (骨の動きで頂点を変形する処理) の出力先などに使う。
// CPU からは触らず、DEFAULT ヒープ (GPU 専用で最も速い) に置いて UAV (シェーダーから読み書きできるビュー) を用意する。
bool DX12Buffer::InitGpuWritableVertex(DX12Context* context, DX12StateTracker* tracker,
                                       size_t sizeBytes, uint32_t stride)
{
    if (!context || !tracker || sizeBytes == 0 || stride == 0) {
        return false;
    }

    m_context = context;
    m_tracker = tracker;
    m_size    = sizeBytes;
    m_stride  = stride;
    m_kind    = Kind::Vertex;

    // CreateDefaultBuffer は ALLOW_UNORDERED_ACCESS 付きで DEFAULT ヒープへ作る。
    // data=nullptr なので初期状態は COMMON。CPU からは触らない (m_mapped は null のまま)。
    if (!context->GetUploads().CreateDefaultBuffer(nullptr, sizeBytes, m_resource)) {
        return false;
    }
    // 状態追跡 (リソースが今どの用途の状態かの記録) に登録する。以後のバリア (状態切り替え命令) を自動で出せるようにするため。
    tracker->Register(m_resource.Get(), D3D12_RESOURCE_STATE_COMMON);

    ID3D12Device* device = context->GetDevice();
    // UAV を作る先のディスクリプターを 1 つ借りる。
    m_uavCpuIndex = context->GetDescriptors().AllocateCpuResourceDescriptor();
    if (m_uavCpuIndex == INVALID_BINDLESS_INDEX) {
        return false;
    }

    // UAV の記述。頂点は構造体の配列として扱うので、要素数 = 全体の大きさ / 1 要素の大きさ、要素 1 つの大きさ = stride と指定する。
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    // Structured は UNKNOWN 固定
    uav.Format                      = DXGI_FORMAT_UNKNOWN;
    uav.ViewDimension               = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements          = static_cast<UINT>(sizeBytes / stride);
    uav.Buffer.StructureByteStride  = stride;
    // バッファの見方 (UAV) を確保したディスクリプターへ書き込む。
    device->CreateUnorderedAccessView(m_resource.Get(), nullptr, &uav, GetUav());
    return true;
}

// CPU 側のディスクリプターのハンドルを返す。まだ作っていなければ空のハンドルになる。
D3D12_CPU_DESCRIPTOR_HANDLE DX12Buffer::GetUav() const
{
    return m_context ? m_context->GetDescriptors().GetCpuResourceDescriptor(m_uavCpuIndex) : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

// シェーダーが「番号」でこのバッファの UAV を引けるようにする (バインドレス: 描画ごとにテーブルを組み替えず、大きな表の番号で参照する方式)。
// 初回だけ表の枠を借りて UAV をコピーし、以後は同じ番号を返す。使えない場合は INVALID_BINDLESS_INDEX を返す。
uint32_t DX12Buffer::GetBindlessUavIndex() const
{
    if (m_bindlessUavIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessUavIndex;
    }
    if (!m_context || !IsGpuWritable() || !m_context->GetFeatures().SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    const uint32_t slot = m_context->GetDescriptors().AllocateBindlessSlot();
    if (slot == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }

    // CPU 側で作った UAV を、シェーダーから見える大きな表 (バインドレスヒープ) の枠へコピーする。
    m_context->GetDevice()->CopyDescriptorsSimple(
        1, m_context->GetDescriptors().GetBindlessCpu(slot), GetUav(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_bindlessUavIndex = slot;
    return slot;
}

// シェーダーがこのバッファを読む (SRV) ための番号を返す。内容が更新されていれば、更新後の内容を指す SRV を作り直す。
// バイト単位で読む (Raw) ビューにするので、要素の型を問わず 4 バイト単位でシェーダーから読める。
uint32_t DX12Buffer::GetBindlessSrvIndex() const
{
    // GPU 出力の descriptor は同じ実体を指す。再 Dispatch の内容版だけで枠を再確保しない。
    if (IsGpuWritable() && m_bindlessSrvIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessSrvIndex;
    }
    if (m_bindlessSrvIndex != INVALID_BINDLESS_INDEX && m_srvContentVersion == m_contentVersion) {
        return m_bindlessSrvIndex;
    }
    // Raw SRV は 4 バイト単位の要素なので、大きさが 4 の倍数でなければ作れない。
    const size_t readableBytes = GetDataSize();
    if (!m_context || !m_resource || !m_context->GetFeatures().SupportsBindless() || readableBytes == 0
        || readableBytes % sizeof(uint32_t) != 0
        || readableBytes / sizeof(uint32_t) > (std::numeric_limits<UINT>::max)()) {
        return INVALID_BINDLESS_INDEX;
    }

    // CPU 更新後の内容を GPU が安全に読めるよう、読み取り専用のコピー (スナップショット) を用意する。
    Microsoft::WRL::ComPtr<ID3D12Resource> readable;
    if (!CreateRawReadSnapshot(readableBytes, readable)) {
        return INVALID_BINDLESS_INDEX;
    }
    const uint32_t slot = m_context->GetDescriptors().AllocateBindlessSlot();
    if (slot == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    // SRV (シェーダーが読むためのビュー) の記述。R32_TYPELESS + RAW フラグで「型なしの 4 バイト列」として見せる。
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32_TYPELESS;
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.NumElements = static_cast<UINT>(readableBytes / sizeof(uint32_t));
    srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_buffer_srv Raw buffer SRV layout
    m_context->GetDevice()->CreateShaderResourceView(readable.Get(), &srv, m_context->GetDescriptors().GetBindlessCpu(slot));
    // 古いスナップショットとその枠は、GPU の使用が終わってから解放する。
    m_context->GetDescriptors().FreeBindlessSlot(m_bindlessSrvIndex);
    m_context->GetFrameSync().DeferRelease(m_srvResource);
    m_srvResource = std::move(readable);
    m_bindlessSrvIndex = slot;
    m_srvContentVersion = m_contentVersion;
    return slot;
}

// CPU 側の最新内容を、新しい Upload リソースへコピーして返す。
// 描画中の GPU が読んでいる旧データを上書きしないよう、更新のたびに別のリソースへ公開する。
bool DX12Buffer::CreateRawReadSnapshot(size_t readableBytes,
                                      Microsoft::WRL::ComPtr<ID3D12Resource>& readable) const
{
    if (!m_cpuUpdated) {
        readable = m_resource;
        return true;
    }
    // Update は GPU が使う元実体へ書かない。内容版ごとに新しい immutable snapshot へ公開する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/upload-and-readback-of-texture-data#mapping-and-unmapping D3D12 resource renaming responsibility
    D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RESOURCE_DESC desc = m_resource->GetDesc();
    Microsoft::WRL::ComPtr<ID3D12Resource> snapshot;
    const HRESULT createResult = m_context->GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&snapshot));
    FBZZ_HR_CHECK(createResult);
    void* mapped = nullptr;
    const HRESULT mapResult = snapshot->Map(0, nullptr, &mapped);
    FBZZ_HR_CHECK(mapResult);
    std::memcpy(mapped, m_cpuData.data(), readableBytes);
    snapshot->Unmap(0, nullptr);
    readable = std::move(snapshot);
    return true;
}

// CPU から見える最新の内容を output へコピーする (テストやデバッグの読み出し用)。範囲外や GPU 専用バッファでは false。
bool DX12Buffer::CopyData(size_t offset, size_t sizeBytes, void* output) const
{
    const auto* source = m_cpuData.empty() ? m_mapped : m_cpuData.data();
    if (!source || !m_contentVersion || !output || !sizeBytes
        || offset > m_dataSize || sizeBytes > m_dataSize - offset) {
        return false;
    }
    std::memcpy(output, source + offset, sizeBytes);
    return true;
}

// GPU が内容を書き換えたことを「内容の版番号」へ反映する。版番号が変わると、この内容を元にした SRV やキャッシュが古いと判断できる。
void DX12Buffer::NotifyGpuWrite()
{
    if (!IsGpuWritable()) {
        return;
    }
    assert(GetContentVersion() != (std::numeric_limits<uint64_t>::max)());
    if (m_preparedWriteVersion) {
        m_contentVersion = m_preparedWriteVersion->value.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    else {
        ++m_contentVersion;
    }
}

// 内容の版番号を返す。スキニングと共有している場合は共有側の番号を読む。
uint64_t DX12Buffer::GetContentVersion() const
{
    return m_preparedWriteVersion ? m_preparedWriteVersion->value.load(std::memory_order_acquire) : m_contentVersion;
}

// スキニング処理と版番号を共有するための入れ物を (無ければ作って) 返す。現在の版番号を初期値にする。
std::shared_ptr<prepared_skinning_detail::BufferWriteVersion> DX12Buffer::RetainPreparedWriteVersion()
{
    if (!m_preparedWriteVersion) {
        m_preparedWriteVersion = std::make_shared<prepared_skinning_detail::BufferWriteVersion>();
        m_preparedWriteVersion->value.store(m_contentVersion, std::memory_order_relaxed);
    }
    return m_preparedWriteVersion;
}

// CPU 側から新しいデータを書き込む。Upload ヒープ上の元データには書かず、CPU 側のコピーへ書いて版番号を進める。
// GPU が前フレームの描画で元データを読んでいる最中でも壊さないためで、実際の転送は PrepareForSubmit で行う。
void DX12Buffer::Update(const void* data, size_t sizeBytes)
{
    // DEFAULT に転送したメッシュは Map されていなくても CPU 側のコピーを更新できる。
    if (!m_mapped && m_cpuData.empty()) {
        FBZZ_LOG_ERROR("DX12Buffer: a GPU-write-only buffer cannot be updated from the CPU");
        return;
    }
    if (!data || sizeBytes == 0 || sizeBytes > m_size) {
        FBZZ_LOG_ERROR("DX12Buffer: invalid update size (%zu / %zu)", sizeBytes, m_size);
        return;
    }
    // 同じバッファを UI が次フレームで借りても、GPU が読む旧頂点を上書きしない。
    if (m_cpuData.empty()) {
        m_cpuData.resize(m_size, 0);
        if (m_dataSize > 0) {
            std::memcpy(m_cpuData.data(), m_mapped, m_dataSize);
        }
    }
    std::memcpy(m_cpuData.data(), data, sizeBytes);
    m_dataSize = (std::max)(m_dataSize, sizeBytes);
    m_cpuUpdated = true;
    m_dirty = true;
    ++m_contentVersion;
}

// 描画コマンドの提出直前に、このバッファの GPU アドレスを返す。更新がなければ元のリソースのアドレス、更新があれば Upload Arena (毎フレーム使い回す転送用メモリ) へコピーした先のアドレス。
D3D12_GPU_VIRTUAL_ADDRESS DX12Buffer::PrepareForSubmit(DX12UploadArena& arena)
{
    if (!m_cpuUpdated) {
        return m_resource->GetGPUVirtualAddress();
    }
    if (!m_dirty && m_cachedAddress != 0 && m_cachedEpoch == arena.GetEpoch()) {
        return m_cachedAddress;
    }
    // 16 バイト境界で領域を借りる (頂点データを GPU が読むときの最小限の整列)。
    const auto allocation = arena.Allocate(m_dataSize, 16);
    if (!allocation) {
        return 0;
    }
    std::memcpy(allocation.cpu, m_cpuData.data(), m_dataSize);
    m_cachedAddress = allocation.gpu;
    m_cachedEpoch = arena.GetEpoch();
    m_dirty = false;
    return m_cachedAddress;
}

// 描画で使う頂点バッファビュー (アドレス・全体の大きさ・1 頂点の大きさ) を作って返す。
D3D12_VERTEX_BUFFER_VIEW DX12Buffer::GetVertexView(DX12UploadArena& arena)
{
    return {PrepareForSubmit(arena),
            static_cast<UINT>(m_cpuData.empty() ? m_size : m_dataSize), m_stride};
}

// インデックスバッファビューを作って返す。インデックスは 32 ビット整数 (R32_UINT) で固定。
D3D12_INDEX_BUFFER_VIEW DX12Buffer::GetIndexView(DX12UploadArena& arena)
{
    return {PrepareForSubmit(arena),
            static_cast<UINT>(m_cpuData.empty() ? m_size : m_dataSize), DXGI_FORMAT_R32_UINT};
}

// 描画前の安全確認。指定範囲のインデックスがすべて頂点数未満かを CPU 側で調べる。範囲外を GPU に渡すと不正なメモリを読んでしまうため。
bool DX12Buffer::ValidateIndexRange(uint32_t firstIndex, uint32_t indexCount, uint32_t vertexCount) const
{
    if (m_kind != Kind::Index || (static_cast<uint64_t>(firstIndex) + indexCount) * sizeof(uint32_t) > GetDataSize()) {
        return false;
    }
    const uint8_t* data = m_cpuData.empty() ? m_mapped : m_cpuData.data();
    if (!data) {
        return false;
    }
    for (uint32_t index = 0; index < indexCount; ++index) {
        uint32_t vertexIndex = 0;
        std::memcpy(&vertexIndex, data + (static_cast<size_t>(firstIndex) + index) * sizeof(uint32_t), sizeof(vertexIndex));
        if (vertexIndex >= vertexCount) {
            return false;
        }
    }
    return true;
}

} // namespace fbzz::renderer
