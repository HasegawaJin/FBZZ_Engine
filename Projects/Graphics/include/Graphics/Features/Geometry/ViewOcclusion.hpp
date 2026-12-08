/// @file    ViewOcclusion.hpp
/// @brief   ビューの遮蔽判定の準備と照会。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
struct OcclusionPasses {
    bool meshGBuffer = true;  ///< メッシュの G-Buffer パスでオクルージョンを使うか。
    bool meshForward = true;  ///< メッシュの Forward パスでオクルージョンを使うか。
    bool terrainGBuffer = true;  ///< 地形の G-Buffer パスでオクルージョンを使うか。
    bool terrainForward = true;  ///< 地形の Forward パスでオクルージョンを使うか。
};
/// @note 確定した実行計画の色・深度パスだけを登録する。影・別カメラへ深度を流用しない。
FBZZ_GRAPHICS_API void PrepareViewOcclusion(RenderPassContext& ctx, OcclusionPasses passes = {});
FBZZ_GRAPHICS_API void RasterTerrainOccluders(RenderPassContext& ctx);
/// @return 公開データ、カメラ、カリング方針、パスの上書き設定、資源の世代のいずれかが変われば false。CPU の照会と GPU への転送はともにカリングを省く。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewOcclusionCurrent(const RenderPassContext& ctx);
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewOccluded(const RenderPassContext& ctx, const math::Vector3& center, float radius);
/// @param[in] worldMargin ワールド空間の変形余白 [m]。ローカル AABB へ二重に加えない。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsViewAabbOccluded(const RenderPassContext& ctx, const math::Matrix4& world,
    const math::Vector3& low, const math::Vector3& high, float worldMargin = 0);
}
