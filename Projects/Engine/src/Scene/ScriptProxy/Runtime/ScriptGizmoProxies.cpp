/// @file    ScriptGizmoProxies.cpp
/// @brief   OnDrawGizmos 中に使う GizmoProxy の転送実装。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/ScriptProxy/Runtime/GizmoProxy.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Input/Input.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
#include <Graphics/Renderer/Diagnostics/Gizmo.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <limits>
#include <type_traits>
#include <string_view>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::scene {

#define GIZMO_ASSERT assert(renderer && "GizmoProxy is only valid inside OnDrawGizmos()")

void GizmoProxy::SetDepthTest(bool enabled) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::SetDepthTest(enabled);
}


void GizmoProxy::DrawCapsule(const math::Vector3& center, float radius, float halfHeight,
                             const math::Quaternion& rotation, const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Capsule(*renderer, center, radius, halfHeight, rotation, color);
}


void GizmoProxy::DrawCone(const math::Vector3& apex, const math::Vector3& direction,
                          float height, float baseRadius, const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Cone(*renderer, apex, direction, height, baseRadius, color);
}


void GizmoProxy::DrawCircle(const math::Vector3& center, const math::Vector3& normal, float radius,
                            const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Circle(*renderer, center, normal, radius, color);
}


void GizmoProxy::DrawArc(const math::Vector3& center, const math::Vector3& normal,
                         const math::Vector3& fromDirection, float radius, float angleDegrees,
                         const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Arc(*renderer, center, normal, fromDirection, radius,
                             math::ToRad(angleDegrees), color);
}


void GizmoProxy::DrawPolyline(std::span<const math::Vector3> points, bool closed,
                              const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Polyline(*renderer, points, closed, color);
}


void GizmoProxy::DrawTransformAxes(const math::Vector3& position,
                                    const math::Quaternion& rotation,
                                    float size) const
{
    GIZMO_ASSERT;
    renderer::Gizmo::TransformAxes(*renderer, position, rotation, size);
}


void GizmoProxy::DrawLine(const math::Vector3& from, const math::Vector3& to,
                           const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Line(*renderer, from, to, color);
}


void GizmoProxy::DrawArrow(const math::Vector3& from, const math::Vector3& to,
                             float headLength, float headRadius,
                             const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Arrow(*renderer, from, to, headLength, headRadius, color);
}


void GizmoProxy::DrawSphere(const math::Vector3& center, float radius,
                              const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Sphere(*renderer, center, radius, color);
}


void GizmoProxy::DrawBox(const math::Vector3& center, const math::Vector3& halfExtents,
                          const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Box(*renderer, center, halfExtents, color);
}


void GizmoProxy::DrawBox(const math::Vector3& center, const math::Vector3& halfExtents,
                          const math::Quaternion& rotation,
                          const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Box(*renderer, center, halfExtents, rotation, color);
}


void GizmoProxy::DrawSightCone(const math::Vector3& position,
                                 const math::Vector3& forward,
                                 float fovDegrees, float range,
                                 const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::Gizmo::SightCone(*renderer, position, forward, fovDegrees, range, color);
}


void GizmoProxy::DrawWaypointPath(std::span<const math::Vector3> waypoints,
                                    bool loop,
                                    const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::Gizmo::WaypointPath(*renderer, waypoints, loop, color);
}


void GizmoProxy::DrawDetectionRange(const math::Vector3& center,
                                      float innerRadius, float outerRadius,
                                      const math::Vector4& innerColor,
                                      const math::Vector4& outerColor) const
{
    GIZMO_ASSERT;
    renderer::Gizmo::DetectionRange(*renderer, center, innerRadius, outerRadius,
                                     innerColor, outerColor);
}


void GizmoProxy::DrawTargetLine(const math::Vector3& from, const math::Vector3& to,
                                  const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::Gizmo::TargetLine(*renderer, from, to, color);
}


} // namespace fbzz::scene
