/// @file    DX12Texture.cpp
/// @brief   RGBA8 画像と native DDS cube を同期または非同期で転送する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Texture.hpp"
#include <Graphics/Renderer/IRenderer.hpp>

#include "../DX12Context.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/Renderer/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/Renderer/Resources/AssetPathService.hpp>
#include <Core/Util/StringUtils.hpp>
#include <DirectXTex.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace fbzz::renderer {

DX12Texture::~DX12Texture()
{
    if (m_tracker) {
        m_tracker->Remove(m_resource.Get());
    }
    if (m_context) {
        // リソース本体と同じフェンスで守る。先に枠を返すと、まだこのテクスチャを読む
        // 記録済みコマンドが、再利用された別テクスチャを読むことになる。
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessIndex);
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessUavIndex);
        m_context->GetFrameSync().DeferRelease(m_resource);
    }
}

/// @note 無効値は RHI 側の契約 (ITexture.hpp) とバックエンド側の台帳 (DX12Context) で
/// @note 同じでなければならない。ずれると «無効» が有効な添字として解釈され、無関係な
/// @note テクスチャが引かれる。片方だけ直したときにコンパイルで落とす。
static_assert(INVALID_BINDLESS_INDEX == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX,
              "ITexture と DX12Context の bindless 無効値が食い違っています");

