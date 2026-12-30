/// @file    DX12RenderTarget.cpp
/// @brief   RGBA16F MRTとSRV読み取り可能なR32深度の生成。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12RenderTarget.hpp"

#include "../DX12Context.hpp"
#include "../DX12ObjectNaming.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include "../Pipeline/DX12PipelineTargetKey.hpp"
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cassert>
#include <bit>
#include <string>

namespace fbzz::renderer {

// 後始末。状態追跡 (リソースの現在の用途の記録) から外したうえで、GPU が使い終わるまで待ってから解放するよう予約する (DeferRelease)。
DX12RenderTarget::~DX12RenderTarget()
{
    if (m_tracker) {
        for (auto& color : m_colors) {
            m_tracker->Remove(color.Get());
        }
        m_tracker->Remove(m_depth.Get());
        m_tracker->Remove(m_cube.Get());
    }
    if (m_context) {
        for (auto& color : m_colors) {
            m_context->GetFrameSync().DeferRelease(color);
        }
        m_context->GetFrameSync().DeferRelease(m_depth);
        m_context->GetFrameSync().DeferRelease(m_cube);
        m_context->GetFrameSync().DeferRelease(m_heapRef);
    }
}

namespace {

// 指定した種類のディスクリプターヒープ (ビューの記述子を置く配列) を count 個ぶん作る。作れなければ false。
bool CreateDescriptorHeapOfType(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count,
                                Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>& heap)
{
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = type;
    desc.NumDescriptors = count;
    return SUCCEEDED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)));
}

// 2D の色の面の資源の記述を作る。通常の確保・配置・大きさの問い合わせが同じ記述を使う。
D3D12_RESOURCE_DESC BuildColorDesc(uint32_t width, uint32_t height, const RenderTargetDesc& desc)
{
    D3D12_RESOURCE_DESC colorDesc{};
    colorDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    colorDesc.Width = width;
    colorDesc.Height = height;
    colorDesc.DepthOrArraySize = 1;
    colorDesc.MipLevels = 1;
    // カラーの形式は呼び出し側が指定する (HDR なら RGBA16F など)。
    colorDesc.Format = ToDxgiFormat(desc.format);
    colorDesc.SampleDesc.Count = 1;
    colorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    return colorDesc;
}

// 深度 (・ステンシル) の面の資源の記述を作る。ビューごとに型を決めるため、リソースは型なしにする。
D3D12_RESOURCE_DESC BuildDepthDesc(const D3D12_RESOURCE_DESC& colorDesc, const RenderTargetDesc& desc)
{
    D3D12_RESOURCE_DESC depthDesc = colorDesc;
    // 深度専用なら R32_TYPELESS、ステンシルも持つなら R32G8X24_TYPELESS で作る。
    depthDesc.Format = desc.withStencil ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R32_TYPELESS;
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    return depthDesc;
}

// 資源 1 つを cursor の位置へ (資源の位置の単位に揃えて) 置き、cursor をその末尾へ進める。置いた先頭の位置を返す。
// 資源の大きさと位置の単位は、デバイスが決める (テクスチャのタイル配置で、画素数から見積もった値より大きくなる)。
uint64_t AdvanceCursor(ID3D12Device* device, const D3D12_RESOURCE_DESC& resourceDesc, uint64_t& cursor,
                       uint64_t& alignment, uint64_t& sizeBytes)
{
    const D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo(0, 1, &resourceDesc);
    const uint64_t unit = info.Alignment != 0 ? info.Alignment : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    const uint64_t begin = (cursor + unit - 1) / unit * unit;
    cursor = begin + info.SizeInBytes;
    alignment = (std::max)(alignment, unit);
    sizeBytes = info.SizeInBytes;
    return begin;
}

} // namespace

