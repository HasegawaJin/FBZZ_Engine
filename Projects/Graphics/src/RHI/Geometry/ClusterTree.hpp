/// @file    ClusterTree.hpp
/// @brief   三角形を空間で 2 つずつに分けた木を作り、下の枝から順に簡略化してクラスター LOD にする。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include "ClusterSimplifier.hpp"
#include "StaticClusterLod.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace fbzz::renderer::cluster_detail {

/// 最も細かいクラスター (葉) にまとめる三角形の上限。
constexpr size_t CLUSTER_LEAF_TRIANGLES = 192;

/// @brief 三角形をクラスターの木にまとめる。
/// @param[in] source 頂点の位置と、動かせない頂点の印。
/// @param[in] indices 三角形の頂点番号。1 枚以上あり、どれも source.positions の範囲内であること。
/// @param[in,out] output 作ったクラスターの追加先。子は必ず親より前に並ぶ。
/// @return 作れたら true。メモリが足りなければ false で、output は変えない。
/// @note 大きいメッシュは枝ごとに複数のスレッドで作る。どのスレッドが作っても結果は同じになる。
[[nodiscard]] bool BuildClusterTree(const ClusterSource& source, std::span<const uint32_t> indices,
    StaticClusterBuild& output);

} // namespace fbzz::renderer::cluster_detail
