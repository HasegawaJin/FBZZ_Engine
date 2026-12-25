/// @file    ColliderDebugGeometryCache.cpp
/// @brief   当たり判定の線を使い回してよいかの判断と、使わなくなった線の破棄。
/// @author  Hasegawa Jin
/// @date    2026-12-23

#include <Physics/Debug/ColliderDebugGeometryCache.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>

namespace fbzz::physics
{
    namespace
    {
        /// @brief 形の版。形か姿勢が変わると値が変わる。
        /// @pre ColliderDebugGeometryCache::Handles(collider) が true。
        uint64_t ShapeRevision(const Collider& collider)
        {
            return collider.GetType() == ColliderType::HEIGHT_FIELD
                ? static_cast<const HeightFieldCollider&>(collider).GetShapeRevision()
                : static_cast<const TriangleMeshCollider&>(collider).GetShapeRevision();
        }

        /// @brief 2 つの視錐台が完全に同じか。少しでも動けば、見える範囲が変わったとみなす。
        bool SameFrustum(const math::Frustum& a, const math::Frustum& b)
        {
            for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index)
            {
                const math::Plane planeA = a.GetPlane(index);
                const math::Plane planeB = b.GetPlane(index);
                if (!(planeA.normal == planeB.normal) || planeA.distance != planeB.distance) {
                    return false;
                }
            }
            return true;
        }
    }

    bool ColliderDebugGeometryCache::Handles(const Collider& collider)
    {
        return collider.GetType() == ColliderType::HEIGHT_FIELD || collider.GetType() == ColliderType::TRIANGLE_MESH;
    }

    const ColliderDebugGeometry& ColliderDebugGeometryCache::Get(const Collider& collider, const ColliderDebugView& view)
    {
        const uint64_t revision = ShapeRevision(collider);
        const auto [found, inserted] = m_entries.try_emplace(&collider);
        Entry& entry = found->second;
        entry.used = true;

        const bool sameView = entry.view.enabled == view.enabled && entry.view.surfaceRadius == view.surfaceRadius
            && entry.view.cameraPosition == view.cameraPosition && entry.hasFrustum == (view.frustum != nullptr)
            && (!view.frustum || SameFrustum(entry.frustum, *view.frustum));
        if (!inserted && !entry.lifetime.expired() && entry.shapeRevision == revision && sameView) {
            return entry.geometry;
        }

        entry.lifetime = collider.ObserveLifetime();
        entry.shapeRevision = revision;
        entry.view = view;
        entry.view.frustum = nullptr;
        entry.hasFrustum = view.frustum != nullptr;
        if (view.frustum) {
            entry.frustum = *view.frustum;
        }
        entry.geometry = BuildColliderDebugGeometry(collider, view);
        return entry.geometry;
    }

    void ColliderDebugGeometryCache::EndFrame()
    {
        std::erase_if(m_entries, [](const auto& item) { return !item.second.used; });
        for (auto& item : m_entries) {
            item.second.used = false;
        }
    }

} // namespace fbzz::physics