// 色・深度の資源を 1 つ作る。通常は確保、ヒープへ置くときは m_placedCursor の位置へ置く。作った資源は状態追跡へも登録する。
bool DX12RenderTarget::CreateTargetResource(ID3D12Device* device, const D3D12_RESOURCE_DESC& resourceDesc,
                                            D3D12_RESOURCE_STATES committedState, const D3D12_CLEAR_VALUE* clear,
                                            Microsoft::WRL::ComPtr<ID3D12Resource>& out)
{
    if (!m_placedHeap) {
        // GPU 専用 (DEFAULT) のメモリへ、資源と置き場を一緒に作る。
        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &resourceDesc, committedState,
                                                   clear, IID_PPV_ARGS(&out)))) {
            return false;
        }
        m_tracker->Register(out.Get(), committedState);
        return true;
    }
    // ヒープへ置く。次の位置から資源の位置の単位に揃えて置き、続く資源のために cursor を進める。
    uint64_t alignment = 0;
    uint64_t sizeBytes = 0;
    const uint64_t relative = AdvanceCursor(device, resourceDesc, m_placedCursor, alignment, sizeBytes);
    const uint64_t offset = m_placedBase + relative;
    if (FAILED(device->CreatePlacedResource(m_placedHeap, offset, &resourceDesc, D3D12_RESOURCE_STATE_COMMON, clear,
                                            IID_PPV_ARGS(&out)))) {
        return false;
    }
    m_tracker->RegisterPlaced(out.Get(), m_placedHeap, offset, sizeBytes);
    return true;
}

void DX12RenderTarget::SetDebugName(std::string_view name)
{
    // 色・深度・キューブの資源とヒープへ、役割を足した名前を付ける。どの面で問題が起きたかを名前だけで見分けられる。
    // 色が 1 枚だけなら番号は付けない。
    if (m_colorCount == 1) {
        SetPartObjectName(m_colors[0].Get(), name, "Color");
    } else {
        for (uint32_t index = 0; index < m_colorCount && index < MAX_COLOR; ++index) {
            SetPartObjectName(m_colors[index].Get(), name, "Color" + std::to_string(index));
        }
    }
    SetPartObjectName(m_depth.Get(), name, "Depth");
    SetPartObjectName(m_cube.Get(), name, "Cube");

    SetPartObjectName(m_rtvHeap.Get(), name, "RTV Descriptors");
    SetPartObjectName(m_dsvHeap.Get(), name, "DSV Descriptors");
    SetPartObjectName(m_srvHeap.Get(), name, "SRV Descriptors");
}

