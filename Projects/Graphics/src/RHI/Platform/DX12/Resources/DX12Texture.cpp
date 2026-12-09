/// @file    DX12Texture.cpp
/// @brief   RGBA8 画像と native DDS cube を同期または非同期で転送する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Texture.hpp"
#include "../DX12ResourceDescs.hpp"
#include <Graphics/RHI/IRenderer.hpp>

#include "../DX12Context.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Core/Util/StringUtils.hpp>
#include <DirectXTex.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace fbzz::renderer {

namespace {

/// @brief バインドレスの表の枠を 1 つ借りて、CPU 側で作ったビューをそこへコピーし、枠の番号を返す。借りられなければ無効値を返す。
uint32_t AllocateBindlessCopy(DX12Context& context, D3D12_CPU_DESCRIPTOR_HANDLE source)
{
    const uint32_t slot = context.GetDescriptors().AllocateBindlessSlot();
    if (slot == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    context.GetDevice()->CopyDescriptorsSimple(
        1, context.GetDescriptors().GetBindlessCpu(slot), source, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return slot;
}

/// @brief CPU 側のディスクリプターヒープ (SRV / UAV を count 個置く小さな表) を作る。コピー元は shader-visible ヒープにできないので CPU staging に置く。
bool CreateSrvHeap(ID3D12Device* device, UINT count, Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>& heap)
{
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = count;
    return SUCCEEDED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)));
}

/// @brief ミップの各段の画素データを、アップロードキューへ渡す形に詰める。1 行の大きさ = 幅 x 4 バイト (RGBA8)。画素が無い段や大きさ 0 の段があれば false。
bool PackMipLevels(const TextureMipData* mips, uint32_t mipCount, std::vector<DX12UploadQueue::TextureMip>& levels)
{
    levels.reserve(mipCount);
    for (uint32_t level = 0; level < mipCount; ++level) {
        if (!mips[level].rgba || mips[level].width == 0 || mips[level].height == 0) {
            return false;
        }
        levels.push_back({ mips[level].rgba, mips[level].width, mips[level].height,
                           static_cast<std::size_t>(mips[level].width) * 4u });
    }
    return true;
}

}

// テクスチャの後始末。状態追跡から外し、GPU が使い終わってからリソースとディスクリプターを解放するよう予約する (DeferRelease)。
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
              "the bindless invalid index differs between ITexture and DX12Context");

// シェーダーがこのテクスチャを「番号」で引けるようにする (バインドレス: 描画ごとにテーブルを組み替えず、大きなディスクリプターの表の番号で参照する方式)。
// 初回だけ表の枠を借りて SRV (読み取りビュー) をコピーし、以後は同じ番号を返す。使えない場合は無効値を返す。
uint32_t DX12Texture::GetBindlessIndex() const
{
    if (m_bindlessIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessIndex;
    }
    if (!m_context || !m_srvHeap || !m_context->SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    // CPU 側で作った SRV を、シェーダーから見える表 (バインドレスヒープ) の枠へコピーする。
    m_bindlessIndex = AllocateBindlessCopy(*m_context, GetSrvCpu());
    return m_bindlessIndex;
}

// 書き込み用の UAV (RWTexture として使うビュー) を番号で引けるようにする。SRV 版と同じ流れで、UAV を持つテクスチャだけが対象。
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

    m_bindlessUavIndex = AllocateBindlessCopy(*m_context, GetUavCpu());
    return m_bindlessUavIndex;
}

