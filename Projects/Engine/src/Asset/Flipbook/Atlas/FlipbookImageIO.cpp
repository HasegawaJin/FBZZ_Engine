/// @file    FlipbookImageIO.cpp
/// @brief   生成系アセットが共有する PNG と .meta の書き出しの実装。
/// @author  Hasegawa Jin
/// @date    2026-09-11
/// @note DirectXTex の WIC PNG エンコーダーに必要。
#pragma comment(lib, "ole32.lib")

#include "FlipbookImageIO.hpp"

#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <DirectXTex.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <cstring>
#include <system_error>

namespace fbzz::asset::detail {

namespace {

/// @brief 焼いたアトラスの .meta に書く最大辺 [px]。D3D12 の 2D テクスチャの上限と同じで、焼いた大きさのまま読み込ませる。
/// @note 既定の 4096 では、それより大きいアトラスが読み込み時に縮み、1 コマの絵が粗くなる。
constexpr std::uint32_t ATLAS_MAX_SIZE = 16384;

} // namespace

std::filesystem::path FindAvailableBase(const std::filesystem::path& directory,
                                        std::string_view baseName,
                                        std::initializer_list<std::string_view> suffixes)
{
    for (int index = 0; index <= 9999; ++index) {
        std::string candidate(baseName);
        if (index > 0) {
            char number[8]{};
            std::snprintf(number, sizeof(number), "_%03d", index);
            candidate += number;
        }
        const std::filesystem::path base = directory / candidate;
        const bool occupied = std::any_of(std::begin(suffixes), std::end(suffixes),
            [&](const std::string_view suffix) {
                std::error_code error;
                return std::filesystem::exists(base.string() + std::string(suffix), error);
            });
        if (!occupied) {
            return base;
        }
    }
    return {};
}

bool SavePngRgba8(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
                  std::span<const std::uint8_t> pixels, std::string& outError,
                  std::size_t rowPitch)
{
    // RGBA8 の画素を PNG として書き出す。呼ばれるスレッド: 限定しない (ベイクの処理やアセット生成から呼ばれ、ワーカースレッドで動くこともある)。
    // 他のスレッドと共有する可変データは、一時ファイル名の通し番号 (下の temporarySerial) だけ。画素 (pixels) は呼び出し側が持ち、書き終わるまで変更しない約束。
    // 書き込みは「一時ファイルを完成させてから置き換える」順にしてあり、途中でキャンセルや失敗があっても、読む側 (別スレッド) が半端な PNG を見ることはない。
    const std::size_t packedPitch = static_cast<std::size_t>(width) * 4;
    const std::size_t sourcePitch = rowPitch != 0 ? rowPitch : packedPitch;
    if (width == 0 || height == 0 || sourcePitch < packedPitch
        || pixels.size() < sourcePitch * (height - 1) + packedPitch) {
        outError = "PNG pixel count does not match its dimensions: " + path.string();
        return false;
    }

    DirectX::ScratchImage image;
    HRESULT hr = image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, 1);
    if (FAILED(hr)) {
        outError = "Cannot allocate the PNG output buffer.";
        return false;
    }
    const DirectX::Image* destination = image.GetImage(0, 0, 0);
    for (std::uint32_t y = 0; y < height; ++y) {
        std::memcpy(destination->pixels + static_cast<std::size_t>(y) * destination->rowPitch,
                    pixels.data() + static_cast<std::size_t>(y) * sourcePitch, packedPitch);
    }

