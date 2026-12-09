/// @file    Camera.cpp
/// @brief   Camera の行列計算と LookAt 実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Transform 由来の姿勢から View / Projection / ViewProjection を生成する。
/// @note 入力制御は DebugCamera や Scene 側に分離する。
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/Scalar/MathUtils.hpp>

namespace fbzz::renderer {

namespace {

float OrthographicHalfHeight(float height)
{
    // 正射影 (遠近感のない投影) の、画面の高さの半分を返す補助関数。高さが 0 以下の不正値は 1 にして、潰れた行列を作らないようにする。
    const float fullHeight = height > 0.0f ? height : 1.0f;
    constexpr float HALF_EXTENT_SCALE = 0.5f;
    return fullHeight * HALF_EXTENT_SCALE;
}

} // namespace

math::Matrix4 Camera::GetViewMatrix() const {
    // カメラの位置と向きから、ビュー行列 (ワールド座標をカメラから見た座標へ変える行列) を作る。

    // 位置から前方向へ向かって見る LookAt 行列。上方向を渡して、カメラの傾き (ロール) を決める。
    math::Vector3 forward = GetForward();
    return math::Matrix4::LookAt(m_position, m_position + forward, GetUp());
}

math::Matrix4 Camera::GetProjectionMatrix() const {
    // CPU 側 (カリングやレイキャストなど) で使う射影行列。ビュー空間の座標を画面の範囲 (クリップ空間) へ写す。
    // 透視投影 (遠くが小さくなる) と正射影 (大きさが変わらない) をカメラの設定で切り替える。

    // 正射影: 高さから幅をアスペクト比で求め、箱型の範囲を作る。
    if (IsOrthographicProjection(m_projection)) {
        const float halfH = OrthographicHalfHeight(m_orthoHeight);
        const float halfW = halfH * m_aspect;
        return math::Matrix4::Orthographic(-halfW, halfW, -halfH, halfH, m_near, m_far);
    }
    // 透視投影: 垂直方向の視野角を度からラジアンへ直して渡す。
    float fovRad = math::ToRad(m_fovY);
    return math::Matrix4::Perspective(fovRad, m_aspect, m_near, m_far);
}

math::Matrix4 Camera::GetViewProjection() const {
    // ビューと射影を 1 つにまとめた行列 (CPU 用)。

    // 列ベクトルには右側の行列から作用する。世界座標をまずカメラから見た座標にしてから、画面に投影する。
    return GetProjectionMatrix() * GetViewMatrix();
}

math::Matrix4 Camera::GetGpuProjectionMatrix() const {
    // GPU 描画で使う射影行列。Reversed-Z 方式で、近平面の深度が 1、遠平面が 0 になる。
    // 浮動小数点の深度は 0 付近ほど精度が高いので、遠方に精度を回すことで遠くでの深度のちらつき (Z ファイティング) を減らせる。
    // @see https://developer.nvidia.com/blog/visualizing-depth-precision/ Visualizing Depth Precision
    if (IsOrthographicProjection(m_projection)) {
        const float halfH = OrthographicHalfHeight(m_orthoHeight);
        const float halfW = halfH * m_aspect;
        return math::Matrix4::OrthographicReversedZ(-halfW, halfW, -halfH, halfH, m_near, m_far);
    }
    return math::Matrix4::PerspectiveReversedZ(math::ToRad(m_fovY), m_aspect, m_near, m_far);
}

math::Matrix4 Camera::GetGpuViewProjection() const {
    // GPU 用のビュー射影行列 (Reversed-Z 版)。シェーダーに渡す定数バッファ用。
    return GetGpuProjectionMatrix() * GetViewMatrix();
}

math::Ray Camera::MakeScreenRay(const math::Vector2& pixel, const math::Vector2& viewportSize) const
{
    // 画面上のピクセル位置から、ワールド空間のレイ (始点と方向) を作る。オブジェクトのクリック選択などに使う。
    // pixel: ビューポート内のピクセル座標 (左上が原点)。viewportSize: ビューポートの大きさ。

    // CPU の射影では近平面の深度が 0。ビューポートの下向き Y を NDC の上向き Y に変換する。
    const float normalizedX = pixel.x / viewportSize.x * 2.0f - 1.0f;
    const float normalizedY = 1.0f - pixel.y / viewportSize.y * 2.0f;
    // 透視投影: ビュー射影行列の逆行列で、画面上の点をワールド空間へ戻してレイを作る。
    if (!IsOrthographicProjection(m_projection)) {
        const math::Matrix4 inverseViewProjection = math::Matrix4::Inverse(GetViewProjection());
        return math::Ray::FromNDC(normalizedX, normalizedY, m_position, inverseViewProjection);
    }

    // 正投影のレイは平行なので、近平面上をカメラの右・上方向にずらす。
    // 遠クリップ面の距離が描画範囲を広げても、選択レイの始点には影響しない。
    const float halfHeight = OrthographicHalfHeight(m_orthoHeight);
    const float halfWidth = halfHeight * m_aspect;
    const math::Vector3 forward = GetForward();
    const math::Vector3 origin = m_position + forward * m_near
        + GetRight() * (normalizedX * halfWidth) + GetUp() * (normalizedY * halfHeight);
    return {origin, forward};
}

math::Vector3 Camera::GetForward() const {
    // カメラの回転から、前・右・上の方向ベクトル (ワールド空間) を求める。基準の方向を回転でひねって得る。
    return m_rotation * math::Vector3::FORWARD;
}

math::Vector3 Camera::GetRight() const {
    return m_rotation * math::Vector3::RIGHT;
}

math::Vector3 Camera::GetUp() const {
    return m_rotation * math::Vector3::UP;
}

void Camera::LookAt(const math::Vector3& target) {
    // カメラを target の方向へ向ける。位置は変えず、回転だけを変える。

    // 向きたい方向。
    math::Vector3 forward = target - m_position;
    // 目標とほぼ同じ位置にいると向きが決まらず、正規化で 0 除算になるので何もしない。
    if (forward.LengthSq() < math::EPSILON) {
        return;
    }
    m_rotation = math::Quaternion::LookRotation(forward.Normalized());
}

} // namespace fbzz::renderer
