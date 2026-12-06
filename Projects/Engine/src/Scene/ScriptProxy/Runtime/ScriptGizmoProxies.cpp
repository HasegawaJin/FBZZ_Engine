/// @file    ScriptGizmoProxies.cpp
/// @brief   OnDrawGizmos 中に使う GizmoProxy の転送実装。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/ScriptProxy/Runtime/GizmoProxy.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Input/Input.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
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


void GizmoProxy::DrawLine(const math::Vector3& from, const math::Vector3& to,
                           const math::Vector4& color) const
{
    GIZMO_ASSERT;
    renderer::DebugDraw::Line(*renderer, from, to, color);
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


} // namespace fbzz::scene