// ヒープ内で次のディスクリプターへ進む間隔 (バイト数) はハードウェアごとに違うので、デバイスに問い合わせて覚えておく。
void DX12RenderTarget::QueryDescriptorIncrements(ID3D12Device* device)
{
    m_rtvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    m_dsvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    m_srvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

// キューブマップ用のディスクリプターヒープ (RTV・SRV・DSV の 3 種類) を作り、増分も覚える。
bool DX12RenderTarget::CreateCubemapHeaps(ID3D12Device* device)
{
    // RTV 用は 6 面 x ミップ数ぶん必要。
    if (!CreateDescriptorHeapOfType(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 6 * m_mipCount, m_rtvHeap)) {
        return false;
    }
    // SRV 用は 2 つ。キューブマップ本体の SRV と、深度の SRV。
    if (!CreateDescriptorHeapOfType(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, m_srvHeap)) {
        return false;
    }
    // DSV (深度バッファへの書き込みビュー) 用はミップごとに 1 つ。
    if (!CreateDescriptorHeapOfType(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, m_mipCount, m_dsvHeap)) {
        return false;
    }
    QueryDescriptorIncrements(device);
    return true;
}

// キューブマップのカラー本体を作り、面ごと・ミップごとの RTV と、全体を読む SRV を作って状態追跡へ登録する。
// 深度の作成で同じ寸法を使うので、作ったリソースの記述を desc へ返す。
bool DX12RenderTarget::CreateCubemapColor(ID3D12Device* device, uint32_t size, D3D12_RESOURCE_DESC& desc)
{
    // GPU 専用 (DEFAULT) のメモリへ置く。描き込みと読み取りは GPU だけが行うので、これが最も速い。
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size;
    desc.Height = size;
    // 2D テクスチャの配列サイズ 6 がキューブマップの 6 面にあたる。
    desc.DepthOrArraySize = 6;
    desc.MipLevels = static_cast<UINT16>(m_mipCount);
    // 16 ビット浮動小数の RGBA。HDR (1 を超える明るさ) を扱え、32 ビットより帯域が半分で済む。
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    m_colorFormat = desc.Format;
    desc.SampleDesc.Count = 1;
    // このテクスチャをレンダーターゲットとして使うことを許可するフラグ。付けないと RTV を作れない。
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    // 最適化されたクリア値。実際のクリア色と同じ値を作成時に伝えると、ドライバーがクリアを高速にできる。
    D3D12_CLEAR_VALUE clear{};
    clear.Format = desc.Format;
    // リソースとその置き場を一緒に作る。初期状態は PIXEL_SHADER_RESOURCE (読み取り用) にしておき、描き込む直前に状態追跡がバリアで切り替える。
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, IID_PPV_ARGS(&m_cube)))) {
        return false;
    }
    // 面ごと・ミップごとに RTV を作る。Texture2DArray として 1 枚だけ (ArraySize = 1) を指すことで、その面のそのミップだけへ描ける。
    for (uint32_t face = 0; face < 6; ++face) {
        for (uint32_t mip = 0; mip < m_mipCount; ++mip) {
            D3D12_RENDER_TARGET_VIEW_DESC rtv{};
            rtv.Format = desc.Format;
            rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
            rtv.Texture2DArray.MipSlice = mip;
            rtv.Texture2DArray.FirstArraySlice = face;
            rtv.Texture2DArray.ArraySize = 1;
            device->CreateRenderTargetView(m_cube.Get(), &rtv, GetFaceRtv(face, mip));
        }
    }
    // 全 6 面・全ミップをまとめて読むための SRV (TEXTURECUBE)。シェーダーは方向ベクトルでサンプリングできる。
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = desc.Format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.TextureCube.MipLevels = m_mipCount;
    device->CreateShaderResourceView(m_cube.Get(), &srv, GetCubeSrv());
    // 状態追跡へ登録する。以後のバリア (状態の切り替え命令) を自動で出すために、現在の状態を教えておく。
    m_tracker->Register(m_cube.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return true;
}

// キューブマップの 6 面で共有する深度バッファ (ミップ付き) と、ミップごとの DSV、読み取り用の SRV を作る。colorDesc はカラー本体の記述。
bool DX12RenderTarget::CreateCubemapDepth(ID3D12Device* device, const D3D12_RESOURCE_DESC& colorDesc)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    // A shared 2D depth mip chain matches each face RTV's dimensions without allocating six redundant depth faces.
    D3D12_RESOURCE_DESC depthDescription = colorDesc;
    depthDescription.DepthOrArraySize = 1;
    // 深度バッファは「型なし」32 ビットで作る。同じメモリを DSV (D32_FLOAT) として書き、SRV (R32_FLOAT) として読むために、型を固定しない形式が必要。
    depthDescription.Format = DXGI_FORMAT_R32_TYPELESS;
    depthDescription.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    // 深度のクリア値は 1.0 (最も奥)。この関数では通常の Z (小さいほど手前) を前提にしている。
    D3D12_CLEAR_VALUE depthClear{};
    depthClear.Format = DXGI_FORMAT_D32_FLOAT;
    depthClear.DepthStencil.Depth = 1.0f;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &depthDescription,
        D3D12_RESOURCE_STATE_DEPTH_WRITE, &depthClear, IID_PPV_ARGS(&m_depth)))) {
        return false;
    }
    for (uint32_t mip = 0; mip < m_mipCount; ++mip) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
        dsv.Format = DXGI_FORMAT_D32_FLOAT;
        dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dsv.Texture2D.MipSlice = mip;
        device->CreateDepthStencilView(m_depth.Get(), &dsv, GetDsv(mip));
    }
    // 後で深度をシェーダーから読めるように、R32_FLOAT で見る SRV も作る。
    D3D12_SHADER_RESOURCE_VIEW_DESC depthSrv{};
    depthSrv.Format = DXGI_FORMAT_R32_FLOAT;
    depthSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthSrv.Texture2D.MipLevels = m_mipCount;
    device->CreateShaderResourceView(m_depth.Get(), &depthSrv, GetDepthSrv());
    m_tracker->Register(m_depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    return true;
}