// ファイルパスからテクスチャを読み込んで GPU へ転送する。.dds のキューブマップは専用の経路、それ以外は画像を RGBA8 に展開してミップマップ (縮小画像の列) を作ってから転送する。
bool DX12Texture::Init(DX12Context* context, const std::string& path)
{
    if (!context) {
        return false;
    }
    if (util::StringUtils::EndsWith(util::StringUtils::ToLower(path), ".dds")) {
        // DDS ファイルのヘッダーだけを読んで、キューブマップかどうかを調べる。
        DirectX::TexMetadata metadata{};
        if (SUCCEEDED(DirectX::GetMetadataFromDDSFile(util::StringUtils::ToWide(path).c_str(),
            DirectX::DDS_FLAGS_NONE, metadata)) && metadata.IsCubemap()) {
            return InitDdsCube(context, path);
        }
    }
    // 展開は非同期ストリーミングと同じ関数を通す。経路ごとに変換を書くと同じ画像の画素が食い違う。
    // 画像ファイルを 8 ビット RGBA に展開し、ミップマップを作る。非同期読み込みと同じ関数を通す理由は下のコメントの通り。
    DecodedTextureRGBA8 decoded;
    std::string error;
    if (!DecodeTextureFileRGBA8(path, decoded, &error)
        || !PrepareTextureMipmaps(path, decoded, ResolveTextureMipSettings(path), &error)) {
        FBZZ_LOG_ERROR("DX12Texture: %s", error.c_str());
        return false;
    }
    // 展開結果をミップ列の形に直して GPU へ転送する。
    std::vector<TextureMipData> mips;
    if (!decoded.ToMipData(mips)
        || !InitFromDataMips(context, mips.data(), static_cast<uint32_t>(mips.size()))) {
        FBZZ_LOG_ERROR("DX12Texture: texture upload failed: %s", path.c_str());
        return false;
    }
    return true;
}

/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/upload-and-readback-of-texture-data Texture subresource footprints and row pitches
// DDS ファイルのキューブマップ (立方体の 6 面。空の反射などに使う) を、元の圧縮形式のまま読み込んで GPU へ転送する。
bool DX12Texture::InitDdsCube(DX12Context* context, const std::string& path)
{
    DirectX::TexMetadata metadata{};
    // DirectXTex でファイルを読み込む。画素はまだ CPU のメモリにある。
    DirectX::ScratchImage image;
    if (FAILED(DirectX::LoadFromDDSFile(util::StringUtils::ToWide(path).c_str(),
        DirectX::DDS_FLAGS_NONE, &metadata, image))) {
        return false;
    }

    // 1 個のキューブとして扱うため、正方形の 2D テクスチャ 6 面の DDS に限る。
    // キューブマップは 1 つのリソースで 6 面を持つので、6 枚の正方形 2D 配列だけを受け付ける。
    const bool singleCube = metadata.IsCubemap() && metadata.arraySize == 6
        && metadata.dimension == DirectX::TEX_DIMENSION_TEXTURE2D && metadata.width == metadata.height;
    if (!singleCube) {
        return false;
    }
    // D3D12 が許す最大サイズ・最大ミップ数を超えるファイルを弾く。
    if (metadata.width == 0 || metadata.width > D3D12_REQ_TEXTURECUBE_DIMENSION
        || metadata.mipLevels == 0 || metadata.mipLevels > D3D12_REQ_MIP_LEVELS) {
        return false;
    }
    // 型なし形式と深度形式はそのままではシェーダーでサンプリングできないので弾く。
    if (DirectX::IsTypeless(metadata.format) || DirectX::IsDepthStencil(metadata.format)) {
        return false;
    }

    auto* device = context->GetDevice();
    if (!device || !context->GetFrameSync().GetCommandQueue()) {
        return false;
    }
    // Native cube/SampleLevel の形式能力を要求し、planar と非 shader-readable view を発行前に拒否する。
    // CheckFeatureSupport で、この GPU がその形式をキューブとして使い、シェーダーでサンプリングできるかを問い合わせる。非対応なら作成前に断る。
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{metadata.format};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
        || (support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURECUBE) == 0
        || (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) == 0) {
        return false;
    }
    // テクスチャの記述。2D の配列 6 枚がキューブの 6 面にあたる。
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = metadata.width;
    description.Height = static_cast<UINT>(metadata.height);
    description.DepthOrArraySize = 6;
    description.MipLevels = static_cast<UINT16>(metadata.mipLevels);
    description.Format = metadata.format;
    description.SampleDesc.Count = 1;

    // DirectXTex の面・ミップ順と元形式を保ち、通常の静的テクスチャと同じ経路で転送する。
    // サブリソース (面とミップごとの画素データ) の一覧へ変換する。DirectXTex が面・ミップの順序を D3D12 に合わせて並べてくれる。
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (FAILED(DirectX::PrepareUpload(device, image.GetImages(), image.GetImageCount(), metadata, sources))) {
        return false;
    }
    // GPU 専用メモリのテクスチャを作り、すべてのサブリソースを転送する。
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    if (!context->GetUploads().UploadTextureSubresources(description, sources, texture)) {
        return false;
    }
    // できあがったテクスチャにキューブ用の SRV を作る。
    if (!InitCubeFromResource(context, texture.Get(), metadata.format,
        static_cast<uint32_t>(metadata.width), static_cast<uint32_t>(metadata.mipLevels))) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