uint32_t DX12Texture::GetBindlessIndex() const
{
    if (m_bindlessIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessIndex;
    }
    if (!m_context || !m_srvHeap || !m_context->SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    const uint32_t slot = m_context->GetDescriptors().AllocateBindlessSlot();
    if (slot == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }

    m_context->GetDevice()->CopyDescriptorsSimple(
        1, m_context->GetDescriptors().GetBindlessCpu(slot), GetSrvCpu(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_bindlessIndex = slot;
    return slot;
}

uint32_t DX12Texture::GetBindlessUavIndex() const
{
    if (m_bindlessUavIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessUavIndex;
    }
    // m_hasUav が false のテクスチャは GetUavCpu() が SRV 枠を指すため、ここで弾かないと
    // 「RWTexture として書けるつもりの SRV」を配ってしまう。
    if (!m_context || !m_hasUav || !m_srvHeap || !m_context->SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    const uint32_t slot = m_context->GetDescriptors().AllocateBindlessSlot();
    if (slot == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }

    m_context->GetDevice()->CopyDescriptorsSimple(
        1, m_context->GetDescriptors().GetBindlessCpu(slot), GetUavCpu(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_bindlessUavIndex = slot;
    return slot;
}

bool DX12Texture::Init(DX12Context* context, const std::string& path)
{
    if (!context) {
        return false;
    }
    if (util::StringUtils::EndsWith(util::StringUtils::ToLower(path), ".dds")) {
        DirectX::TexMetadata metadata{};
        if (SUCCEEDED(DirectX::GetMetadataFromDDSFile(util::StringUtils::ToWide(path).c_str(),
            DirectX::DDS_FLAGS_NONE, metadata)) && metadata.IsCubemap()) {
            return InitDdsCube(context, path);
        }
    }
    // 展開は非同期ストリーミングと同じ関数を通す。経路ごとに変換を書くと同じ画像の画素が食い違う。
    DecodedTextureRGBA8 decoded;
    std::string error;
    if (!DecodeTextureFileRGBA8(path, decoded, &error)
        || !PrepareTextureMipmaps(path, decoded, ResolveTextureMipSettings(path), &error)) {
        FBZZ_LOG_ERROR("DX12Texture: %s", error.c_str());
        return false;
    }
    std::vector<TextureMipData> mips;
    if (!decoded.ToMipData(mips)
        || !InitFromDataMips(context, mips.data(), static_cast<uint32_t>(mips.size()))) {
        FBZZ_LOG_ERROR("DX12Texture: テクスチャ転送に失敗しました: %s", path.c_str());
        return false;
    }
    return true;
}

/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/upload-and-readback-of-texture-data Texture subresource footprints and row pitches
bool DX12Texture::InitDdsCube(DX12Context* context, const std::string& path)
{
    DirectX::TexMetadata metadata{};
    DirectX::ScratchImage image;
    if (FAILED(DirectX::LoadFromDDSFile(util::StringUtils::ToWide(path).c_str(),
        DirectX::DDS_FLAGS_NONE, &metadata, image))) {
        return false;
    }

    // 1 個のキューブとして扱うため、正方形の 2D テクスチャ 6 面の DDS に限る。
    const bool singleCube = metadata.IsCubemap() && metadata.arraySize == 6
        && metadata.dimension == DirectX::TEX_DIMENSION_TEXTURE2D && metadata.width == metadata.height;
    if (!singleCube) {
        return false;
    }
    if (metadata.width == 0 || metadata.width > D3D12_REQ_TEXTURECUBE_DIMENSION
        || metadata.mipLevels == 0 || metadata.mipLevels > D3D12_REQ_MIP_LEVELS) {
        return false;
    }
    if (DirectX::IsTypeless(metadata.format) || DirectX::IsDepthStencil(metadata.format)) {
        return false;
    }

    auto* device = context->GetDevice();
    if (!device || !context->GetFrameSync().GetCommandQueue()) {
        return false;
    }
    // Native cube/SampleLevel の形式能力を要求し、planar と非 shader-readable view を発行前に拒否する。
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{metadata.format};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
        || (support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURECUBE) == 0
        || (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) == 0) {
        return false;
    }
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = metadata.width;
    description.Height = static_cast<UINT>(metadata.height);
    description.DepthOrArraySize = 6;
    description.MipLevels = static_cast<UINT16>(metadata.mipLevels);
    description.Format = metadata.format;
    description.SampleDesc.Count = 1;

    // DirectXTex の面・ミップ順と元形式を保ち、通常の静的テクスチャと同じ経路で転送する。
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (FAILED(DirectX::PrepareUpload(device, image.GetImages(), image.GetImageCount(), metadata, sources))) {
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    if (!context->GetUploads().UploadTextureSubresources(description, sources, texture)) {
        return false;
    }
    if (!InitCubeFromResource(context, texture.Get(), metadata.format,
        static_cast<uint32_t>(metadata.width), static_cast<uint32_t>(metadata.mipLevels))) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

bool DX12Texture::InitFromDataMipsAsync(DX12Context* context, const TextureMipData* mips, uint32_t mipCount,
                                        uint64_t& outUploadFence)
{
    outUploadFence = 0;
    if (!context || !mips || mipCount == 0) {
        return false;
    }
    std::vector<DX12UploadQueue::TextureMip> levels;
    levels.reserve(mipCount);
    for (uint32_t level = 0; level < mipCount; ++level) {
        if (!mips[level].rgba || mips[level].width == 0 || mips[level].height == 0) {
            return false;
        }
        levels.push_back({ mips[level].rgba, mips[level].width, mips[level].height,
                           static_cast<std::size_t>(mips[level].width) * 4u });
    }
    if (!context->GetUploads().UploadTexture2DMipsAsync(levels, m_resource, outUploadFence)) {
        FBZZ_LOG_ERROR("DX12Texture: 非同期テクスチャ転送の投入に失敗しました (%ux%u, %u 段)",
                       mips[0].width, mips[0].height, mipCount);
        return false;
    }
    m_context = context;
    m_width = mips[0].width;
    m_height = mips[0].height;
    m_mipLevels = mipCount;
    if (!CreateSrv(context)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

bool DX12Texture::InitFromData(
    DX12Context* context, const uint8_t* rgba, uint32_t width, uint32_t height)
{
    if (!context || !context->GetUploads().UploadTexture2D(rgba, width, height, m_resource)) {
        FBZZ_LOG_ERROR("DX12Texture: RGBA8 テクスチャ転送に失敗しました (%ux%u)", width, height);
        return false;
    }
    m_context = context;
    m_width = width;
    m_height = height;
    if (!CreateSrv(context)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

bool DX12Texture::InitFromDataMips(
    DX12Context* context, const TextureMipData* mips, uint32_t mipCount)
{
    if (!context || !mips || mipCount == 0) {
        return false;
    }
    std::vector<DX12UploadQueue::TextureMip> levels;
    levels.reserve(mipCount);
    for (uint32_t level = 0; level < mipCount; ++level) {
        if (!mips[level].rgba || mips[level].width == 0 || mips[level].height == 0) {
            return false;
        }
        levels.push_back({ mips[level].rgba, mips[level].width, mips[level].height,
                           static_cast<std::size_t>(mips[level].width) * 4u });
    }
    if (!context->GetUploads().UploadTexture2DMips(levels, m_resource)) {
        FBZZ_LOG_ERROR("DX12Texture: ミップ付き RGBA8 テクスチャ転送に失敗しました (%ux%u, %u 段)",
                       mips[0].width, mips[0].height, mipCount);
        return false;
    }
    m_context = context;
    m_width = mips[0].width;
    m_height = mips[0].height;
    m_mipLevels = mipCount;
    if (!CreateSrv(context)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

bool DX12Texture::InitFromData3D(
    DX12Context* context, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth)
{
    if (!context || !rgba || width == 0 || height == 0 || depth == 0) {
        return false;
    }
    m_context = context;
    ID3D12Device* device = context->GetDevice();
    if (!device || !context->GetFrameSync().GetCommandQueue()) {
        return false;
    }

    if (width > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION || height > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION
        || depth > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION) {
        return false;
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = static_cast<UINT16>(depth);
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;

    const auto rowPitch = static_cast<LONG_PTR>(width) * 4;
    const D3D12_SUBRESOURCE_DATA source{rgba, rowPitch, rowPitch * height};
    if (!context->GetUploads().UploadTextureSubresources(desc, std::span(&source, 1), m_resource)) {
        return false;
    }

    m_width = width;
    m_height = height;

    // Texture3D SRV。シェーダーの Texture3D スロット (雲ノイズ / 3D LUT) と次元を一致させる。
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = 1;
    // CopyDescriptors のコピー元は shader-visible ヒープにできないため CPU staging に置く。
    if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap)))) {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(m_resource.Get(), &srv, GetSrvCpu());
    m_depth = depth;
    m_contentVersion = 1;
    return true;
}

bool DX12Texture::InitFromResource(DX12Context* context, ID3D12Resource* resource,
                                   DXGI_FORMAT srvFormat, uint32_t width, uint32_t height)
{
    if (!context || !resource || width == 0 || height == 0) {
        return false;
    }
    m_context = context;
    m_resource = resource;
    m_width = width;
    m_height = height;
    return CreateSrv(context, srvFormat);
}

bool DX12Texture::InitCubeFromResource(DX12Context* context, ID3D12Resource* resource,
                                       DXGI_FORMAT srvFormat, uint32_t size, uint32_t mipCount)
{
    if (!context || !resource || size == 0 || mipCount == 0) {
        return false;
    }
    m_context = context;
    m_resource = resource;
    m_width = m_height = size;
    m_isCube = true;
    m_format = srvFormat;
    m_mipLevels = mipCount;
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = 1;
    if (FAILED(context->GetDevice()->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap)))) {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = srvFormat;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.TextureCube.MipLevels = mipCount;
    context->GetDevice()->CreateShaderResourceView(m_resource.Get(), &srv, GetSrvCpu());
    return true;
}

bool DX12Texture::CreateSrv(DX12Context* context, DXGI_FORMAT format)
{
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = 1;
    if (FAILED(context->GetDevice()->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap)))) {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = format;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = (std::max)(m_mipLevels, 1u);
    context->GetDevice()->CreateShaderResourceView(m_resource.Get(), &srvDesc, GetSrvCpu());
    return true;
}

void DX12Texture::RegisterState(DX12StateTracker* tracker, D3D12_RESOURCE_STATES state)
{
    m_tracker = tracker;
    if (m_tracker) {
        m_tracker->Register(m_resource.Get(), state);
    }
}

bool DX12Texture::InitForCompute(
    DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height)
{
    if (!context || !tracker || width == 0 || height == 0) {
        return false;
    }
    m_context = context;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    // Typed UAV Store は機種依存のため、Debug Layer で拒否される形式を事前に避ける。
    m_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT formatSupport{m_format};
    if (FAILED(context->GetDevice()->CheckFeatureSupport(
            D3D12_FEATURE_FORMAT_SUPPORT, &formatSupport, sizeof(formatSupport)))
        || (formatSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
        m_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fallbackSupport{m_format};
        if (FAILED(context->GetDevice()->CheckFeatureSupport(
                D3D12_FEATURE_FORMAT_SUPPORT, &fallbackSupport, sizeof(fallbackSupport)))
            || (fallbackSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
            FBZZ_LOG_ERROR("DX12Texture: Compute用Typed UAV Store対応フォーマットがありません");
            return false;
        }
    }
    desc.Format = m_format;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(context->GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&m_resource)))) {
        return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = 2;
    if (FAILED(context->GetDevice()->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap)))) {
        return false;
    }
    m_descriptorIncrement = context->GetDevice()->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = m_format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    context->GetDevice()->CreateShaderResourceView(m_resource.Get(), &srv, GetSrvCpu());
    // 単一 Mip・単一 Array の Texture2D なので既定 UAV を使う。手動で ViewDimension/Format を
    // 指定すると GPU ごとの Typed UAV 制約や Mip 記述子不整合で Debug Layer がエラーにしやすい。
    // GetUavCpu() は UAV ビューの存在フラグを検査するため、生成呼び出し前に m_hasUav を有効化する。
    m_hasUav = true;
    context->GetDevice()->CreateUnorderedAccessView(
        m_resource.Get(), nullptr, nullptr, GetUavCpu());
    m_width = width;
    m_height = height;
    RegisterState(tracker, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
}

bool DX12Texture::InitForCompute3D(
    DX12Context* context, DX12StateTracker* tracker,
    uint32_t width, uint32_t height, uint32_t depth)
{
    if (!context || !tracker || width == 0 || height == 0 || depth == 0) {
        return false;
    }
    m_context = context;

    // Typed UAV Store の対応は機種依存。2D 版と同じ順で試し、どちらも駄目なら諦める。
    m_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    const auto supportsTypedStore = [&](DXGI_FORMAT format) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{ format };
        return SUCCEEDED(context->GetDevice()->CheckFeatureSupport(
                   D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
            && (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
    };
    if (!supportsTypedStore(m_format)) {
        m_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (!supportsTypedStore(m_format)) {
            FBZZ_LOG_ERROR("DX12Texture: 3D Compute 用 Typed UAV Store 対応フォーマットがありません");
            return false;
        }
    }

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    desc.Width            = width;
    desc.Height           = height;
    desc.DepthOrArraySize = static_cast<UINT16>(depth);
    desc.MipLevels        = 1;
    desc.Format           = m_format;
    desc.SampleDesc.Count = 1;
    desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(context->GetDevice()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&m_resource)))) {
        FBZZ_LOG_ERROR("DX12Texture: 3D Compute テクスチャ生成失敗 (%ux%ux%u)", width, height, depth);
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = 2;
    if (FAILED(context->GetDevice()->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap)))) {
        return false;
    }
    m_descriptorIncrement = context->GetDevice()->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format                  = m_format;
    srv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE3D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture3D.MipLevels     = 1;
    context->GetDevice()->CreateShaderResourceView(m_resource.Get(), &srv, GetSrvCpu());

    // UAV は 2D 版と同じ理由で既定ビュー (リソース記述から生成) を使う。
    // GetUavCpu() が存在フラグを見るので、生成呼び出しより前に立てる。
    m_hasUav = true;
    context->GetDevice()->CreateUnorderedAccessView(
        m_resource.Get(), nullptr, nullptr, GetUavCpu());

    m_width  = width;
    m_height = height;
    m_depth  = depth;
    RegisterState(tracker, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Texture::GetSrvCpu() const
{
    return m_srvHeap ? m_srvHeap->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Texture::GetUavCpu() const
{
    if (!m_srvHeap || !m_hasUav) {
        return {};
    }
    auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += m_descriptorIncrement;
    return handle;
}

void DX12Texture::TransitionForPixelRead(ID3D12GraphicsCommandList* commands)
{
    if (m_tracker) {
        m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
}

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
    m_bytesPerPixel  = (format == DynamicTextureFormat::R8) ? 1u : 4u;
    m_format         = (format == DynamicTextureFormat::R8)
        ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = width;
    desc.Height           = height;
    desc.DepthOrArraySize = 1;
    // 動的アトラスはミップを持たない
    desc.MipLevels        = 1;
    desc.Format           = m_format;
    desc.SampleDesc.Count = 1;
    desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_resource)))) {
        FBZZ_LOG_ERROR("DX12Texture::InitDynamic: リソース生成失敗 (%ux%u)", width, height);
        return false;
    }

    m_width  = width;
    m_height = height;

    // 生成直後は COPY_DEST。ゼロクリアを 1 回流してから PIXEL_SHADER_RESOURCE へ移す
    // (DEFAULT ヒープの中身は未定義で、まだ焼いていない領域のゴミがフォントアトラスでは
    // 「字の周りの謎の模様」として見えてしまう)。
    RegisterState(tracker, D3D12_RESOURCE_STATE_COPY_DEST);
    const std::vector<uint8_t> zeros(
        static_cast<size_t>(width) * height * m_bytesPerPixel, 0u);
    if (!UploadRegionInternal(0, 0, width, height, zeros.data(),
                              width * m_bytesPerPixel,
                              D3D12_RESOURCE_STATE_COPY_DEST)) {
        return false;
    }

    if (!CreateSrv(context, m_format)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

bool DX12Texture::UpdateRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                               const void* pixels, uint32_t srcRowPitch)
{
    if (m_context && m_context->GetCpuExecutor() && !m_context->GetCpuExecutor()->IsRenderThread()) {
        bool updated = false;
        m_context->GetCpuExecutor()->ExecuteResourceOperation([&] { updated = UpdateRegion(x, y, width, height, pixels, srcRowPitch); });
        return updated;
    }
    if (!m_isDynamic || !m_resource || !m_context || !pixels) {
        return false;
    }
    if (width == 0 || height == 0) {
        return true;
    }

    if (x + width > m_width || y + height > m_height) {
        FBZZ_LOG_ERROR("DX12Texture::UpdateRegion: region (%u,%u,%u,%u) exceeds texture %ux%u",
                       x, y, width, height, m_width, m_height);
        return false;
    }

    // 前のパスがコンピュートで読んだ場合も、実際に記録した状態から転送へ移行する。
    auto currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (m_tracker && !m_context->GetFrameSync().IsFrameOpen()) {
        (void)m_tracker->ReadState(m_resource.Get(), currentState);
    }
    if (!UploadRegionInternal(x, y, width, height, pixels, srcRowPitch, currentState)) {
        return false;
    }
    ++m_contentVersion;
    return true;
}

bool DX12Texture::UploadRegionInternal(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                       const void* pixels, uint32_t srcRowPitch,
                                       D3D12_RESOURCE_STATES currentState)
{
    ID3D12Device* device = m_context->GetDevice();
    if (!device) {
        return false;
    }

    // 更新矩形ぶんだけのフットプリントを作る。アトラス全面ではなく矩形だけをアップロード
    // バッファに詰めることで、2048x2048 のアトラスでもグリフ 1 個の追記が数 KB の転送で済む。
    D3D12_RESOURCE_DESC regionDesc{};
    regionDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    regionDesc.Width            = width;
    regionDesc.Height           = height;
    regionDesc.DepthOrArraySize = 1;
    regionDesc.MipLevels        = 1;
    regionDesc.Format           = m_format;
    regionDesc.SampleDesc.Count = 1;
    regionDesc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT   rowCount   = 0;
    UINT64 rowSize    = 0;
    UINT64 uploadSize = 0;
    device->GetCopyableFootprints(&regionDesc, 0, 1, 0, &footprint, &rowCount, &rowSize, &uploadSize);

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC uploadDesc{};
    uploadDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    uploadDesc.Width            = uploadSize;
    uploadDesc.Height           = 1;
    uploadDesc.DepthOrArraySize = 1;
    uploadDesc.MipLevels        = 1;
    uploadDesc.SampleDesc.Count = 1;
    uploadDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }

    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    {
        auto* destination = static_cast<uint8_t*>(mapped) + footprint.Offset;
        const auto* source = static_cast<const uint8_t*>(pixels);
        const size_t copyBytes = static_cast<size_t>(width) * m_bytesPerPixel;
        for (UINT row = 0; row < rowCount; ++row) {
            std::memcpy(destination + static_cast<size_t>(row) * footprint.Footprint.RowPitch,
                        source + static_cast<size_t>(row) * srcRowPitch,
                        copyBytes);
        }
    }
    upload->Unmap(0, nullptr);

    // 描画中の更新は同じリストへ記録し、前後の描画がそれぞれの時点の画素を読むようにする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/uploading-resources Upload storage must outlive GPU consumption.
    if (m_context->GetFrameSync().IsFrameOpen() && !m_context->GetFrameSync().IsComputeListOpen() && m_tracker) {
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
        commands->CopyTextureRegion(&destination, x, y, 0, &source, nullptr);
        m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
            | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        m_context->GetFrameSync().DeferRelease(upload);
        return true;
    }

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
                                            nullptr, IID_PPV_ARGS(&list)))) {
        return false;
    }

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

    D3D12_TEXTURE_COPY_LOCATION destinationLocation{};
    destinationLocation.pResource        = m_resource.Get();
    destinationLocation.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    destinationLocation.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION sourceLocation{};
    sourceLocation.pResource       = upload.Get();
    sourceLocation.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    sourceLocation.PlacedFootprint = footprint;
    list->CopyTextureRegion(&destinationLocation, x, y, 0, &sourceLocation, nullptr);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);

    if (FAILED(list->Close())) {
        return false;
    }

    // ゲーム更新からの転送は同じ描画キューに積み、資源の寿命はフェンスで管理する。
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