// キューブマップ (立方体の 6 面を持つテクスチャ。環境マップや点光源の影に使う) のレンダーターゲットを作る。
// 各面・各ミップへ描き込めるよう、面ごとに RTV (描き込み先ビュー) を作り、全体を SRV (読み取りビュー) としても見られるようにする。
bool DX12RenderTarget::InitCubemap(
    DX12Context* context, DX12StateTracker* tracker, uint32_t size, uint32_t mipCount)
{
    if (!context || !tracker || size == 0) {
        return false;
    }
    m_tracker = tracker;
    m_context = context;
    m_width = m_height = size;
    m_colorCount = 1;
    m_mipCount = mipCount > 0 ? mipCount : 1;
    m_isCubemap = true;
    ID3D12Device* device = context->GetDevice();
    // ディスクリプターヒープを 3 種類作る。
    if (!CreateCubemapHeaps(device)) {
        return false;
    }
    D3D12_RESOURCE_DESC colorDesc{};
    if (!CreateCubemapColor(device, size, colorDesc)) {
        return false;
    }
    return CreateCubemapDepth(device, colorDesc);
}

// 通常の 2D レンダーターゲットのディスクリプターヒープを作り、増分も覚える。
// RTV (書き込み先)・DSV (深度書き込み先)・SRV (読み取り) の各ヒープを作る。カラーが 0 枚でも RTV ヒープは 1 つ確保する。SRV はカラーの数 + 深度 1 つ。
bool DX12RenderTarget::CreateTargetHeaps(ID3D12Device* device, uint32_t colorCount, bool withDepth)
{
    if (!CreateDescriptorHeapOfType(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, colorCount > 0 ? colorCount : 1, m_rtvHeap)) {
        return false;
    }
    if (withDepth) {
        if (!CreateDescriptorHeapOfType(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, m_dsvHeap)) {
            return false;
        }
    }
    if (!CreateDescriptorHeapOfType(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, colorCount + 1, m_srvHeap)) {
        return false;
    }
    QueryDescriptorIncrements(device);
    return true;
}

// カラー面ごとに、テクスチャ・RTV・SRV を作って状態追跡へ登録する。
// 初期状態は PIXEL_SHADER_RESOURCE にしておき、描き込む直前にバリアで RENDER_TARGET へ切り替える。
bool DX12RenderTarget::CreateColorTargets(ID3D12Device* device, const D3D12_RESOURCE_DESC& colorDesc, uint32_t colorCount)
{
    // ほとんどのパスは全成分 0 で消去する。その色を伝えておくと、消去が速くなる。違う色でも消去の結果は変わらない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createcommittedresource
    D3D12_CLEAR_VALUE clear{};
    clear.Format = colorDesc.Format;
    for (uint32_t index = 0; index < colorCount; ++index) {
        if (!CreateTargetResource(device, colorDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, m_colors[index])) {
            return false;
        }
        // desc に nullptr を渡すと、テクスチャ自身の形式でそのまま RTV を作る。
        device->CreateRenderTargetView(m_colors[index].Get(), nullptr, GetRtv(index));
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = colorDesc.Format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(m_colors[index].Get(), &srv, GetColorSrv(index));
    }
    return true;
}