    std::error_code directoryError;
    if (const std::filesystem::path parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, directoryError);
    }
    if (directoryError) {
        outError = "Cannot create the output directory: " + directoryError.message();
        return false;
    }

    // 既存 PNG を直接切り詰めず、隣の一時ファイルを完成してから置き換える。
    // 一時ファイル名を一意にするための通し番号 (プロセス内で共有)。ベイクのワーカーが複数の PNG を同時に書いても名前が重ならないようにする。
    // 名前には「プロセス ID・スレッド ID・この番号」を入れるので、別プロセスや別スレッドとも衝突しにくい。
    // fetch_add は分割できない操作なので同じ番号が 2 度返ることは無い。番号は名前を作るためだけで、他のデータの書き込みを先に見せる役目は無いので memory_order_relaxed で足りる。
    // 用語: メモリオーダーとは、atomic 操作の前後にある他のメモリ書き込みを、他のスレッドへどの順で見せるかの指定。relaxed は原子性だけを保証し、順序は保証しない。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    static std::atomic<unsigned long long> temporarySerial{ 0 };
    std::filesystem::path temporaryPath;
    std::error_code temporaryError;
    do {
        temporaryPath = path;
        temporaryPath += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"_"
            + std::to_wstring(GetCurrentThreadId()) + L"_"
            + std::to_wstring(temporarySerial.fetch_add(1, std::memory_order_relaxed));
        const bool temporaryExists = std::filesystem::exists(temporaryPath, temporaryError);
        if (temporaryError) {
            outError = "Cannot check the PNG temporary file name: "
                + util::path_util::ToUtf8(temporaryPath) + " (" + temporaryError.message() + ")";
            return false;
        }
        if (temporaryExists) {
            continue;
        }
        break;
    } while (true);

    hr = DirectX::SaveToWICFile(*destination, DirectX::WIC_FLAGS_NONE,
                                DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG),
                                temporaryPath.wstring().c_str());
    if (FAILED(hr)) {
        char code[11]{};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
        outError = "Cannot write the PNG: " + util::path_util::ToUtf8(path) + " (HRESULT " + code + ")";
        std::error_code cleanupError;
        std::filesystem::remove(temporaryPath, cleanupError);
        if (cleanupError) {
            outError += " (cannot delete the temporary file: " + cleanupError.message() + ")";
        }
        return false;
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw MoveFileExW, MOVEFILE_REPLACE_EXISTING
    if (!MoveFileExW(temporaryPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD win32Error = GetLastError();
        char code[11]{};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(win32Error));
        outError = "Cannot replace the PNG: " + util::path_util::ToUtf8(path) + " (Win32 " + code + ")";
        std::error_code cleanupError;
        std::filesystem::remove(temporaryPath, cleanupError);
        if (cleanupError) {
            outError += " (cannot delete the temporary file: " + cleanupError.message() + ")";
        }
        return false;
    }
    return true;
}

/// @note 既存 .meta の GUID と取込設定を引き継ぎ、Bake に必要な型・色空間・alpha・ミップ・Atlas 端設定を更新する。
bool SaveTextureMeta(const std::filesystem::path& sourcePath, TextureType type,
                     TextureCompression compression, AlphaMode alphaMode,
                     bool mipmaps, std::string& outError)
{
    TextureAsset texture;
    texture.sourcePath = util::path_util::ToUtf8(sourcePath);
    const std::string metaPath = MetaSidecarPath(util::path_util::ToUtf8(sourcePath));
    TexDescSerializer serializer;
    TextureAsset existing;
    const bool hasExistingSettings = util::file_io::Exists(metaPath) && serializer.Load(metaPath, existing);
    texture.settings = hasExistingSettings ? existing.settings : DefaultSettingsForType(type);
    texture.settings.type = type;
    if (!hasExistingSettings) {
        texture.settings.compression = compression;
        texture.settings.maxSize = ATLAS_MAX_SIZE;
    }
    texture.settings.alphaMode = alphaMode;
    texture.settings.mipmaps = mipmaps;
    if (!mipmaps) {
        texture.settings.wrapU = TextureWrap::Clamp;
        texture.settings.wrapV = TextureWrap::Clamp;
        texture.settings.filter = TextureFilter::Bilinear;
    }
    texture.settings.srgb = DefaultSettingsForType(type).srgb;
    if (!serializer.Save(texture, metaPath)) {
        outError = "Cannot write the texture .meta: " + metaPath;
        return false;
    }
    return true;
}

