/// @file    WaterSurfaceCluster.hpp
/// @brief   水面メッシュのクラスター階層 (LOD 選択用の境界と誤差) と、その生成関数。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 生成は RHI の StaticClusterLod.cpp が行い、描画側 (Features) と入力型 (Frame の RenderWaterInput) が結果を読む。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Geometry/WaterVertex.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer {

/// @note 最も細かい元形状の境界を格納する。子孫は後順のクラスター配列内で連続する。
struct WaterSurfaceCluster {
    math::Vector3 boundsMin; ///< 最も細かい元形状を囲うローカル最小点 [m]。
    math::Vector3 boundsMax; ///< 最も細かい元形状を囲うローカル最大点 [m]。
    float error = 0.0f; ///< このクラスターを簡略化したときの幾何誤差 [ローカル単位]。
    uint32_t firstDescendant = 0; ///< 後順に格納したクラスター配列内の最初の子孫の添字。
    uint32_t startIndex = 0; ///< 生成した共有インデックス列内の開始位置 [要素]。
    uint32_t indexCount = 0; ///< startIndex から描画するインデックス数。
};

/// @note インデックス範囲は生成したインデックス列を基準とする。保護頂点に接する辺と面の接続は全て維持する。
[[nodiscard]] FBZZ_GRAPHICS_API bool BuildWaterSurfaceClusters(std::span<const WaterVertex> vertices,
    std::span<const uint32_t> indices, std::span<const uint8_t> protectedVertices,
    std::vector<WaterSurfaceCluster>& outClusters, std::vector<uint32_t>& outIndices);

} // namespace fbzz::renderer
