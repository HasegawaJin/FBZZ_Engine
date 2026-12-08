/// @file    RagdollBoxCollider.hpp
/// @brief   箱形ラグドール剛体の衝突形状と、頂点球による接触探索用の補助形状。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>

#include <algorithm>
#include <array>
#include <cstddef>

namespace fbzz::scene {

/// @note 箱の頂点球で近接点を探し、プローブの余白を除いた実形状の深さで支持を取る。
class RagdollBoxCollider final : public physics::OBBCollider {
public:
    explicit RagdollBoxCollider(const math::Vector3& extents) : physics::OBBCollider(extents)
    {
        const float radius=std::min({0.002f,extents.x*0.25f,extents.y*0.25f,extents.z*0.25f});
        m_cornerRadius=radius;
        std::size_t index=0;
        for (float x:{-1.0f,1.0f}) for (float y:{-1.0f,1.0f}) for (float z:{-1.0f,1.0f}) {
            m_corners[index].m_radius=radius;
            m_offsets[index]={x*(extents.x-radius),y*(extents.y-radius),z*(extents.z-radius)};
            ++index;
        }
    }
    std::array<physics::SphereCollider,8> m_corners{
        physics::SphereCollider(0.002f),physics::SphereCollider(0.002f),physics::SphereCollider(0.002f),physics::SphereCollider(0.002f),
        physics::SphereCollider(0.002f),physics::SphereCollider(0.002f),physics::SphereCollider(0.002f),physics::SphereCollider(0.002f)};
    std::array<math::Vector3,8> m_offsets; ///< 各頂点球の中心の、箱の中心からの局所オフセット [m]。
    float m_cornerRadius=0.002f; ///< 頂点球の基準半径 [m]。
    float m_probeMargin=0.0f; ///< 接触探索のために頂点球へ足している余白 [m]。
};

} // namespace fbzz::scene
