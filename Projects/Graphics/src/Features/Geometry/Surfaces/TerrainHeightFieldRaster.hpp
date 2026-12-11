/// @file    TerrainHeightFieldRaster.hpp
/// @brief   証明済みの地形の高さ場を、遮蔽カリング用の深度バッファへ箱として描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/ViewVisibility.hpp>

namespace fbzz::renderer {


/// @brief 証明済みの高さ場を遮蔽カリング用の深度バッファへ列の箱として描く。
/// @note 連続した高さ場の上から列内へ入るレイは、列より手前で実表面を横切る。穴・段差・near 交差は証明しない。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Conservative bounds must enclose the represented surface.
/// @param[in,out] visibility 描画の文脈。occlusionCuller へ描き、renderInputs の地形と camera を読む。
/// @return 高さ場として描けた (または視点が高さ場の遥か上で描く必要がない) なら true。証明できなければ false で、呼び出し側が実形状の三角形へ戻す。
bool RasterTerrainHeightField(const ViewVisibility& visibility);

} // namespace fbzz::renderer
