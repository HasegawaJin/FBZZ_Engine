/// @file    ContactDebugPass.cpp
/// @brief   物理が最後に解決した接触点を、位置・押し返す向き・食い込みの深さで描く。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "DebugPasses.hpp"
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Physics/Solver/ContactPoint.hpp>
#include <Physics/World/World.hpp>
#include <algorithm>

namespace fbzz::scene {

namespace {

constexpr float MARKER_PER_DISTANCE = 0.008f; ///< 印の半径を、カメラからの距離の何倍にするか。遠くの接触点も同じ大きさに見せる。
constexpr float MIN_MARKER = 0.008f; ///< 印の半径の下限 [m]。顔を近づけても点が消えない大きさ。
constexpr float MAX_MARKER = 0.25f; ///< 印の半径の上限 [m]。
constexpr float ARROW_LENGTH = 7.0f; ///< 押し返す向きの矢印の長さ。印の半径の何倍か。
constexpr float MIN_VISIBLE_DEPTH = 0.0005f; ///< これより浅い食い込みは、線にしても見えないので描かない [m]。

constexpr math::Vector4 CONTACT_COLOR = {1.00f, 0.85f, 0.15f, 1.0f}; ///< 押し返す接触。ラグドールの接触点と同じ黄。
constexpr math::Vector4 TRIGGER_COLOR = {0.80f, 0.45f, 1.00f, 1.0f}; ///< 重なりを知らせるだけの接触。当たり判定のトリガーと同じ紫。
constexpr math::Vector4 DEPTH_COLOR = {1.00f, 0.25f, 0.20f, 1.0f}; ///< 食い込んでいる深さ。

/// @brief 接触点を、面に沿った × 印で描く。
void DrawMarker(renderer::DebugDraw& draw, const physics::ContactPoint& contact, float size, const math::Vector4& color)
{
    const math::Vector3 right = DebugPerpendicular(contact.normal);
    const math::Vector3 up = math::Vector3::Cross(contact.normal, right);
    draw.Line(contact.point - (right + up) * size, contact.point + (right + up) * size, color);
    draw.Line(contact.point - (right - up) * size, contact.point + (right - up) * size, color);
}

} // namespace

std::string_view ContactDebugPass::Name() const
{
    return "ContactDebug";
}

bool ContactDebugPass::IsEnabled(const Inputs& in) const
{
    return in.view.debugView.showContacts && in.view.physicsWorld && !in.view.physicsWorld->GetContacts().empty();
}

void ContactDebugPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    in.BeginLines();
    const math::Vector3 camera = in.core.GetCamera().m_position;
    // 接触点が指す剛体とコライダーは、描く時点で消えていることがある。値だけを読む。
    for (const physics::ContactPoint& contact : in.view.physicsWorld->GetContacts()) {
        const float size = std::clamp((contact.point - camera).Length() * MARKER_PER_DISTANCE, MIN_MARKER, MAX_MARKER);
        const math::Vector4& color = contact.isTrigger ? TRIGGER_COLOR : CONTACT_COLOR;
        DrawMarker(in.Draw(), contact, size, color);
        in.Draw().Arrow(contact.point, contact.point + contact.normal * (size * ARROW_LENGTH), size * 2.0f, size * 0.8f, color);
        if (contact.depth > MIN_VISIBLE_DEPTH) {
            in.Draw().Line(contact.point, contact.point - contact.normal * contact.depth, DEPTH_COLOR);
        }
    }
    in.Draw().Flush();
}

} // namespace fbzz::scene