// 深度 (・ステンシル) バッファと、DSV、読み取り用の SRV を作って状態追跡へ登録する。colorDesc は寸法を写すカラー面の記述。
bool DX12RenderTarget::CreateDepthTarget(ID3D12Device* device, const D3D12_RESOURCE_DESC& colorDesc, const RenderTargetDesc& desc)
{
    // Reversed-Z (奥を 0、手前を 1 とする深度。浮動小数の精度を遠くまで保てる) かどうかを記録する。クリア値の「奥」の値が変わる。
    m_reversedZ = desc.reversedZ;
    m_withStencil = desc.withStencil;

    const D3D12_RESOURCE_DESC depthDesc = BuildDepthDesc(colorDesc, desc);
    D3D12_CLEAR_VALUE depthClear{};
    depthClear.Format = m_withStencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D32_FLOAT;
    // クリア値は「いちばん奥」の深度。通常は 1.0、Reversed-Z では 0.0。
    depthClear.DepthStencil.Depth = FarDepth(m_reversedZ);
    if (!CreateTargetResource(device, depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &depthClear, m_depth)) {
        return false;
    }
    // DSV を作る。深度バッファへ書き込めるようにするためのビュー。
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = depthClear.Format;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(m_depth.Get(), &dsv, GetDsv());
    // 深度をシェーダーから読むための SRV。ステンシル付きなら深度部分だけを読む形式 (R32_FLOAT_X8X24_TYPELESS) になる。
    D3D12_SHADER_RESOURCE_VIEW_DESC depthSrv{};
    depthSrv.Format = GetDepthSrvFormat();
    depthSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthSrv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(m_depth.Get(), &depthSrv, GetDepthSrv());
    return true;
}

// 通常の 2D レンダーターゲットを作る。複数のカラー面 (MRT: 1 回の描画で複数のテクスチャへ同時に出力する) と、必要なら深度 (・ステンシル) バッファを持つ。
bool DX12RenderTarget::Init(DX12Context* context, DX12StateTracker* tracker,
                            uint32_t width, uint32_t height, const RenderTargetDesc& desc)
{
    return InitCommon(context, tracker, width, height, desc, nullptr, 0);
}

// Init のヒープへ置く版。
bool DX12RenderTarget::InitPlaced(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height,
                                  const RenderTargetDesc& desc, ID3D12Heap* heap, uint64_t offset)
{
    return heap && InitCommon(context, tracker, width, height, desc, heap, offset);
}

// Init と InitPlaced の共通部分。heap が nullptr なら通常の確保。
bool DX12RenderTarget::InitCommon(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height,
                                  const RenderTargetDesc& desc, ID3D12Heap* heap, uint64_t offset)
{
    // カラー面の数には上限 (MAX_COLOR) がある。カラーも深度も無いターゲットは作れない。
    const uint32_t colorCount = desc.colorCount;
    assert(colorCount <= MAX_COLOR);
    assert((colorCount > 0 || desc.withDepth) && "a render target needs at least one color target or a depth buffer");
    if (!context || !tracker || width == 0 || height == 0 || colorCount > MAX_COLOR) {
        return false;
    }
    m_tracker = tracker;
    m_context = context;
    m_width = width;
    m_height = height;
    m_colorCount = colorCount;
    m_placedHeap = heap;
    m_heapRef = heap;
    m_placedBase = offset;
    m_placedCursor = 0;
    ID3D12Device* device = context->GetDevice();
    if (!CreateTargetHeaps(device, colorCount, desc.withDepth)) {
        return false;
    }

    const D3D12_RESOURCE_DESC colorDesc = BuildColorDesc(width, height, desc);
    m_colorFormat = colorDesc.Format;
    bool created = CreateColorTargets(device, colorDesc, colorCount);
    if (created && desc.withDepth) {
        created = CreateDepthTarget(device, colorDesc, desc);
    }
    // 配置の置き先は作る間だけ使う。以後は触らない (ヒープの寿命は持ち主が管理する)。
    m_placedHeap = nullptr;
    return created;
}

// 描画先をヒープへ置くのに要る大きさと位置の単位を、InitPlaced と同じ並び (色の面 → 深度) で数えて答える。
bool DX12RenderTarget::QueryAllocation(const DX12Context* context, uint32_t width, uint32_t height,
                                       const RenderTargetDesc& desc, uint64_t& sizeBytes, uint64_t& alignment)
{
    if (!context || width == 0 || height == 0 || desc.colorCount > MAX_COLOR) {
        return false;
    }
    ID3D12Device* device = context->GetDevice();
    const D3D12_RESOURCE_DESC colorDesc = BuildColorDesc(width, height, desc);
    uint64_t cursor = 0;
    uint64_t lastSize = 0;
    alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    for (uint32_t index = 0; index < desc.colorCount; ++index) {
        AdvanceCursor(device, colorDesc, cursor, alignment, lastSize);
    }
    if (desc.withDepth) {
        AdvanceCursor(device, BuildDepthDesc(colorDesc, desc), cursor, alignment, lastSize);
    }
    sizeBytes = cursor;
    return sizeBytes != 0;
}

