/// @file    ColliderDebugGeometry.cpp
/// @brief   コライダーの形状と視点から、デバッグ線分の生成方法を選ぶ。
/// @author  Hasegawa Jin
/// @date    2026-05-24

#include <Physics/Debug/ColliderDebugGeometry.hpp>
#include "ColliderDebugGeometryDetail.hpp"
#include <Physics/Collision/Shapes/CapsuleCollider.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>

namespace fbzz::physics
{
    namespace
    {
        /// @brief 面の格子を持たない形の線分を作る。出した線はすべて輪郭になる。
        ColliderDebugGeometry BuildPrimitiveGeometry(const Collider& collider, const math::Vector3* cameraPosition)
        {
            switch (collider.GetType())
            {
            case ColliderType::SPHERE:
                return collider_debug_detail::BuildSphereGeometry(static_cast<const SphereCollider&>(collider), cameraPosition);
            case ColliderType::OBB:
                return collider_debug_detail::BuildOBBGeometry(static_cast<const OBBCollider&>(collider));
            case ColliderType::CAPSULE:
                return collider_debug_detail::BuildCapsuleGeometry(static_cast<const CapsuleCollider&>(collider));
            case ColliderType::CYLINDER:
                return collider_debug_detail::BuildCylinderGeometry(static_cast<const CylinderCollider&>(collider));
            case ColliderType::CONVEX_HULL:
                return collider_debug_detail::BuildConvexHullGeometry(static_cast<const ConvexHullCollider&>(collider));
            case ColliderType::AABB:
            case ColliderType::TRIANGLE_MESH:
            case ColliderType::HEIGHT_FIELD:
                break;
            }
            return collider_debug_detail::BuildBoundsGeometry(collider);
        }
    }

    void PrepareColliderDebugGeometry(Collider& collider)
    {
        if (collider.GetType() == ColliderType::TRIANGLE_MESH) {
            static_cast<TriangleMeshCollider&>(collider).PrepareOutlineEdges();
        }
    }

    ColliderDebugGeometry BuildColliderDebugGeometry(const Collider& collider)
    {
        return BuildColliderDebugGeometry(collider, ColliderDebugView{});
    }

    ColliderDebugGeometry BuildColliderDebugGeometry(const Collider& collider, const ColliderDebugView& view)
    {
        if (collider.GetType() == ColliderType::TRIANGLE_MESH) {
            return collider_debug_detail::BuildMeshGeometry(static_cast<const TriangleMeshCollider&>(collider), view);
        }
        if (collider.GetType() == ColliderType::HEIGHT_FIELD) {
            return collider_debug_detail::BuildHeightFieldGeometry(static_cast<const HeightFieldCollider&>(collider), view);
        }
        ColliderDebugGeometry geometry = BuildPrimitiveGeometry(collider, view.enabled ? &view.cameraPosition : nullptr);
        geometry.outlineLineCount = geometry.lines.size();
        return geometry;
    }
}
