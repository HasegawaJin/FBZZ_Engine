/// @file    ColliderDebugGeometryDetail.hpp
/// @brief   形状別のデバッグジオメトリ生成と共通の線分追加。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#pragma once
#include <Physics/Debug/ColliderDebugGeometry.hpp>

namespace fbzz::physics
{
    class SphereCollider;
    class OBBCollider;
    class CapsuleCollider;
    class CylinderCollider;
    class ConvexHullCollider;
    class HeightFieldCollider;
    class TriangleMeshCollider;

    namespace collider_debug_detail
    {
        inline constexpr std::size_t MAX_OUTLINE_LINES = 8192; ///< 1 個のコライダーが出す輪郭の線の上限。
        inline constexpr std::size_t MAX_SURFACE_LINES = 16384; ///< 1 個のコライダーが出す面の格子の線の上限。

        inline void AppendLine(ColliderDebugGeometry& geometry, const math::Vector3& from, const math::Vector3& to)
        {
            geometry.lines.push_back({from, to});
        }

        void AppendBoundsBox(ColliderDebugGeometry& geometry, const math::Vector3& center,
                             const math::Vector3& halfExtents);
        ColliderDebugGeometry BuildBoundsGeometry(const Collider& collider);
        /// @param[in] cameraPosition 非 null なら、この位置から見た球の輪郭の円を足す。
        ColliderDebugGeometry BuildSphereGeometry(const SphereCollider& sphere, const math::Vector3* cameraPosition);
        ColliderDebugGeometry BuildOBBGeometry(const OBBCollider& box);
        ColliderDebugGeometry BuildCapsuleGeometry(const CapsuleCollider& capsule);
        ColliderDebugGeometry BuildCylinderGeometry(const CylinderCollider& cylinder);
        ColliderDebugGeometry BuildConvexHullGeometry(const ConvexHullCollider& hull);
        ColliderDebugGeometry BuildMeshGeometry(const TriangleMeshCollider& mesh, const ColliderDebugView& view);
        ColliderDebugGeometry BuildHeightFieldGeometry(const HeightFieldCollider& field, const ColliderDebugView& view);
    }
}
