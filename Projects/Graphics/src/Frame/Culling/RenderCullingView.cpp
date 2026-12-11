/// @file    RenderCullingView.cpp
/// @brief   判定ビュー (見えるかを決めるカメラの値) の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <Graphics/Frame/Culling/RenderCullingView.hpp>
#include <Graphics/Frame/View/Camera.hpp>

#include <cmath>

namespace fbzz::renderer {

RenderCullingView MakeRenderCullingView(const Camera& drawCamera, const Camera* occlusionCamera, float jitterNdcX, float jitterNdcY)
{
    // ビューの組み立てで 1 回だけ呼び、「見えるか」の判定に使うカメラの値を 1 つの束にまとめる。
    // 検証用の別カメラ (occlusionCamera) を読むのはこの関数だけ。パスや補助関数は、ここで決めた値を読むだけで、別カメラかどうかを見ない。
    // @see Docs/design/view-culling.md §9

    // 判定のカメラを決める。別カメラは画面に描かないので、TAA のジッター (画素の中で毎フレームずらす微小量) を掛けない。
    // 描くカメラで判定するときは、描画と同じジッターで遮蔽深度と候補の投影を揃える。ずれると、深度の画素と候補の画素が半画素ほど食い違う。
    const bool separateCamera = occlusionCamera != nullptr;
    const Camera& camera = separateCamera ? *occlusionCamera : drawCamera;
    RenderCullingView view;
    view.camera = &camera;
    view.jitterNdcX = separateCamera ? 0.0f : jitterNdcX;
    view.jitterNdcY = separateCamera ? 0.0f : jitterNdcY;

    // 遮蔽深度・Hi-Z を作る行列。Hi-Z を読む判定 (メッシュ・インスタンス・クラスター) も同じ行列で候補を投影する。
    view.viewProjection = MakeCameraFrameCB(camera, view.jitterNdcX, view.jitterNdcY).viewProjection;
    // 視錐台はジッターなしの GPU 用ビュー射影 (Reversed-Z) から 6 平面を取り出す。Reversed-Z では遠平面を z の行から直接取れるので、遠距離でも精度が落ちない。
    view.frustum = math::Frustum::FromViewProjection(camera.GetGpuViewProjection());

    // 遮蔽物の手前側の深さと画面上の大きさを見積もる値。物ごとに行列を組み直さないよう、ここで 1 回だけ求める。
    view.position = camera.m_position;
    view.forward = camera.GetForward();
    view.nearPlane = camera.m_near;
    view.projectionScaleY = std::abs(camera.GetProjectionMatrix().m[1][1]);
    view.orthographic = IsOrthographicProjection(camera.m_projection);
    // 地形の遮蔽深度は描くカメラの視点で選んだ LOD と面で組んであるので、別カメラの判定には使えない。
    view.terrainOccluders = !separateCamera;
    return view;
}

PerFrameCB MakeCullingFrameCB(const RenderCullingView& view)
{
    // 遮蔽深度を GPU で描くときのカメラ定数。判定ビューと同じカメラ・同じジッターで作るので、viewProjection は view.viewProjection と一致する。
    return MakeCameraFrameCB(*view.camera, view.jitterNdcX, view.jitterNdcY);
}

}
