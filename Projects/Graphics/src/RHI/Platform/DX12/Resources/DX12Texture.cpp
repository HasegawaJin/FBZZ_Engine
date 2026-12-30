/// @file    DX12Texture.cpp
/// @brief   DX12Texture の作成 (画像・DDS cube・外部リソース・コンピュート用) と bindless 添字の確保。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Texture.hpp"
#include "../DX12ObjectNaming.hpp"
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

/// @brief CPU 側の画素形式に対応する、GPU のテクスチャの形式を返す。
DXGI_FORMAT ToDxgiFormat(TexturePixelFormat format)
{
    return format == TexturePixelFormat::BC7 ? DXGI_FORMAT_BC7_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
}

/// @brief ミップの各段の画素データを、アップロードキューへ渡す形に詰める。画素が無い段、大きさ 0 の段、0 段目と形式が違う段があれば false。
bool PackMipLevels(const TextureMipData* mips, uint32_t mipCount, std::vector<DX12UploadQueue::TextureMip>& levels)
{
    levels.reserve(mipCount);
    for (uint32_t level = 0; level < mipCount; ++level) {
        const TextureMipData& mip = mips[level];
        if (!mip.pixels || mip.width == 0 || mip.height == 0 || mip.format != mips[0].format) {
            return false;
        }
        levels.push_back({ mip.pixels, mip.width, mip.height, TextureMipRowBytes(mip.format, mip.width) });
    }
    return true;
}

}

/// @brief テクスチャの後始末。状態追跡から外し、GPU が使い終わってからリソースとディスクリプターを解放するよう予約する (DeferRelease)。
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
        m_context->GetFrameSync().DeferRelease(m_heapRef);
    }
}

/// @note 無効値は RHI 側の契約 (ITexture.hpp) とバックエンド側の台帳 (DX12Context) で
/// @note 同じでなければならない。ずれると «無効» が有効な添字として解釈され、無関係な
/// @note テクスチャが引かれる。片方だけ直したときにコンパイルで落とす。
static_assert(INVALID_BINDLESS_INDEX == DX12DescriptorHeaps::INVALID_BINDLESS_INDEX,
              "the bindless invalid index differs between ITexture and DX12Context");

/// @brief シェーダーがこのテクスチャを「番号」で引けるようにする。使えない場合は無効値を返す。
/// @note バインドレス: 描画ごとにテーブルを組み替えず、大きなディスクリプターの表の番号で参照する方式。
/// @note 初回だけ表の枠を借りて SRV (読み取りビュー) をコピーし、以後は同じ番号を返す。
uint32_t DX12Texture::GetBindlessIndex() const
{
    if (m_bindlessIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessIndex;
    }
    if (!m_context || !m_srvHeap || !m_context->GetFeatures().SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    // CPU 側で作った SRV を、シェーダーから見える表 (バインドレスヒープ) の枠へコピーする。
    m_bindlessIndex = AllocateBindlessCopy(*m_context, GetSrvCpu());
    return m_bindlessIndex;
}

/// @brief 書き込み用の UAV (RWTexture として使うビュー) を番号で引けるようにする。
/// @note SRV 版と同じ流れで、UAV を持つテクスチャだけが対象。
uint32_t DX12Texture::GetBindlessUavIndex() const
{
    if (m_bindlessUavIndex != INVALID_BINDLESS_INDEX) {
        return m_bindlessUavIndex;
    }
    // m_hasUav が false のテクスチャは GetUavCpu() が SRV 枠を指すため、ここで弾かないと
    // 「RWTexture として書けるつもりの SRV」を配ってしまう。
    if (!m_context || !m_hasUav || !m_srvHeap || !m_context->GetFeatures().SupportsBindless()) {
        return INVALID_BINDLESS_INDEX;
    }

    m_bindlessUavIndex = AllocateBindlessCopy(*m_context, GetUavCpu());
    return m_bindlessUavIndex;
}

/// @brief ファイルパスからテクスチャを読み込んで GPU へ転送する。
/// @note .dds のキューブマップは専用の経路、それ以外は画像を RGBA8 に展開し、最大辺に収めてミップマップ (縮小画像の列) を作ってから転送する。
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
    DecodedTextureMips decoded;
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
    // 最大辺に収めて縮めた画像でも、元の大きさを引けるようにする。
    SetSourceSize(decoded.sourceWidth, decoded.sourceHeight);
    return true;
}