namespace {

/// @brief キャンセル要求が立っているかを返す。
/// @param[in] cancel キャンセルフラグ。null なら常に false。
/// @return キャンセルされていれば true。
bool IsDdsCancelled(const std::atomic<bool>* cancel)
{
    // キャンセル要求を読む。呼ばれるスレッド: DDS を書き出すベイク用のワーカー。フラグを立てるのは別のスレッド (UI を持つメインスレッドなど)。
    // このフラグは「止めてほしい」という合図だけを運び、フラグの前後で他のデータを受け渡さない。そのため relaxed (原子性だけ必要で、順序は要らない) で足りる。
    // 立ったのがすぐ見えなくても、次の確認 (次のミップ・次のタイル) で止まるだけで害は無い。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    return cancel && cancel->load(std::memory_order_relaxed);
}

/// @brief ミップ列を DirectXTex のミップチェーンへ詰める。
/// @param[in] levels 書き出すミップ列。
/// @param[in] width 0 段目の幅。
/// @param[in] height 0 段目の高さ。
/// @param[in] cancel キャンセルフラグ。null なら見ない。
/// @param[out] chain 詰め先のミップチェーン。
/// @param[out] outError 失敗理由。
/// @return 詰められたら true。
bool FillDdsMipChain(const std::vector<FlipbookMipLevel>& levels, std::uint32_t width, std::uint32_t height,
                     const std::atomic<bool>* cancel, DirectX::ScratchImage& chain, std::string& outError)
{
    // ミップ列を DirectXTex の形式へコピーする。呼ばれるスレッド: SaveFlipbookDds を呼んだスレッド (ベイクのワーカー)。
    // levels と chain はこの呼び出しの間、呼び出し側のスレッドだけが持つのでロックは要らない。共有しているのは cancel フラグだけで、ミップ 1 段ごとに確認する。
    if (FAILED(chain.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, levels.size()))) {
        outError = "Cannot allocate the DDS output buffer.";
        return false;
    }
    for (std::size_t level = 0; level < levels.size(); ++level) {
        if (IsDdsCancelled(cancel)) {
            outError = "Canceled.";
            return false;
        }
        const DirectX::Image* image = chain.GetImage(level, 0, 0);
        const FlipbookMipLevel& source = levels[level];
        const std::size_t sourcePitch = static_cast<std::size_t>(source.width) * 4;
        for (std::uint32_t y = 0; y < source.height; ++y) {
            std::memcpy(image->pixels + static_cast<std::size_t>(y) * image->rowPitch,
                        source.rgba.data() + static_cast<std::size_t>(y) * sourcePitch, sourcePitch);
        }
    }
    return true;
}

/// @brief BC 圧縮の入力一式 (ミップチェーン・形式・タイル寸法・キャンセル・ログ用パス)。
struct DdsCompressRequest {
    const DirectX::ScratchImage* chain = nullptr; ///< 圧縮前のミップチェーン。
    DXGI_FORMAT format = DXGI_FORMAT_BC7_UNORM; ///< 圧縮後の形式。
    DirectX::TEX_COMPRESS_FLAGS flags = DirectX::TEX_COMPRESS_DEFAULT; ///< 圧縮フラグ。
    std::uint32_t tileWidth = 0; ///< 0 段目のコマの幅。
    std::uint32_t tileHeight = 0; ///< 0 段目のコマの高さ。
    const std::atomic<bool>* cancel = nullptr; ///< キャンセルフラグ。
    const std::filesystem::path* path = nullptr; ///< エラー文に出す出力パス。
};

