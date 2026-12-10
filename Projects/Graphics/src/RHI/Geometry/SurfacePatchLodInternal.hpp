/// @file    SurfacePatchLodInternal.hpp
/// @brief   連続面パッチ LOD の選択・キャッシュ・インデックス生成が共有する、src 内部だけの定数と宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace fbzz::renderer::surface_patch_detail {

/// 四分木 (正方形を 4 つに分ける操作を繰り返す構造) の深さの上限は 10、パッチ数の上限は 16384。
/// ALL_EDGES は 4 辺ぶんのビット (0b1111)。STRIP_CUT は三角形ストリップ (1 つ前の 2 頂点を使い回す三角形列) を切るための特別な値。
/// 選択結果のキャッシュは 8 件・合計 16384 パッチまで。署名 (キャッシュの一致判定に使う数値列) は 80 語まで。
inline constexpr uint8_t ALL_EDGES = 15;
inline constexpr uint32_t STRIP_CUT = 0xFFFFFFFFu;
inline constexpr size_t MAX_CACHED_SELECTIONS = 8;
inline constexpr size_t MAX_CACHED_PATCHES = 16384;
inline constexpr size_t SELECTION_SIGNATURE_CAPACITY = 80;

/// パッチ選択の入力 (面・設定・ビュー) をすべて数値の並びにした「署名」。同じ署名なら、同じ選択結果を再利用できる。
struct SelectionSignature {
    std::array<uint32_t, SELECTION_SIGNATURE_CAPACITY> words{};
    uint32_t size = 0;  ///< 使用中のワード数。
};

/// 1 パッチあたりのセル数が、2 以上 256 以下の 2 のべき乗かを返す (2 のべき乗なら、隣のパッチと辺を揃えやすい)。
bool ValidResolution(uint32_t cells);

/// 選択結果を決める入力値を、すべて署名にまとめる。視錐台 (カメラに見える範囲) の 6 平面も含める。
SelectionSignature MakeSelectionSignature(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view);

/// 選択結果をキャッシュしてよい入力か。入力が正しく、丸めモードが有効で、視錐台の平面が有限であること。
bool CacheableInput(const SurfacePatchSurface& surface, const SurfacePatchLodSettings& settings,
    const SurfacePatchView& view);

} // namespace fbzz::renderer::surface_patch_detail