/// @brief DDS ファイルのキューブマップ (立方体の 6 面。空の反射などに使う) を、元の圧縮形式のまま読み込んで GPU へ転送する。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/upload-and-readback-of-texture-data Texture subresource footprints and row pitches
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

/// @brief ミップ付きのテクスチャを GPU へ送る準備のうち、時間のかかる確保と画素のコピーだけを済ませる。
std::unique_ptr<DX12StagedTexture> DX12Texture::Stage(const DX12Context& context, const TextureMipData* mips, uint32_t mipCount)
{
    std::vector<DX12UploadQueue::TextureMip> levels;
    if (!mips || mipCount == 0 || !PackMipLevels(mips, mipCount, levels)) {
        return nullptr;
    }
    auto staged = std::make_unique<DX12StagedTexture>();
    staged->width = mips[0].width;
    staged->height = mips[0].height;
    staged->mipLevels = mipCount;
    staged->format = ToDxgiFormat(mips[0].format);
    return context.GetUploads().StageTexture2DMips(levels, staged->format, staged->upload) ? std::move(staged) : nullptr;
}

/// @brief 準備を終えた転送をコピーキューへ投入し、シェーダーが読むための SRV を作る。
bool DX12Texture::InitFromStaged(DX12Context* context, DX12StagedTexture& staged, uint64_t& outUploadFence)
{
    outUploadFence = 0;
    if (!context || !context->GetUploads().SubmitStagedTexture(staged.upload, m_resource, outUploadFence)) {
        FBZZ_LOG_ERROR("DX12Texture: failed to submit the staged texture (%ux%u, %u mip levels)",
                       staged.width, staged.height, staged.mipLevels);
        return false;
    }
    m_context = context;
    m_width = staged.width;
    m_height = staged.height;
    m_mipLevels = staged.mipLevels;
    m_format = staged.format;
    if (!CreateSrv(context, m_format)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

/// @brief ミップ付きのテクスチャ (RGBA8 か BC7) を、非同期 (専用のコピーキュー) で転送する。
/// @note 読み込みスレッドから呼べ、GPU が転送を終えたことを示すフェンス値を outUploadFence に返す。
bool DX12Texture::InitFromDataMipsAsync(DX12Context* context, const TextureMipData* mips, uint32_t mipCount,
                                        uint64_t& outUploadFence)
{
    outUploadFence = 0;
    if (!context || !mips || mipCount == 0) {
        return false;
    }
    // ミップの各段の画素データを、アップロードキューへ渡す形に詰める。
    std::vector<DX12UploadQueue::TextureMip> levels;
    if (!PackMipLevels(mips, mipCount, levels)) {
        return false;
    }
    // 転送をコピーキューへ投入する。完了は outUploadFence のフェンスで確認する。
    if (!context->GetUploads().UploadTexture2DMipsAsync(levels, ToDxgiFormat(mips[0].format), m_resource, outUploadFence)) {
        FBZZ_LOG_ERROR("DX12Texture: failed to submit the async texture upload (%ux%u, %u mip levels)",
                       mips[0].width, mips[0].height, mipCount);
        return false;
    }
    m_context = context;
    m_width = mips[0].width;
    m_height = mips[0].height;
    m_mipLevels = mipCount;
    m_format = ToDxgiFormat(mips[0].format);
    // シェーダーが読むための SRV を作る。BC7 も GPU が読むときに展開するので、シェーダーからは RGBA8 と同じように見える。
    if (!CreateSrv(context, m_format)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

/// @brief 単一ミップの RGBA8 テクスチャを同期的に作って転送する (アイコンや小さな画像向け)。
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

/// @brief ミップ付きのテクスチャ (RGBA8 か BC7) を同期的に作って転送する。
/// @note 非同期版との違いは、転送が終わるのを待ってから戻る点。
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
    if (!context->GetUploads().UploadTexture2DMips(levels, ToDxgiFormat(mips[0].format), m_resource)) {
        FBZZ_LOG_ERROR("DX12Texture: mipmapped texture upload failed (%ux%u, %u mip levels)",
                       mips[0].width, mips[0].height, mipCount);
        return false;
    }
    m_context = context;
    m_width = mips[0].width;
    m_height = mips[0].height;
    m_mipLevels = mipCount;
    m_format = ToDxgiFormat(mips[0].format);
    if (!CreateSrv(context, m_format)) {
        return false;
    }
    m_contentVersion = 1;
    return true;
}

/// @brief 3D テクスチャ (幅 x 高さ x 奥行きの体積データ。雲のノイズや 3D LUT に使う) を RGBA8 で作って転送する。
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

/// @brief すでに作られた D3D12 リソースを包んで、SRV だけを作る。
/// @note 呼び出し側が作った (または外部から受け取った) テクスチャを使うときに使う。
bool DX12Texture::InitFromResource(DX12Context* context, ID3D12Resource* resource,
                                   DXGI_FORMAT srvFormat, uint32_t width, uint32_t height)
{
    if (!context || !resource || width == 0 || height == 0) {
        return false;
    }
    m_context = context;
    m_resource = resource;
    m_wrapsResource = true;
    m_width = width;
    m_height = height;
    return CreateSrv(context, srvFormat);
}

/// @brief 資源と SRV のヒープに名前を付ける。
void DX12Texture::SetDebugName(std::string_view name)
{
    // 描画先の色・深度を包んだだけのテクスチャは、描画先が付けた名前を残す。
    if (m_wrapsResource) {
        return;
    }
    SetObjectName(m_resource.Get(), name);
    SetPartObjectName(m_srvHeap.Get(), name, "Descriptors");
}

/// @brief すでにあるリソースを、キューブマップ (6 面) として読む SRV を作って包む。
bool DX12Texture::InitCubeFromResource(DX12Context* context, ID3D12Resource* resource,
                                       DXGI_FORMAT srvFormat, uint32_t size, uint32_t mipCount)
{
    if (!context || !resource || size == 0 || mipCount == 0) {
        return false;
    }
    m_context = context;
    m_resource = resource;
    m_wrapsResource = true;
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

/// @brief 2D テクスチャの SRV を作る。
/// @note SRV はシェーダーが「読むために」テクスチャをどう見るか (形式・次元・ミップ数) を記述したもの。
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

/// @brief 状態追跡へこのテクスチャの現在の状態を教える。以後、使うたびにバリア (状態の切り替え命令) を正しく出せるようになる。
void DX12Texture::RegisterState(DX12StateTracker* tracker, D3D12_RESOURCE_STATES state)
{
    m_tracker = tracker;
    if (m_tracker) {
        m_tracker->Register(m_resource.Get(), state);
    }
}

namespace {

/// @brief コンピュート用テクスチャの形式を決める。
/// @note Typed UAV Store は機種依存のため、Debug Layer で拒否される形式を事前に避ける。
/// @note 16 ビット浮動小数の RGBA で十分な精度があり、32 ビットより帯域が半分で済むので第一候補にする。非対応の GPU では 32 ビットに切り替える。
bool PickComputeFormat(ID3D12Device* device, DXGI_FORMAT& format)
{
    format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT formatSupport{format};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &formatSupport, sizeof(formatSupport)))
        || (formatSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
        // 第一候補が使えない場合の代わりの形式。
        format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fallbackSupport{format};
        if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fallbackSupport, sizeof(fallbackSupport)))
            || (fallbackSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) {
            FBZZ_LOG_ERROR("DX12Texture: no format supports typed UAV stores for compute");
            return false;
        }
    }
    return true;
}

/// @brief コンピュート用 2D テクスチャの資源の記述を作る。通常の確保・配置・大きさの問い合わせが同じ記述を使う。
D3D12_RESOURCE_DESC MakeComputeDesc(uint32_t width, uint32_t height, DXGI_FORMAT format)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    // このテクスチャへシェーダーから書き込む (UAV) ことを許可するフラグ。
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return desc;
}

} // namespace

