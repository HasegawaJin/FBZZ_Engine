/// @file    InstanceViewData.hpp
/// @brief   InstanceLodCull.cs.hlsl のビュー入力と同じ配置の CPU 側データ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstdint>

namespace fbzz::renderer::instancing {
/// @brief InstanceLodCull.cs.hlsl のビュー入力と同じ配置の CPU 側データ。
struct InstanceView {
    std::array<math::Vector4, 6> planes{}; ///< ワールド空間の視錐台平面。xyz は法線、w は平面定数。
    math::Vector4 cameraProjection{}; ///< xyz はワールド空間のカメラ位置、w は縦方向の射影倍率 [px]。
    math::Vector4 metrics{}; ///< ビュー高さ [px]、近面とカリング距離 [m]、平行投影フラグ。
    math::Vector4 heights{}; ///< LOD ごとの切り替え画面高の比率。
    std::array<uint32_t, 4> counts{}; ///< 配置数、LOD 数、描画部品数、視錐台判定の有効フラグ。
    std::array<uint32_t, 4> firstParts{}; ///< LOD ごとの最初の描画部品の添字。部品がなければ UINT32_MAX。
    math::Vector4 forward{}; ///< xyz はカメラのワールド前方、w は影の投影サイズから LOD を選ぶ倍率。
    math::Vector4 culling{}; ///< 境界余白 [m]、小物カリング閾値、距離判定方式、CPU 遮蔽データの有効フラグ。
    math::Matrix4 terrainViewProjection{}; ///< 地形または影の Hi-Z を作ったビューのワールド空間からクリップ空間への変換。
    std::array<uint32_t, 4> terrainDepth{}; ///< xy は地形または影の Hi-Z 寸法 [px]。影の一括処理では z に詳細保持マスク、w にカスケード数を格納する。
    std::array<uint32_t, 4> vegetation{}; ///< xyz はセル当たりの描画・近距離・影の詳細度上限、w はパーティション済みセル数。
    std::array<uint32_t, 4> shadowViewport{}; ///< 影の深度テクスチャ内の左上 X・Y、領域の一辺 [px]、Reversed-Z フラグ。
    math::Vector4 transition{}; ///< 次の LOD を混ぜ始める画面高の倍率 (1 以下は混ぜない)、描画距離の端で消え始める距離と消え切る距離 [m] (0 は消さない)、使ってよい最も詳細な LOD 番号。
};
static_assert(sizeof(InstanceView) == 336);

} // namespace fbzz::renderer::instancing
