/// @file    TextureMemoryEstimate.hpp
/// @brief   画素を展開せずに、テクスチャが GPU で使う量を見積もる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <cstdint>
#include <string>

namespace fbzz::renderer {

/// @brief 画像ファイルのヘッダーから分かる大きさと持ち方。
struct TextureFileShape {
    std::uint32_t width = 0; ///< 0 段目の幅 [px]。
    std::uint32_t height = 0; ///< 0 段目の高さ [px]。
    std::uint32_t mipLevels = 1; ///< ファイルが持つミップの段数。
    bool automaticMips = false; ///< 読み込むときにミップを作れる形式なら true。
    std::uint64_t nativeBytes = 0; ///< ファイルの形式のまま GPU へ載せるキューブマップの、全段・全面の量 [byte]。RGBA8 に展開する画像では 0。
    std::string nativeFormat; ///< nativeBytes があるキューブマップの画素形式の表示名。
};

/// @brief 全てのミップを GPU に載せたときの見積もり。
struct TextureMemoryEstimate {
    TextureExtent extent; ///< GPU に載せる 0 段目の大きさ。設定の最大辺を超える画像では、縮めた後の大きさ。
    std::uint64_t bytes = 0; ///< 画素の量 [byte]。D3D12 が配置をそろえるための余白は含まない。
    std::uint32_t mipLevels = 1; ///< 載せるミップの段数。
    std::string format; ///< GPU 上の画素形式の表示名 (`RGBA8`、`BC7` など)。
};

/// @brief 画像ファイルのヘッダーだけを読む。
/// @param[in] path 画像の絶対パス (UTF-8)。
/// @param[out] out 読んだ大きさと持ち方。失敗時は変更しない。
/// @param[out] outError 失敗の理由 (null 可)。
/// @return 読めない・対応していない形式なら false。
/// @note スレッドセーフ。COM 未初期化のスレッドでは、呼び出しの間だけ初期化する (WIC のため)。
[[nodiscard]] FBZZ_GRAPHICS_API bool ReadTextureFileShape(const std::string& path, TextureFileShape& out, std::string* outError = nullptr);

/// @brief 読み込み側と同じ規則で、GPU に載せたときの量を見積もる。
/// @param[in] shape ReadTextureFileShape で読んだ持ち方。
/// @param[in] settings 最大辺・ミップ生成・圧縮の設定。
/// @note DecodeTextureFileRGBA8・PrepareTextureMipmaps・CompressTextureMips を順に通した結果の大きさと一致する。
[[nodiscard]] FBZZ_GRAPHICS_API TextureMemoryEstimate EstimateTextureMemory(const TextureFileShape& shape, const TextureMipSettings& settings);

} // namespace fbzz::renderer
