/// @file    CameraConstantsCB.hpp
/// @brief   カメラ定数バッファ (b0) の PerFrameCB と、ジッター込みの射影・b0 を組む関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Renderer/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>


namespace fbzz::renderer {


struct PerFrameCB {
    math::Matrix4 view; ///< ワールド座標をカメラのビュー空間に変換する行列。
    math::Matrix4 projection; ///< ビュー空間からクリップ空間に変換するカメラの射影行列。
    math::Matrix4 viewProjection; ///< ワールド座標をこのビューのクリップ座標に変換する行列。
    math::Matrix4 invViewProjection; ///< 深度と画面上の位置からワールド座標を復元する逆ビュー射影行列。
    math::Vector3 cameraPos; ///< ビューを描画するカメラのワールド座標。
    float         nearZ; ///< カメラの近クリップ距離。
    float         farZ; ///< カメラの遠クリップ距離。
    /// @note 1 = 水面 PS で画面空間反射を追跡する。WaterRenderPass だけが WaterCameraCB 経由で立てる。他パスは 0 のまま。
    float         waterSsrEnabled;
    /// @note 平行投影なら 1、遠近投影なら 0。
    /// @note カメラ視点の projection / viewProjection は Reversed-Z (near → 1、far → 0)。
    /// @note 深度バッファの値と視空間 Z の関係が射影で変わるため、Space.hlsli の
    /// @note LinearizeDepthAuto がこれで式を切り替えないと SSAO/SSR/コンタクトシャドウ/
    /// @note ソフトパーティクル/デカールが正投影ビューで一斉に破綻する。
    float         isOrthographic;
    /// @note パスごとに意味が変わる枠。Shadow パスでは 1 = Directional Auto Bake の影で風変形前の葉の形状を使う。
    /// @note Water パスは別構造体 WaterCameraCB の wireframeMode が同じ位置に載る。
    /// @note HLSL は別名 stableLeafShadow / waterWireframeMode で読む。
    float         cameraPassFlag;
};
/// @note LAYOUT: Assets/Shaders/Common/CameraConstants.hlsli と完全に一致させること (288 bytes)。

/// @note TAA サブピクセルジッターを織り込んだ GPU 用射影行列 (Reversed-Z) を返す。
/// @param[in] jitterNdcX,jitterNdcY NDC 単位のジッター量。TAA 非有効時は 0 を渡す。
/// @note ジッターはラスタライズする行列にだけ乗せる。カリング用の錐台には載せないこと
/// @note (半ピクセルのために可視判定を揺らす意味がない)。
/// @note 深度は near → 1、far → 0。カメラ視点の深度バッファ (reversedZ な RT) と対で使う。
inline math::Matrix4 MakeJitteredProjection(const renderer::Camera& camera,
                                            float jitterNdcX, float jitterNdcY)
{
    math::Matrix4 projection = camera.GetGpuProjectionMatrix();
    if (camera.m_projection == renderer::ProjectionMode::Orthographic) {
        // 正投影は clip.w が常に 1 なので、平行移動成分へ直接足す。
        // 透視と同じ m[*][2] へ足すと、ずれ量が視空間 Z に比例してしまう。
        projection.m[0][3] += jitterNdcX;
        projection.m[1][3] += jitterNdcY;
        return projection;
    }
    // 列ベクトル規約 (clip = P * viewPos) なので、m[0][2] / m[1][2] に足すと
    // clip.xy += jitter * clip.w となり、深度に依らない一定のピクセルずれになる。
    projection.m[0][2] += jitterNdcX;
    projection.m[1][2] += jitterNdcY;
    return projection;
}

/// @note ジッター込みの ViewProjection。b0 を使わず自前で行列を組むパス用。
inline math::Matrix4 MakeJitteredViewProjection(const renderer::Camera& camera,
                                                float jitterNdcX, float jitterNdcY)
{
    return MakeJitteredProjection(camera, jitterNdcX, jitterNdcY) * camera.GetViewMatrix();
}

/// @note カメラと TAA サブピクセルジッターから b0 (PerFrameCB) を組む。
/// @note invViewProjection をジッター込みの viewProjection から作るのは、深度バッファを
/// @note 焼いた射影と揃えないと復元したワールド座標がずれるため。逆に再投影先の
/// @note prevViewProjection 側はジッターを載せない — 履歴バッファはピクセル中心で
/// @note 収束した絵なので、そこへはピクセル中心座標で引く必要がある。
inline PerFrameCB MakeCameraFrameCB(const renderer::Camera& camera,
                                    float jitterNdcX, float jitterNdcY)
{
    const math::Matrix4 projection = MakeJitteredProjection(camera, jitterNdcX, jitterNdcY);

    PerFrameCB frameData{};
    frameData.view              = camera.GetViewMatrix();
    frameData.projection        = projection;
    frameData.viewProjection    = projection * frameData.view;
    frameData.invViewProjection = math::Matrix4::Inverse(frameData.viewProjection);
    frameData.cameraPos         = camera.m_position;
    frameData.nearZ             = camera.m_near;
    frameData.farZ              = camera.m_far;
    frameData.isOrthographic =
        camera.m_projection == renderer::ProjectionMode::Orthographic ? 1.0f : 0.0f;
    return frameData;
}

}
