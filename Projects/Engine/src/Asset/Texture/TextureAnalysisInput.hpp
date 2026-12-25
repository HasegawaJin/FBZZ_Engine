/// @file    TextureAnalysisInput.hpp
/// @brief   テクスチャ解析が共通で使う原寸の RGBA 画像と入力メタデータ。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <DirectXTex.h>
#include <string>

namespace fbzz::asset::detail {

struct TextureAnalysisInput {
    DirectX::ScratchImage image; ///< 入力の先頭画像を RGBA32F に変換した解析用画素。
    DirectX::TexMetadata sourceMetadata{}; ///< 変換前の形式、寸法、アルファモード。
    std::string sourcePath; ///< .tex 等の参照を解決した画像ファイルのパス。
};

/// @brief 画像参照を解決し、先頭画像を解析用の原寸 RGBA32F へ変換する。
/// @param[in] sourcePath DDS、TGA、WIC 対応画像、またはその画像への参照。
/// @param[out] output 読み込みと変換に成功した場合に置き換える。
/// @return 失敗理由。成功時は空文字列。
/// @note 画素は保存された値を 0..1 にしたもの。PNG の sRGB の印や DDS の _SRGB 形式による色の変換はしない。
[[nodiscard]] std::string ReadTextureAnalysisInput(const std::string& sourcePath, TextureAnalysisInput& output);

} // namespace fbzz::asset::detail