// index 番目の RTV のハンドル (ディスクリプターヒープ内の位置) を返す。先頭から index x 増分バイト進めた位置になる。
D3D12_CPU_DESCRIPTOR_HANDLE DX12RenderTarget::GetRtv(uint32_t index) const
{
    auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * m_rtvIncrement;
    return handle;
}

/// @note 深度を持たない RT では DSV ヒープ自体を作らない。呼び出し側は HasDepth() で分岐する。
// 深度バッファへの書き込みビュー (DSV) のハンドルを返す。mip はキューブマップのときに使う。
D3D12_CPU_DESCRIPTOR_HANDLE DX12RenderTarget::GetDsv(uint32_t mip) const
{
    if (!m_dsvHeap || mip >= m_mipCount) {
        return {};
    }
    auto handle = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(mip) * m_dsvIncrement;
    return handle;
}
// カラー面の SRV (CPU 側ハンドル) を返す。SRV ヒープにはカラーが先頭から並び、その後ろに深度が続く。
D3D12_CPU_DESCRIPTOR_HANDLE DX12RenderTarget::GetColorSrv(uint32_t index) const
{
    auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * m_srvIncrement;
    return handle;
}
// 深度の SRV を返す。SRV ヒープの中でカラー面の次の位置にある。
D3D12_CPU_DESCRIPTOR_HANDLE DX12RenderTarget::GetDepthSrv() const
{
    auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(m_colorCount) * m_srvIncrement;
    return handle;
}
// カラー面の SRV の GPU 側ハンドルを返す。描画時にシェーダーへテクスチャとして渡すときに使う。
D3D12_GPU_DESCRIPTOR_HANDLE DX12RenderTarget::GetColorSrvGpu(uint32_t index) const
{
    auto handle = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<UINT64>(index) * m_srvIncrement;
    return handle;
}
// カラーのリソースを返す。キューブマップでは 1 つだけ。範囲外なら nullptr。
ID3D12Resource* DX12RenderTarget::GetColorResource(uint32_t index) const
{
    if (m_isCubemap) {
        return index == 0 ? m_cube.Get() : nullptr;
    }
    return index < m_colorCount ? m_colors[index].Get() : nullptr;
}

// キューブマップの指定した面とミップの RTV を返す。RTV は「面 x ミップ数 + ミップ」の順に並べてある。
D3D12_CPU_DESCRIPTOR_HANDLE DX12RenderTarget::GetFaceRtv(uint32_t face, uint32_t mip) const
{
    if (!m_isCubemap || face >= 6 || mip >= m_mipCount) {
        return {};
    }
    auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(face * m_mipCount + mip) * m_rtvIncrement;
    return handle;
}
// UI (ImGui など) がこのテクスチャを表示するために使う、GPU 側ディスクリプターハンドルをポインター値として返す。
void* DX12RenderTarget::GetNativeSRV(int slot) const
{
    if (slot < 0 || static_cast<uint32_t>(slot) >= m_colorCount) {
        return nullptr;
    }
    if (m_isCubemap) {
        return std::bit_cast<void*>(m_srvHeap->GetGPUDescriptorHandleForHeapStart().ptr);
    }
    return std::bit_cast<void*>(GetColorSrvGpu(static_cast<uint32_t>(slot)).ptr);
}

// カラー面を「シェーダーで読む」状態 (PIXEL_SHADER_RESOURCE) へ切り替えるバリアを記録する。描き込み後に別のパスで読む前に必要。
void DX12RenderTarget::TransitionColorForRead(ID3D12GraphicsCommandList* commands, uint32_t index)
{
    if (m_tracker && index < m_colorCount) {
        m_tracker->Transition(commands, m_isCubemap ? m_cube.Get() : m_colors[index].Get(),
                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
}

} // namespace fbzz::renderer
