/// @file    RenderVisibility.hpp
/// @brief   Scene に依存しないビュー単位の可視性判定。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#pragma once
#include <Graphics/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::math { struct Frustum; }

namespace fbzz::renderer {

/// @brief 可視性と影の判定で使うワールド空間の境界球。
struct WorldBounds {
    math::Vector3 center; ///< ワールド空間での球の中心。
    float radius; ///< 球の半径 [ワールド単位]。0 以下なら境界は未確定。
};

/// @brief 距離・極小物・視錐台の判定 (EvaluateVisibility) が読む、ビューの値の組。
/// @note 位置・向き・射影の値は見え方なので描くカメラ、frustum は見えるかなので判定ビュー (RenderCullingView) の錐台を入れる。
/// @see Docs/design/view-culling.md
struct RenderVisibilityQuery {
    math::Vector3 position{};  ///< 描くカメラのワールド位置。
    math::Vector3 forward{ 0.0f, 0.0f, 1.0f };  ///< 描くカメラの前方向 (ワールド空間)。
    /// @note 非所有。判定中は有効であること。nullptr は視錐台判定なし。
    const math::Frustum* frustum = nullptr;
    float projectionScaleY = 0.0f;  ///< 射影行列がビュー空間の Y に掛ける係数の絶対値。0 なら小物カリングは行わない。
    float smallObjectScreenHeight = 0.0f;  ///< 球の画面上の大きさ (半径 × projectionScaleY / 距離) がこの値未満なら小物としてカリングする。0 で無効。
    bool distanceSpherical = true;  ///< 距離判定を球面距離で行うか (false なら前方距離)。
    bool orthographic = false;  ///< 正射影カメラか。
};

struct RenderCullingItem {
    /// @note ワールド空間の球。余白は抽出側で半径へ加算済み。
    math::Vector3 center{};
    /// @note 0 以下は境界未確定。可視性判定では安全側に倒して描く。
    float radius = 0.0f;
    /// @note レイヤー別設定を解決済みの距離 [m]。0 以下は距離制限なし。
    float maxDrawDistance = 0.0f;
};

enum class VisibilityResult {
    VISIBLE,
    DISTANCE_CULLED,
    SMALL_OBJECT_CULLED,
    FRUSTUM_CULLED,
};

/// @note 距離、極小、視錐台の順で最初の除外理由を返す。統計は呼び出し側が加算する。
[[nodiscard]] FBZZ_GRAPHICS_API VisibilityResult EvaluateVisibility(
    const RenderVisibilityQuery& view, const RenderCullingItem& item);

/// @note 距離制限だけを評価する。半径未確定でも距離判定する既存の補助パス用。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsWithinDrawDistance(
    const RenderVisibilityQuery& view, const RenderCullingItem& item);

} // namespace fbzz::renderer