/// @brief コンピュートシェーダー (GPU 上の汎用計算) が書き込む 2D テクスチャを作る。書き込み用の UAV と、読み取り用の SRV の両方を持つ。
bool DX12Texture::InitForCompute(
    DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height)
{
    return InitComputeCommon(context, tracker, width, height, nullptr, 0);
}

/// @brief InitForCompute のヒープへ置く版。
/// @note 作った直後は未活性で、最初に使う前に aliasing barrier が要る。
bool DX12Texture::InitForComputePlaced(DX12Context* context, DX12StateTracker* tracker, uint32_t width,
                                       uint32_t height, ID3D12Heap* heap, uint64_t offset)
{
    return heap && InitComputeCommon(context, tracker, width, height, heap, offset);
}

/// @brief GPU が書く 2D テクスチャをヒープへ置くのに要る大きさと位置の単位を問い合わせる。
bool DX12Texture::QueryComputeAllocation(const DX12Context* context, uint32_t width, uint32_t height,
                                         uint64_t& sizeBytes, uint64_t& alignment)
{
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    if (!context || width == 0 || height == 0 || !PickComputeFormat(context->GetDevice(), format)) {
        return false;
    }
    const D3D12_RESOURCE_DESC desc = MakeComputeDesc(width, height, format);
    const D3D12_RESOURCE_ALLOCATION_INFO info = context->GetDevice()->GetResourceAllocationInfo(0, 1, &desc);
    sizeBytes = info.SizeInBytes;
    alignment = info.Alignment;
    return true;
}