/// @brief ミップチェーンをタイル単位に BC 圧縮する。タイルごとにキャンセルを受け付ける。
/// @param[in] request 圧縮の入力一式。
/// @param[out] compressed 圧縮後のミップチェーン。
/// @param[out] outError 失敗理由。
/// @return 圧縮できたら true。
bool CompressDdsByTiles(const DdsCompressRequest& request, DirectX::ScratchImage& compressed,
                        std::string& outError)
{
    // ミップチェーンをタイルごとに BC 圧縮する。呼ばれるスレッド: SaveFlipbookDds を呼んだスレッド (ベイクのワーカー)。
    // ここは 1 本のスレッドで順に圧縮する。タイルごとに cancel を確認するのは、DirectXTex::Compress が 1 回で数秒かかる巨大な画像でも、停止要求から短い時間で戻れるようにするため。
    // 戻るときは途中まで書いた compressed を呼び出し側が捨てる (中途半端な結果は誰にも渡らない)。
    const DirectX::ScratchImage& chain = *request.chain;
    const DirectX::TexMetadata& metadata = chain.GetMetadata();
    if (FAILED(compressed.Initialize2D(request.format, metadata.width, metadata.height, 1, metadata.mipLevels))) {
        outError = "Cannot allocate the DDS compression buffer.";
        return false;
    }
    // BC の各 4x4 ブロックは独立している。タイル単位に圧縮するとキャンセルを
    // 1 枚の巨大な DirectXTex::Compress が終わる前に受け付けられる。
    for (std::size_t level = 0; level < metadata.mipLevels; ++level) {
        const DirectX::Image* source = chain.GetImage(level, 0, 0);
        const DirectX::Image* destination = compressed.GetImage(level, 0, 0);
        const std::uint32_t mipTileWidth = request.tileWidth >> level;
        const std::uint32_t mipTileHeight = request.tileHeight >> level;
        for (std::uint32_t y = 0; y < source->height; y += mipTileHeight) {
            for (std::uint32_t x = 0; x < source->width; x += mipTileWidth) {
                if (IsDdsCancelled(request.cancel)) {
                    outError = "Canceled.";
                    return false;
                }
                DirectX::Image tileImage{};
                tileImage.width = mipTileWidth;
                tileImage.height = mipTileHeight;
                tileImage.format = DXGI_FORMAT_R8G8B8A8_UNORM;
                tileImage.rowPitch = source->rowPitch;
                tileImage.slicePitch = source->rowPitch * mipTileHeight;
                tileImage.pixels = source->pixels + static_cast<std::size_t>(y) * source->rowPitch + x * 4;
                DirectX::ScratchImage tileCompressed;
                if (FAILED(DirectX::Compress(tileImage, request.format, request.flags,
                                             DirectX::TEX_THRESHOLD_DEFAULT, tileCompressed))) {
                    outError = "Cannot compress the DDS tile: " + request.path->string();
                    return false;
                }
                const DirectX::Image* tileOutput = tileCompressed.GetImage(0, 0, 0);
                const std::size_t blockRows = mipTileHeight / 4;
                const std::size_t rowBytes = static_cast<std::size_t>(mipTileWidth / 4) * 16;
                for (std::size_t row = 0; row < blockRows; ++row) {
                    std::memcpy(destination->pixels + (y / 4 + row) * destination->rowPitch
                                    + static_cast<std::size_t>(x / 4) * 16,
                                tileOutput->pixels + row * tileOutput->rowPitch, rowBytes);
                }
            }
        }
    }
    return true;
}

/// @brief ミップチェーンを BC5 / BC7 へ圧縮する。キャンセル可能でタイルが 4 以上に割れるときだけタイル単位にする。
/// @param[in] chain 圧縮前のミップチェーン。
/// @param[in] layout 0 段目の寸法とコマの寸法。
/// @param[in] options 圧縮方式とキャンセルフラグ (圧縮方式は None 以外)。
/// @param[in] path エラー文に出す出力パス。
/// @param[out] compressed 圧縮後のミップチェーン。
/// @param[out] outError 失敗理由。
/// @return 圧縮できたら true。
bool CompressDdsChain(const DirectX::ScratchImage& chain, const FlipbookAtlasSize& layout,
                      const FlipbookDdsOptions& options, const std::filesystem::path& path,
                      DirectX::ScratchImage& compressed, std::string& outError)
{
    const DXGI_FORMAT format =
        options.compression == FlipbookDdsCompression::BC5 ? DXGI_FORMAT_BC5_UNORM : DXGI_FORMAT_BC7_UNORM;
    const DirectX::TEX_COMPRESS_FLAGS flags = options.compression == FlipbookDdsCompression::BC7
        ? DirectX::TEX_COMPRESS_BC7_QUICK : DirectX::TEX_COMPRESS_DEFAULT;
    if (options.cancel == nullptr || layout.tileWidth < 4 || layout.tileHeight < 4
        || layout.width % layout.tileWidth != 0 || layout.height % layout.tileHeight != 0) {
        if (FAILED(DirectX::Compress(chain.GetImages(), chain.GetImageCount(), chain.GetMetadata(), format, flags,
                                     DirectX::TEX_THRESHOLD_DEFAULT, compressed))) {
            outError = "Cannot compress the DDS: " + path.string();
            return false;
        }
        return true;
    }
    const DdsCompressRequest request{ &chain, format, flags, layout.tileWidth, layout.tileHeight,
                                      options.cancel, &path };
    return CompressDdsByTiles(request, compressed, outError);
}

} // namespace

