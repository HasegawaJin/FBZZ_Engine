/// @file    FzTerrainFormat.hpp
/// @brief   .terrain バイナリ (FZTN) のオンディスクレイアウト定義。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// @note v2 のレイアウト: FzTerrainHeader → layerCount × FZTERRAIN_PATH_LEN (null 終端パス)
///       → 高さ columns × rows 個の float（heightData）→ スプラットの添字 columns × rows × 4 個（splatIndices）
///       → columns × rows × 4 (splatWeights) → holeCount × uint32 (穴セルの添字)。
/// @note v1 はパスと高さの後に columns × rows × layerCount の密な重み
///       (index = (z * columns + x) * layerCount + 層) が続き、穴は無い。
///       v1 を知っているのは移行 (FzTerrainMigration) だけで、読み込み (FzTerrainSerializer) は v2 以降だけを読む。
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#pragma once
#include <cstdint>

namespace fbzz::asset {

/// @brief 書き出す版。読み込みは 2〜3 を受け付ける (v1 は移行ツールが現行版へ書き換える)。
constexpr uint32_t FZTERRAIN_VERSION  = 3;
constexpr uint32_t FZTERRAIN_PATH_LEN = 256;

struct FzTerrainHeader {
    char     magic[4];          ///< 地形データの識別子 "FZTN"。
    uint32_t version; ///< 形式の版番号 FZTERRAIN_VERSION。
    uint32_t columns; ///< 頂点格子の列数。
    uint32_t rows; ///< 頂点格子の行数。
    float    cellSize; ///< 格子の間隔 [m]。
    float    maxHeight; ///< 高さデータ 1.0 に対応する高さ [m]。
    uint32_t chunkSize; ///< チャンクの 1 辺のセル数。
    uint32_t layerCount; ///< マテリアル層の数。
    uint32_t holeCount;         ///< v2 から。v1 では予約領域 (0)
    float    heightBlendDepth;  ///< v2 から。v1 では予約領域 (0)
    uint32_t surfaceVertexCount; ///< v3 は穴の後ろに表面材質パス、ローカル空間の float3 頂点、三角形リストの添字の順で追加する。
    uint32_t surfaceIndexCount; ///< 表面形状の三角形リストのインデックス数。
};
/// @note v1 の _pad[4] を holeCount / heightBlendDepth に割り当てたので大きさは変わらない。
static_assert(sizeof(FzTerrainHeader) == 48, "FzTerrainHeader size mismatch");

} // namespace fbzz::asset
