/// @file    RenderCullingView.hpp
/// @brief   判定ビュー: 「見えるか」(視錐台・遮蔽) を決めるカメラの値を、ビューごとに 1 回だけ組み立てたもの。
/// @author  Hasegawa Jin
/// @date    2026-12-11
///
/// @note 規則: 見えるか (視錐台・CPU/GPU の遮蔽) は判定ビュー、見え方 (LOD・距離・極小物・描画の行列) は描くカメラ (RenderPassBinding::camera)。
/// @note 通常のビューは描くカメラから、Scene View の Game Camera Culling は検証用の別カメラから組み立てる。差はこの値だけに出し、パスは分岐しない。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <optional>

namespace fbzz::renderer {

class Camera;

/// @brief 判定ビュー。遮蔽深度・Hi-Z・GPU の判定 (メッシュ・インスタンス・クラスター)・CPU の視錐台判定が共通に読む、判定のカメラの値。
/// @note 組み立ては MakeRenderCullingView だけが行う (RenderSystem のビューの組み立てと、撮影用の入力の複製)。毎フレーム変わるので計画 (Plan) の部品にはしない。
/// @see Docs/design/view-culling.md
struct RenderCullingView {
    const Camera* camera = nullptr; ///< 判定のカメラを指す借用ポインター。null なら組み立てていないビューで、遮蔽を準備しない。
    float jitterNdcX = 0.0f; ///< 判定の射影へ加える TAA ジッターの X [NDC]。描くカメラで判定するときは描画と同じ値、別カメラでは 0。
    float jitterNdcY = 0.0f; ///< 判定の射影へ加える TAA ジッターの Y [NDC]。jitterNdcX と同じ決め方。
    math::Matrix4 viewProjection{}; ///< ワールド座標を判定のクリップ座標へ移す行列 (ジッター込み)。遮蔽深度と Hi-Z を作る行列で、Hi-Z を読む判定もすべてこれで投影する。
    std::optional<math::Frustum> frustum; ///< 視錐台判定に使うワールド空間の錐台 (ジッターなし)。nullopt なら視錐台で落とさない。
    math::Vector3 position{}; ///< 判定のカメラのワールド位置 [m]。遮蔽物の手前側の深さの見積もりに使う。
    math::Vector3 forward{0.0f, 0.0f, 1.0f}; ///< 判定のカメラの前方向 (ワールド空間の単位ベクトル)。
    float nearPlane = 0.0f; ///< 判定のカメラの近クリップ距離 [m]。
    float projectionScaleY = 0.0f; ///< 判定の射影行列がビュー空間の Y に掛ける係数の絶対値 (1/tan(fovY/2))。遮蔽物の画面上の大きさの見積もりに使う。
    bool orthographic = false; ///< 判定のカメラが平行投影か。
    bool terrainOccluders = true; ///< 地形を遮蔽物に載せるか。地形の遮蔽深度は描くカメラの視点で組むので、別カメラで判定するときは false。
};

/// @brief 1 つのビューの判定ビューを組み立てる。
/// @param[in] drawCamera ビューを描くカメラ。occlusionCamera が null なら、これで判定する。
/// @param[in] occlusionCamera 検証用の別カメラ (Scene View の Game Camera Culling)。null なら描くカメラで判定する。呼び出し元が所有し、判定ビューより長く生きること。
/// @param[in] jitterNdcX 描くカメラの TAA ジッターの X [NDC]。別カメラには掛けない。
/// @param[in] jitterNdcY 描くカメラの TAA ジッターの Y [NDC]。別カメラには掛けない。
/// @return 判定ビュー。camera は判定のカメラを指し、frustum は必ず値を持つ。
/// @note 別カメラは画面に描かないので、ジッターを掛けると遮蔽の判定だけがフレームごとに揺れる。描くカメラで判定するときは、描画と同じジッターで深度と候補を揃える。
[[nodiscard]] FBZZ_GRAPHICS_API RenderCullingView MakeRenderCullingView(const Camera& drawCamera, const Camera* occlusionCamera,
    float jitterNdcX, float jitterNdcY);

/// @brief 判定ビューの錐台を、借用ポインターとして返す (RenderVisibilityQuery など、錐台をポインターで受ける判定へ渡す口)。
/// @param[in] view 判定ビュー。返すポインターは view が生きている間だけ有効。
/// @return 錐台があればそれを指すポインター。無ければ nullptr。
[[nodiscard]] inline const math::Frustum* CullingFrustum(const RenderCullingView& view)
{
    return view.frustum ? &*view.frustum : nullptr;
}

/// @brief 判定ビューのカメラ定数 (b0) を作る。遮蔽深度を GPU で描くときに使う。
/// @param[in] view 組み立て済みの判定ビュー (camera が null でないこと)。
/// @return 判定のカメラと判定のジッターで作った定数。viewProjection は view.viewProjection と同じ値。
[[nodiscard]] FBZZ_GRAPHICS_API PerFrameCB MakeCullingFrameCB(const RenderCullingView& view);

}
