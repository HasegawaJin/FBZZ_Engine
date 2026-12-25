/// @file    TextureStreamCache.cpp
/// @brief   テクスチャの品質段キャッシュ (.fztc)。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Engine/Asset/Storage/ChunkFile.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <Core/Util/PathUtil.hpp>
#include <filesystem>
#include <thread>

namespace fbzz::asset::texturecache {

namespace {

/// @brief 付帯情報チャンクの中身。
struct CacheMeta {
    uint32_t rulesVersion = kDecodeRulesVersion; ///< デコード規則の版。一致しなければキャッシュは古い。
    uint32_t sourceMipCount = 0; ///< 元画像のミップ数。
    uint32_t sourceWidth = 0; ///< 元画像の幅 [px]。
    uint32_t sourceHeight = 0; ///< 元画像の高さ [px]。
    uint32_t chunkCount = 0; ///< 品質段のチャンクの数。
    uint32_t pixelFormat = 0; ///< 画素形式 (renderer::TexturePixelFormat)。0 は RGBA8 で、形式を持たなかった頃のキャッシュと同じ値。
};
static_assert(sizeof(CacheMeta) == 24, "CacheMeta size mismatch");

/// @brief 64 ビットの FNV-1a。
/// @see http://www.isthe.com/chongo/tech/comp/fnv/index.html «FNV-1a»
uint64_t Fnv1a(const void* bytes, std::size_t size, uint64_t hash = 0xcbf29ce484222325ull)
{
    const auto* p = static_cast<const uint8_t*>(bytes);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= p[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

std::vector<uint8_t> EncodeMip(const renderer::DecodedTextureMips::Mip& mip)
{
    std::vector<uint8_t> bytes(8 + mip.pixels.size());
    std::memcpy(bytes.data(), &mip.width, 4);
    std::memcpy(bytes.data() + 4, &mip.height, 4);
    if (!mip.pixels.empty()) {
        std::memcpy(bytes.data() + 8, mip.pixels.data(), mip.pixels.size());
    }
    return bytes;
}

bool DecodeMip(const std::vector<uint8_t>& bytes, renderer::TexturePixelFormat format, renderer::DecodedTextureMips::Mip& mip)
{
    if (bytes.size() < 8) {
        return false;
    }
    std::memcpy(&mip.width, bytes.data(), 4);
    std::memcpy(&mip.height, bytes.data() + 4, 4);
    const std::size_t expected = renderer::TextureMipBytes(format, mip.width, mip.height);
    if (mip.width == 0 || mip.height == 0 || bytes.size() != 8 + expected) {
        return false;
    }
    mip.pixels.assign(bytes.begin() + 8, bytes.end());
    return true;
}

/// @brief 品質段に対応する、実際に先頭にするミップの番号。
/// @note GPU は BC7 の先頭の段に 4 の倍数の大きさを求める。割り切れない段は、割り切れる 1 つ上の段で代える。
std::size_t FirstMipForQuality(AssetQuality quality, std::size_t mipCount, renderer::TextureExtent top,
                               renderer::TexturePixelFormat format)
{
    std::size_t first = (std::min)(static_cast<std::size_t>(quality), mipCount - 1);
    if (format != renderer::TexturePixelFormat::BC7) {
        return first;
    }
    const auto startsOnBlock = [&](std::size_t level) {
        return (top.width >> level) != 0 && (top.height >> level) != 0
            && (top.width >> level) % renderer::TEXTURE_BLOCK_SIZE == 0
            && (top.height >> level) % renderer::TEXTURE_BLOCK_SIZE == 0;
    };
    while (first > 0 && !startsOnBlock(first)) {
        --first;
    }
    return first;
}

} // namespace

uint64_t MakeSourceStamp(uint64_t sourceSize, int64_t sourceWriteTime,
                         const renderer::TextureMipSettings& settings)
{
    uint64_t hash = Fnv1a(&sourceSize, sizeof(sourceSize));
    hash = Fnv1a(&sourceWriteTime, sizeof(sourceWriteTime), hash);
    hash = Fnv1a(&kDecodeRulesVersion, sizeof(kDecodeRulesVersion), hash);
    const uint8_t flags = (settings.enabled ? 1u : 0u) | (settings.srgb ? 2u : 0u);
    hash = Fnv1a(&flags, sizeof(flags), hash);

    // RGBA8 の世代は圧縮の項目を持たなかった頃と同じ値に保ち、既存のキャッシュを作り直させない。
    if (settings.format == renderer::TexturePixelFormat::RGBA8) {
        return hash;
    }
    const uint8_t compression[] = { static_cast<uint8_t>(settings.format), settings.compressionTolerance };
    return Fnv1a(compression, sizeof(compression), hash);
}

std::string CacheFileName(const std::string& sourcePath)
{
    std::string normalized = sourcePath;
    for (char& c : normalized) {
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    char name[32]{};
    std::snprintf(name, sizeof(name), "%016llx.fztc",
                  static_cast<unsigned long long>(Fnv1a(normalized.data(), normalized.size())));
    return name;
}

renderer::DecodedTextureMips SelectQuality(const renderer::DecodedTextureMips& full, AssetQuality quality)
{
    renderer::DecodedTextureMips result;
    result.sourceWidth = full.sourceWidth;
    result.sourceHeight = full.sourceHeight;
    result.format = full.format;
    if (full.mips.empty()) {
        return result;
    }
    if (full.mips.size() > 1) {
        const std::size_t first = FirstMipForQuality(quality, full.mips.size(), { full.mips[0].width, full.mips[0].height }, full.format);
        result.mips.assign(full.mips.begin() + static_cast<std::ptrdiff_t>(first), full.mips.end());
        return result;
    }
    renderer::DecodedTextureMips::Mip level = full.mips[0];
    for (AssetQuality i = 0; i < quality && (level.width > 1 || level.height > 1); ++i) {
        level = renderer::DownsampleRGBA8Box2x(level);
    }
    result.mips.push_back(std::move(level));
    return result;
}

bool Bake(const std::string& sourcePath, const std::string& cachePath, uint64_t sourceStamp,
          const renderer::TextureMipSettings& settings, uint32_t threadCount, std::stop_token stop, std::string& outError)
{
    renderer::DecodedTextureMips decoded;
    if (!renderer::DecodeTextureFileRGBA8(sourcePath, decoded, &outError)
        || !renderer::PrepareTextureMipmaps(sourcePath, decoded, settings, &outError)) {
        return false;
    }
    if (settings.format == renderer::TexturePixelFormat::BC7
        && !renderer::CompressTextureMips(decoded, settings.compressionTolerance, threadCount, stop, &outError)) {
        return false;
    }
    if (!Write(cachePath, sourceStamp, decoded, LOWEST_QUALITY)) {
        outError = "Failed to write texture stream cache: " + cachePath;
        return false;
    }
    return true;
}

bool BakeDistributionTexture(const std::string& sourcePath, std::string& outError,
                             const std::string& settingsSourcePath)
{
    const auto path = util::path_util::FromUtf8(sourcePath);
    auto extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".png" && extension != ".jpg" && extension != ".jpeg" && extension != ".bmp"
        && extension != ".tga" && extension != ".dds" && extension != ".tif" && extension != ".tiff") {
        return true;
    }
    if (renderer::RequiresNativeTextureUpload(sourcePath)) {
        return true;
    }
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    const auto time = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(path, error);
    if (error) {
        outError = error.message();
        return false;
    }
    const auto settings = renderer::ResolveTextureMipSettings(settingsSourcePath.empty() ? sourcePath : settingsSourcePath);
    // 配布物の書き出しは完了を待つ処理なので、圧縮に全部のコアを使う。
    return Bake(sourcePath, sourcePath + ".fztc", MakeSourceStamp(size, time.time_since_epoch().count(), settings),
                settings, std::thread::hardware_concurrency(), {}, outError);
}

bool Write(const std::string& cachePath, uint64_t sourceStamp,
           const renderer::DecodedTextureMips& full, AssetQuality lowest)
{
    if (full.mips.empty()) {
        FBZZ_LOG_WARN("TextureStreamCache: cache='%s' has no decoded mip data; cache was not published", cachePath.c_str());
        return false;
    }
    ChunkFileWriter writer;
    CacheMeta meta;
    meta.sourceMipCount = static_cast<uint32_t>(full.mips.size());
    meta.sourceWidth = full.sourceWidth;
    meta.sourceHeight = full.sourceHeight;
    meta.pixelFormat = static_cast<uint32_t>(full.format);
    if (full.mips.size() > 1) {
        // ミップ付き: チャンク i = ミップ i。品質段 q は q 番以降を読む。
        meta.chunkCount = static_cast<uint32_t>(full.mips.size());
        for (std::size_t i = 0; i < full.mips.size(); ++i) {
            writer.AddChunk(static_cast<uint32_t>(i), EncodeMip(full.mips[i]));
        }
    } else {
        // 1 段: チャンク q = q 回縮小した 1 段。品質段 q はそのチャンクだけを読む。
        meta.chunkCount = static_cast<uint32_t>(lowest) + 1u;
        renderer::DecodedTextureMips::Mip level = full.mips[0];
        for (uint32_t q = 0; q < meta.chunkCount; ++q) {
            writer.AddChunk(q, EncodeMip(level));
            if (level.width > 1 || level.height > 1) {
                level = renderer::DownsampleRGBA8Box2x(level);
            }
        }
    }
    std::vector<uint8_t> metaBytes(sizeof(CacheMeta));
    std::memcpy(metaBytes.data(), &meta, sizeof(CacheMeta));
    writer.AddChunk(kMetaChunkId, std::move(metaBytes));
    return writer.WriteAtomically(cachePath, kContentKind, sourceStamp);
}

bool ReadQuality(const std::string& cachePath, uint64_t sourceStamp, AssetQuality quality,
                 renderer::DecodedTextureMips& out, uint64_t* outBytesRead, uint32_t maxSize)
{
    ChunkFileReader reader;
    const auto finish = [&](bool ok) {
        if (outBytesRead) {
            *outBytesRead = reader.BytesRead();
        }
        return ok;
    };
    if (!reader.Open(cachePath)) {
        return finish(false);
    }
    if (reader.Header().contentKind != kContentKind || reader.Header().sourceStamp != sourceStamp) {
        return finish(false);
    }

    std::vector<uint8_t> bytes;
    CacheMeta meta;
    if (!reader.ReadChunk(kMetaChunkId, bytes) || bytes.size() != sizeof(CacheMeta)) {
        return finish(false);
    }
    std::memcpy(&meta, bytes.data(), sizeof(CacheMeta));
    if (meta.rulesVersion != kDecodeRulesVersion || meta.chunkCount == 0
        || meta.pixelFormat > static_cast<uint32_t>(renderer::TexturePixelFormat::BC7)) {
        return finish(false);
    }

    out.mips.clear();
    out.sourceWidth = meta.sourceWidth;
    out.sourceHeight = meta.sourceHeight;
    out.format = static_cast<renderer::TexturePixelFormat>(meta.pixelFormat);
    // 今の設定で読み込んだときの 0 段目の大きさ。以後の段は、縦横が半分ずつになる。
    const renderer::TextureExtent top = renderer::FitTextureExtent({ meta.sourceWidth, meta.sourceHeight }, maxSize);
    uint32_t first = 0;
    uint32_t last = 0;
    if (meta.sourceMipCount > 1) {
        first = static_cast<uint32_t>(FirstMipForQuality(quality, meta.chunkCount, top, out.format));
        last = meta.chunkCount - 1;
    } else {
        // キャッシュが持つ段より低い品質を求められたら、そのときは元画像から作り直させる。
        if (quality >= meta.chunkCount) {
            return finish(false);
        }
        first = last = quality;
    }
    for (uint32_t id = first; id <= last; ++id) {
        renderer::DecodedTextureMips::Mip mip;
        if (!reader.ReadChunk(id, bytes) || !DecodeMip(bytes, out.format, mip)) {
            out.mips.clear();
            return finish(false);
        }
        // 大きさが合わない段は、別の最大辺で縮めたか、最大辺が読み込みに効く前に作ったもの。元画像から作り直させる。
        if (mip.width != (std::max)(top.width >> id, 1u) || mip.height != (std::max)(top.height >> id, 1u)) {
            out.mips.clear();
            return finish(false);
        }
        out.mips.push_back(std::move(mip));
    }
    return finish(true);
}

} // namespace fbzz::asset::texturecache