bool SaveFlipbookDds(const std::filesystem::path& path, const FlipbookAtlasSize& layout,
                     std::span<const std::uint8_t> pixels, const FlipbookDdsOptions& options,
                     std::string& outError)
{
    // DDS を書き出す入口。呼ばれるスレッド: ベイクのワーカー (FluidBaker / VolumeFlipbookBaker のエンコード用スレッド)。
    // options.cancel は呼び出し側 (メインスレッドの UI) が立てるフラグを指す。ここでは読み取るだけで、書き換えない。
    // 各段階 (ミップ生成の前後・コピー・圧縮) の境目で確認するので、停止要求を出してから戻るまでは最大でも 1 段階ぶん。
    const std::atomic<bool>* cancel = options.cancel;
    if (IsDdsCancelled(cancel)) {
        outError = "Canceled.";
        return false;
    }
    const std::vector<FlipbookMipLevel> levels = BuildFlipbookMips(
        pixels, layout.width, layout.height, layout.tileWidth, layout.tileHeight, options.content);
    if (IsDdsCancelled(cancel)) {
        outError = "Canceled.";
        return false;
    }
    if (levels.empty()) {
        outError = "Not enough pixels to write to the DDS: " + path.string();
        return false;
    }
    DirectX::ScratchImage chain;
    if (!FillDdsMipChain(levels, layout.width, layout.height, cancel, chain, outError)) {
        return false;
    }

    const DirectX::ScratchImage* output = &chain;
    DirectX::ScratchImage compressed;
    FlipbookDdsOptions effective = options;
    if (layout.width % 4 != 0 || layout.height % 4 != 0) {
        effective.compression = FlipbookDdsCompression::None;
    }
    if (effective.compression != FlipbookDdsCompression::None) {
        if (!CompressDdsChain(chain, layout, effective, path, compressed, outError)) {
            return false;
        }
        output = &compressed;
    }
    if (IsDdsCancelled(cancel)) {
        outError = "Canceled.";
        return false;
    }
    if (FAILED(DirectX::SaveToDDSFile(output->GetImages(), output->GetImageCount(), output->GetMetadata(),
                                      DirectX::DDS_FLAGS_NONE, path.wstring().c_str()))) {
        outError = "Cannot write the DDS: " + path.string();
        return false;
    }
    return true;
}

bool SaveFlipbookMeta(const std::filesystem::path& sourcePath, TextureType type, TextureCompression compression,
                      AlphaMode alphaMode, std::string& outError)
{
    TextureAsset texture;
    texture.sourcePath = sourcePath.string();
    texture.settings = DefaultSettingsForType(type);
    texture.settings.compression = compression;
    texture.settings.alphaMode = alphaMode;
    texture.settings.mipmaps = true;
    texture.settings.maxSize = ATLAS_MAX_SIZE;
    texture.settings.wrapU = TextureWrap::Clamp;
    texture.settings.wrapV = TextureWrap::Clamp;
    texture.settings.filter = TextureFilter::Trilinear;
    if (GetTextureTypeTraits(type).ldrLinearData) {
        texture.settings.srgb = false;
    }

    const std::string metaPath = MetaSidecarPath(sourcePath.string());
    TexDescSerializer serializer;
    if (!serializer.Save(texture, metaPath)) {
        outError = "Cannot write the texture .meta: " + metaPath;
        return false;
    }
    return true;
}

} // namespace fbzz::asset::detail