/// @brief InitForCompute と InitForComputePlaced の共通部分。
/// @note heap が nullptr なら通常の確保 (初期状態は UAV)。
/// @note heap があれば、その offset へ置く (初期状態は COMMON。最初の使用前の活性化で状態を整える)。
bool DX12Texture::InitComputeCommon(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height,
                                    ID3D12Heap* placedHeap, uint64_t offset)
{
    if (!context || !tracker || width == 0 || height == 0) {
        return false;
    }
    m_context = context;
    if (!PickComputeFormat(context->GetDevice(), m_format)) {
        return false;
    }
    const D3D12_RESOURCE_DESC desc = MakeComputeDesc(width, height, m_format);
    if (placedHeap) {
        m_heapRef = placedHeap;
        if (FAILED(context->GetDevice()->CreatePlacedResource(placedHeap, offset, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                              nullptr, IID_PPV_ARGS(&m_resource)))) {
            return false;
        }
    } else {
        // GPU 専用メモリに置く。
        D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
        if (FAILED(context->GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&m_resource)))) {
            return false;
        }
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
    if (placedHeap) {
        // 置いた資源は未活性で追跡へ載せる。状態の初期値は COMMON (活性化のあと、使う側が必要な状態へ遷移させる)。
        m_tracker = tracker;
        tracker->RegisterPlaced(m_resource.Get(), placedHeap, offset,
                                context->GetDevice()->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes);
        return true;
    }
    RegisterState(tracker, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
}

/// @brief コンピュートシェーダーが書き込む 3D テクスチャ (流体や煙のボリュームなど) を作る。書き込み用 UAV と読み取り用 SRV を持つ。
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

/// @brief SRV の CPU 側ハンドル (ディスクリプターヒープ内の位置) を返す。ヒープの先頭に置いてある。
D3D12_CPU_DESCRIPTOR_HANDLE DX12Texture::GetSrvCpu() const
{
    return m_srvHeap ? m_srvHeap->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

/// @brief UAV の CPU 側ハンドルを返す。SRV の次の位置にあり、UAV を持たないテクスチャでは空のハンドルを返す。
D3D12_CPU_DESCRIPTOR_HANDLE DX12Texture::GetUavCpu() const
{
    if (!m_srvHeap || !m_hasUav) {
        return {};
    }
    auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += m_descriptorIncrement;
    return handle;
}

/// @brief このテクスチャをピクセルシェーダーで読む状態へ切り替えるバリアを記録する。コンピュートで書いた後に描画で読む前などに呼ぶ。
void DX12Texture::TransitionForPixelRead(ID3D12GraphicsCommandList* commands)
{
    if (m_tracker) {
        m_tracker->Transition(commands, m_resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
}

} // namespace fbzz::renderer
