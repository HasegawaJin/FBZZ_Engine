/// @file    RayGameResources.cpp
/// @brief   Game 再構成のカメラ cut 契約。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/Features/RayTracing/Scene/RayGameResources.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace fbzz::renderer {
namespace {
bool Exact(float first, float second)
{
    return std::bit_cast<uint32_t>(first) == std::bit_cast<uint32_t>(second);
}
} // namespace

bool IsRayGameCameraCut(const Camera& previous, const Camera& current)
{
    const auto movement = current.m_position - previous.m_position;
    return movement.LengthSq() > 1.0f
        || math::Vector3::Dot(previous.GetForward(), current.GetForward()) < 0.70710678118f
        || previous.m_projection != current.m_projection
        || !Exact(previous.m_fovY, current.m_fovY) || !Exact(previous.m_aspect, current.m_aspect)
        || !Exact(previous.m_near, current.m_near) || !Exact(previous.m_far, current.m_far)
        || !Exact(previous.m_orthoHeight, current.m_orthoHeight);
}

} // namespace fbzz::renderer
