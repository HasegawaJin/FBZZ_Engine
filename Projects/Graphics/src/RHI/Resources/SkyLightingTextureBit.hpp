/// @file    SkyLightingTextureBit.hpp
/// @brief   空の照明テクスチャを通常のテクスチャと見分けるハンドル添字の印。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager の登録簿 (Get / Release) と生成 (Textures().RegisterSkyLighting) が同じ値を共有する。
#pragma once
#include <cstdint>

namespace fbzz::renderer {

/// @brief 通常のテクスチャを引くたびにロックを取らないよう、空の照明だけ別の添字空間を使うための印。
inline constexpr uint32_t SKY_LIGHTING_TEXTURE_BIT = 1u << 31;

} // namespace fbzz::renderer
