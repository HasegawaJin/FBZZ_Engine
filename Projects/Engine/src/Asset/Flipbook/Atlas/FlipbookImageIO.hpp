/// @file    FlipbookImageIO.hpp
/// @brief   生成系アセット (Flipbook / MV / 手続きテクスチャ) が共有する PNG と .meta の書き出し。
/// @author  Hasegawa Jin
/// @date    2026-09-11

/// @note DirectXTex に依存する実装詳細で、Engine の公開 API にする理由が無いため src 内に閉じる。
/// @note 生成器が共通で使う画像の読み書きをここに集約する。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Asset/Flipbook/Atlas/FlipbookMips.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace fbzz::asset::detail {

/// @note baseName, baseName_001, ... の順に、どの suffix とも衝突しないベースパスを探す。
/// @note 見つからなければ空のパスを返す。
[[nodiscard]] FBZZ_ENGINE_API std::filesystem::path FindAvailableBase(
    const std::filesystem::path& directory, std::string_view baseName,
    std::initializer_list<std::string_view> suffixes);

/// @note rowPitch = 0 は width * 4 (詰めて並んでいる) とみなす。
[[nodiscard]] FBZZ_ENGINE_API bool SavePngRgba8(const std::filesystem::path& path, std::uint32_t width,
                                std::uint32_t height, std::span<const std::uint8_t> pixels,
                                std::string& outError, std::size_t rowPitch = 0);

/// @note mip を持たないテクスチャは Clamp / Bilinear にする (Atlas では隣のコマが滲むため)。
/// @note Data / Normal は sRGB 変換を必ず切る。
[[nodiscard]] FBZZ_ENGINE_API bool SaveTextureMeta(const std::filesystem::path& sourcePath, TextureType type,
                                   TextureCompression compression, AlphaMode alphaMode,
                                   bool mipmaps, std::string& outError);

enum class FlipbookDdsCompression : std::uint8_t { BC7, BC5, None };

/// @brief DDS へ書くアトラスの寸法 (全体とコマ)。
struct FlipbookAtlasSize {
    std::uint32_t width = 0; ///< アトラス全体の幅 [px]。
    std::uint32_t height = 0; ///< アトラス全体の高さ [px]。
    std::uint32_t tileWidth = 0; ///< コマ 1 枚の幅 [px]。
    std::uint32_t tileHeight = 0; ///< コマ 1 枚の高さ [px]。
};

/// @brief DDS 書き出しの任意設定 (ミップの作り方・圧縮・キャンセル)。
struct FlipbookDdsOptions {
    FlipbookMipContent content = FlipbookMipContent::Plain; ///< ミップを作るときの画素の意味。
    FlipbookDdsCompression compression = FlipbookDdsCompression::BC7; ///< 圧縮方式。
    const std::atomic<bool>* cancel = nullptr; ///< キャンセルフラグ。null ならキャンセル不可でタイル圧縮もしない。
};

/// @note コマを跨がないミップ (BuildFlipbookMips) 付きの DDS。PNG は 1 段しか読まれないので、
/// @note 実行時に使うフリップブックはこちらを参照させる。BC7 は «速い» モードで圧縮する。
/// @note 0 段目の寸法が 4 の倍数でなければ BC 圧縮はできないので無圧縮で書く。
/// @param[in] path 書き出す DDS のパス。
/// @param[in] layout アトラスとコマの寸法。
/// @param[in] pixels RGBA8 の画素。
/// @param[in] options ミップの作り方・圧縮・キャンセル。
/// @param[out] outError 失敗理由。
[[nodiscard]] FBZZ_ENGINE_API bool SaveFlipbookDds(const std::filesystem::path& path, const FlipbookAtlasSize& layout,
                                   std::span<const std::uint8_t> pixels, const FlipbookDdsOptions& options,
                                   std::string& outError);

/// @note ミップ付きフリップブックの .meta。ラップは Clamp (Atlas の端のコマが反対側から滲まないように)。
[[nodiscard]] FBZZ_ENGINE_API bool SaveFlipbookMeta(const std::filesystem::path& sourcePath, TextureType type,
                                    TextureCompression compression, AlphaMode alphaMode, std::string& outError);

} // namespace fbzz::asset::detail