// ミップ付きの RGBA8 テクスチャを、非同期 (専用のコピーキュー) で転送する。読み込みスレッドから呼べ、GPU が転送を終えたことを示すフェンス値を outUploadFence に返す。
bool DX12Texture::InitFromDataMipsAsync(DX12Context* context, const TextureMipData* mips, uint32_t mipCount,
                                        uint64_t& outUploadFence)
{
    outUploadFence = 0;
    if (!context || !mips || mipCount == 0) {
        return false;
    }
    // ミップの各段の画素データを、アップロードキューへ渡す形に詰める。1 行の大きさ = 幅 x 4 バイト (RGBA8)。
    std::vector<DX12UploadQueue::TextureMip> levels;
    if (!PackMipLevels(mips, mipCount, levels)) {
        return false;
    }
    // 転送をコピーキューへ投入する。完了は outUploadFence のフェンスで確認する。
    if (!context->GetUploads().UploadTexture2DMipsAsync(levels, m_resource, outUploadFence)) {
        FBZZ_LOG_ERROR("DX12Texture: failed to submit the async texture upload (%ux%u, %u mip levels)",
                       mips[0].width, mips[0].height, mipCount);
        return false;
    }
    m_context = context;
    m_width = mips[0].width;
    m_height = mips[0].height;
    m_mipLevels = mipCount;
    // シェーダーが読むための SRV を作る。
    if (!CreateSrv(context)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

// 単一ミップの RGBA8 テクスチャを同期的に作って転送する (アイコンや小さな画像向け)。
bool DX12Texture::InitFromData(
    DX12Context* context, const uint8_t* rgba, uint32_t width, uint32_t height)
{
    if (!context || !context->GetUploads().UploadTexture2D(rgba, width, height, m_resource)) {
        FBZZ_LOG_ERROR("DX12Texture: RGBA8 texture upload failed (%ux%u)", width, height);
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

// ミップ付き RGBA8 テクスチャを同期的に作って転送する。非同期版との違いは、転送が終わるのを待ってから戻る点。
bool DX12Texture::InitFromDataMips(
    DX12Context* context, const TextureMipData* mips, uint32_t mipCount)
{
    if (!context || !mips || mipCount == 0) {
        return false;
    }
    std::vector<DX12UploadQueue::TextureMip> levels;
    if (!PackMipLevels(mips, mipCount, levels)) {
        return false;
    }
    if (!context->GetUploads().UploadTexture2DMips(levels, m_resource)) {
        FBZZ_LOG_ERROR("DX12Texture: mipmapped RGBA8 texture upload failed (%ux%u, %u mip levels)",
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

// 3D テクスチャ (幅 x 高さ x 奥行きの体積データ。雲のノイズや 3D LUT に使う) を RGBA8 で作って転送する。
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

    // D3D12 が 3D テクスチャで許す各辺の上限を超えていないか確かめる。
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
    // 1 チャンネル 8 ビットの RGBA。正規化 (0〜1) として読む形式 (UNORM)。
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;

    // 転送元の画素の並び。rowPitch = 1 行のバイト数、次の値 = 1 枚 (スライス) のバイト数。
    const auto rowPitch = static_cast<LONG_PTR>(width) * 4;
    const D3D12_SUBRESOURCE_DATA source{rgba, rowPitch, rowPitch * height};
    if (!context->GetUploads().UploadTextureSubresources(desc, std::span(&source, 1), m_resource)) {
        return false;
    }

    m_width = width;
    m_height = height;

    // Texture3D SRV。シェーダーの Texture3D スロット (雲ノイズ / 3D LUT) と次元を一致させる。
    // SRV を 1 つ置くための小さなディスクリプターヒープ。
    // CopyDescriptors のコピー元は shader-visible ヒープにできないため CPU staging に置く。
    if (!CreateSrvHeap(device, 1, m_srvHeap)) {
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

// すでに作られた D3D12 リソースを包んで、SRV だけを作る。呼び出し側が作った (または外部から受け取った) テクスチャを使うときに使う。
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

// すでにあるリソースを、キューブマップ (6 面) として読む SRV を作って包む。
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
    if (!CreateSrvHeap(context->GetDevice(), 1, m_srvHeap)) {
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

// 2D テクスチャの SRV を作る。SRV はシェーダーが「読むために」テクスチャをどう見るか (形式・次元・ミップ数) を記述したもの。
bool DX12Texture::CreateSrv(DX12Context* context, DXGI_FORMAT format)
{
    if (!CreateSrvHeap(context->GetDevice(), 1, m_srvHeap)) {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = format;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    // 色チャンネルの並びを変えずにそのまま読む既定の設定。
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = (std::max)(m_mipLevels, 1u);
    context->GetDevice()->CreateShaderResourceView(m_resource.Get(), &srvDesc, GetSrvCpu());
    return true;
}

// 状態追跡へこのテクスチャの現在の状態を教える。以後、使うたびにバリア (状態の切り替え命令) を正しく出せるようになる。
void DX12Texture::RegisterState(DX12StateTracker* tracker, D3D12_RESOURCE_STATES state)
{
    m_tracker = tracker;
    if (m_tracker) {
        m_tracker->Register(m_resource.Get(), state);
    }
}

// コンピュートシェーダー (GPU 上の汎用計算) が書き込む 2D テクスチャを作る。書き込み用の UAV と、読み取り用の SRV の両方を持つ。
bool DX12Texture::InitForCompute(
    DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height)
{
    if (!context || !tracker || width == 0 || height == 0) {
        return false;
    }
    m_context = context;
    // GPU 専用メモリに置く。
    D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    // Typed UAV Store は機種依存のため、Debug Layer で拒否される形式を事前に避ける。
    // 16 ビット浮動小数の RGBA で十分な精度があり、32 ビットより帯域が半分で済むので第一候補にする。非対応の GPU では 32 ビットに切り替える。
    m_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT formatSupport{m_format};
    if (FAILED(context->GetDevice()->CheckFeatureSupport(
            D3D12_FEATURE_FORMAT_SUPPORT, &formatSupport, sizeof(formatSupport)))
        || (formatSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
        // 第一候補が使えない場合の代わりの形式。
        m_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fallbackSupport{m_format};
        if (FAILED(context->GetDevice()->CheckFeatureSupport(
                D3D12_FEATURE_FORMAT_SUPPORT, &fallbackSupport, sizeof(fallbackSupport)))
            || (fallbackSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
            FBZZ_LOG_ERROR("DX12Texture: no format supports typed UAV stores for compute");
            return false;
        }
    }
    desc.Format = m_format;
    desc.SampleDesc.Count = 1;
    // このテクスチャへシェーダーから書き込む (UAV) ことを許可するフラグ。
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(context->GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&m_resource)))) {
        return false;
    }
    if (!CreateSrvHeap(context->GetDevice(), 2, m_srvHeap)) {
        return false;
    }
    // SRV の次に UAV を置くので、ヒープ内で隣のディスクリプターへ進む間隔を覚えておく。
    m_descriptorIncrement = context->GetDevice()->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    // SRV は 2 つのディスクリプターのうち 1 つ目、UAV は 2 つ目に作る。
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

// コンピュートシェーダーが書き込む 3D テクスチャ (流体や煙のボリュームなど) を作る。書き込み用 UAV と読み取り用 SRV を持つ。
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
    // その形式が Typed UAV Store (形式を指定したまま UAV へ書き込む機能) に対応しているかを調べるラムダ。
    const auto supportsTypedStore = [&](DXGI_FORMAT format) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{ format };
        return SUCCEEDED(context->GetDevice()->CheckFeatureSupport(
                   D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
            && (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
    };
    if (!supportsTypedStore(m_format)) {
        m_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (!supportsTypedStore(m_format)) {
            FBZZ_LOG_ERROR("DX12Texture: no format supports typed UAV stores for 3D compute");
            return false;
        }
    }

    D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    // 3D テクスチャの記述。奥行きは DepthOrArraySize で指定する。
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
        FBZZ_LOG_ERROR("DX12Texture: failed to create the 3D compute texture (%ux%ux%u)", width, height, depth);
        return false;
    }

    if (!CreateSrvHeap(context->GetDevice(), 2, m_srvHeap)) {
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

// SRV の CPU 側ハンドル (ディスクリプターヒープ内の位置) を返す。ヒープの先頭に置いてある。
D3D12_CPU_DESCRIPTOR_HANDLE DX12Texture::GetSrvCpu() const
{
    return m_srvHeap ? m_srvHeap->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

// UAV の CPU 側ハンドルを返す。SRV の次の位置にあり、UAV を持たないテクスチャでは空のハンドルを返す。
D3D12_CPU_DESCRIPTOR_HANDLE DX12Texture::GetUavCpu() const
{
    if (!m_srvHeap || !m_hasUav) {
        return {};
    }
    auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += m_descriptorIncrement;
    return handle;
}

// このテクスチャをピクセルシェーダーで読む状態へ切り替えるバリアを記録する。コンピュートで書いた後に描画で読む前などに呼ぶ。
void DX12Texture::TransitionForPixelRead(ID3D12GraphicsCommandList* commands)
{
    if (m_tracker) {
        m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
}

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

    // 生成直後は COPY_DEST。ゼロクリアを 1 回流してから PIXEL_SHADER_RESOURCE へ移す
    // (DEFAULT ヒープの中身は未定義で、まだ焼いていない領域のゴミがフォントアトラスでは
    // 「字の周りの謎の模様」として見えてしまう)。
    RegisterState(tracker, D3D12_RESOURCE_STATE_COPY_DEST);
    // 全面ゼロの画素を用意して、最初に 1 回書き込む。
    const std::vector<uint8_t> zeros(
        static_cast<size_t>(width) * height * m_bytesPerPixel, 0u);
    if (!UploadRegionInternal({0, 0, width, height}, zeros.data(),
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

// 動的テクスチャの一部分 (x, y から width x height) を新しい画素で書き換える。
// 描画スレッド以外から呼ばれたときは、描画スレッドへ処理を依頼してから結果を返す (D3D12 のコマンド記録は 1 スレッドで行うため)。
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

    // 矩形がテクスチャからはみ出すと、GPU のコピーが不正になるので弾く。
    if (x + width > m_width || y + height > m_height) {
        FBZZ_LOG_ERROR("DX12Texture::UpdateRegion: region (%u,%u,%u,%u) exceeds texture %ux%u",
                       x, y, width, height, m_width, m_height);
        return false;
    }

    // 前のパスがコンピュートで読んだ場合も、実際に記録した状態から転送へ移行する。
    // 転送の前後で状態を切り替えるため、現在の状態を調べる。
    auto currentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (m_tracker && !m_context->GetFrameSync().IsFrameOpen()) {
        (void)m_tracker->ReadState(m_resource.Get(), currentState);
    }
    if (!UploadRegionInternal({x, y, width, height}, pixels, srcRowPitch, currentState)) {
        return false;
    }
    ++m_contentVersion;
    return true;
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
