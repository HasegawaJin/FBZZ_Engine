/// @file    Camera.cpp
/// @brief   Camera の行列計算と LookAt 実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Transform 由来の姿勢から View / Projection / ViewProjection を生成する。
/// @note 入力制御は DebugCamera や Scene 側に分離する。
#include <Graphics/Renderer/View/Camera.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/Scalar/MathUtils.hpp>

namespace fbzz::renderer {

namespace {

float OrthographicHalfHeight(float height)
{
    const float fullHeight = height > 0.0f ? height : 1.0f;
    constexpr float HALF_EXTENT_SCALE = 0.5f;
    return fullHeight * HALF_EXTENT_SCALE;
}

} // namespace

math::Matrix4 Camera::GetViewMatrix() const {
    math::Vector3 forward = GetForward();
    return math::Matrix4::LookAt(m_position, m_position + forward, GetUp());
}

math::Matrix4 Camera::GetProjectionMatrix() const {
    if (m_projection == ProjectionMode::Orthographic) {
        const float halfH = OrthographicHalfHeight(m_orthoHeight);
        const float halfW = halfH * m_aspect;
        return math::Matrix4::Orthographic(-halfW, halfW, -halfH, halfH, m_near, m_far);
    }
    float fovRad = math::ToRad(m_fovY);
    return math::Matrix4::Perspective(fovRad, m_aspect, m_near, m_far);
}

math::Matrix4 Camera::GetViewProjection() const {
    // 列ベクトルには右側の行列から作用する。世界座標をまずカメラから見た座標にしてから、画面に投影する。
    return GetProjectionMatrix() * GetViewMatrix();
}

math::Matrix4 Camera::GetGpuProjectionMatrix() const {
    if (m_projection == ProjectionMode::Orthographic) {
        const float halfH = OrthographicHalfHeight(m_orthoHeight);
        const float halfW = halfH * m_aspect;
        return math::Matrix4::OrthographicReversedZ(-halfW, halfW, -halfH, halfH, m_near, m_far);
    }
    return math::Matrix4::PerspectiveReversedZ(math::ToRad(m_fovY), m_aspect, m_near, m_far);
}

math::Matrix4 Camera::GetGpuViewProjection() const {
    return GetGpuProjectionMatrix() * GetViewMatrix();
}

math::Ray Camera::MakeScreenRay(const math::Vector2& pixel, const math::Vector2& viewportSize) const
{
    // CPU の射影では近平面の深度が 0。ビューポートの下向き Y を NDC の上向き Y に変換する。
    const float normalizedX = pixel.x / viewportSize.x * 2.0f - 1.0f;
    const float normalizedY = 1.0f - pixel.y / viewportSize.y * 2.0f;
    if (m_projection != ProjectionMode::Orthographic) {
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
    return m_rotation * math::Vector3::FORWARD;
}

math::Vector3 Camera::GetRight() const {
    return m_rotation * math::Vector3::RIGHT;
}

math::Vector3 Camera::GetUp() const {
    return m_rotation * math::Vector3::UP;
}

void Camera::LookAt(const math::Vector3& target) {
    math::Vector3 forward = target - m_position;
    if (forward.LengthSq() < math::EPSILON) {
        return;
    }
    m_rotation = math::Quaternion::LookRotation(forward.Normalized());
}

} // namespace fbzz::renderer
