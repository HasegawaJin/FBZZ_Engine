/// @file    TransientDrawBuffers.hpp
/// @brief   一時シーンの描画で拡張した配置・粒子・スキニングの貸出プールを元に戻す。
/// @author  Hasegawa Jin
/// @date    2026-12-13
#pragma once
#include <Graphics/Api.hpp>

namespace fbzz::renderer {
class ResourceManager;

/// @brief 描画スレッド上で一時実行の直前の貸出容量を記録する。
/// @param[in,out] resources 実行元の管理器。各プールは既存のバッファを引き続き再利用する。
FBZZ_GRAPHICS_API void BeginTransientDrawBuffers(ResourceManager& resources);

/// @brief 提出済みの描画を終えた後、同じ描画スレッドで一時実行分を返す。
/// @param[in,out] resources 開始時に渡した管理器。
FBZZ_GRAPHICS_API void EndTransientDrawBuffers(ResourceManager& resources);
} // namespace fbzz::renderer
