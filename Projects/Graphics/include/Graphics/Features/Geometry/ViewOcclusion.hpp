/// @file    ViewOcclusion.hpp
/// @brief   ビューの遮蔽判定の準備と照会。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
namespace fbzz::renderer {
struct OcclusionPasses {
    bool meshGBuffer = true;  ///< メッシュの G-Buffer パスでオクルージョンを使うか。
    bool meshForward = true;  ///< メッシュの Forward パスでオクルージョンを使うか。
    bool terrainGBuffer = true;  ///< 地形の G-Buffer パスでオクルージョンを使うか。
    bool terrainForward = true;  ///< 地形の Forward パスでオクルージョンを使うか。
};
/// @note 確定した実行計画の色・深度パスだけを登録する。影・別カメラへ深度を流用しない。
FBZZ_GRAPHICS_API void PrepareViewOcclusion(RenderViewInputs& ctx, OcclusionPasses passes = {});
FBZZ_GRAPHICS_API void RasterTerrainOccluders(const RenderViewInputs& ctx);
/// @param[in] view このビューの可視性の部品の束。
/// @return 公開データ、カメラ、カリング方針、パスの上書き設定、資源の世代のいずれかが変われば false。CPU の照会と GPU への転送はともにカリングを省く。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewOcclusionCurrent(const ViewVisibility& view);
/// @param[in] view このビューの可視性の部品の束。
/// @param[in] center 球の中心 (ワールド空間)。
/// @param[in] radius 球の半径 [m]。
/// @return 球が手前の不透明な面に完全に隠れていれば true。遮蔽の深度が使えない状態では false。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewOccluded(const ViewVisibility& view, const math::Vector3& center, float radius);
/// @param[in] view このビューの可視性の部品の束。
/// @param[in] world ローカル空間の箱をワールドへ写す行列。
/// @param[in] low 箱の最小の角 (ローカル空間)。
/// @param[in] high 箱の最大の角 (ローカル空間)。
/// @param[in] worldMargin ワールド空間の変形余白 [m]。ローカル AABB へ二重に加えない。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewAabbOccluded(const ViewVisibility& view, const math::Matrix4& world,
    const math::Vector3& low, const math::Vector3& high, float worldMargin = 0);
}
