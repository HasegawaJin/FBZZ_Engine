/// @file    RenderMeshSpatialBounds.hpp
/// @brief   空間索引の AABB と、球・視錐台との保守的な交差判定を提供する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include "RenderMeshSpatialTypes.hpp"
#include <Math/Geometry/Frustum.hpp>
#include <Math/Simd/Simd.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>

namespace fbzz::renderer::spatial_detail {

/// @brief 索引の節点が持つ軸平行境界箱。
struct MeshBounds {
    math::Vector3 low{};  ///< 最小の角。
    math::Vector3 high{}; ///< 最大の角。
};

/// @brief 球・境界箱・視錐台の数値判定。索引の構築・更新と各問い合わせが同じ判定を共有する。
/// @note 判定は偽陰性を出さない側に丸める。確定できない球と視錐台は候補に残す。
class MeshBoundsMath {
public:
    static bool SafeScalar(float value) { return std::isfinite(value) && std::abs(value) <= 1.0e10f; }
    static bool SafeVector(const math::Vector3& value)
    {
        return SafeScalar(value.x) && SafeScalar(value.y) && SafeScalar(value.z);
    }
    static bool SafeSphere(const MeshSource& source)
    {
        return source.radius > 0.0f && SafeScalar(source.radius) && SafeVector(source.center);
    }
    static bool SafeFrustum(const math::Frustum& frustum)
    {
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = frustum.GetPlane(index);
            if (!SafeVector(plane.normal) || !SafeScalar(plane.distance)) {
                return false;
            }
            const double lengthSquared = static_cast<double>(plane.normal.x) * plane.normal.x
                + static_cast<double>(plane.normal.y) * plane.normal.y + static_cast<double>(plane.normal.z) * plane.normal.z;
            if (lengthSquared < 0.999999) {
                return false;
            }
        }
        return true;
    }
    static bool SameSphere(const MeshSource& a, const MeshSource& b)
    {
        return std::bit_cast<uint32_t>(a.center.x) == std::bit_cast<uint32_t>(b.center.x)
            && std::bit_cast<uint32_t>(a.center.y) == std::bit_cast<uint32_t>(b.center.y)
            && std::bit_cast<uint32_t>(a.center.z) == std::bit_cast<uint32_t>(b.center.z)
            && std::bit_cast<uint32_t>(a.radius) == std::bit_cast<uint32_t>(b.radius);
    }
    static MeshBounds SphereBounds(const MeshSource& source)
    {
        const float infinity = std::numeric_limits<float>::infinity();
        const auto lower = [infinity, &source](float center) {
            return std::nextafter(static_cast<float>(static_cast<double>(center) - source.radius), -infinity);
        };
        const auto upper = [infinity, &source](float center) {
            return std::nextafter(static_cast<float>(static_cast<double>(center) + source.radius), infinity);
        };
        return {{lower(source.center.x), lower(source.center.y), lower(source.center.z)},
            {upper(source.center.x), upper(source.center.y), upper(source.center.z)}};
    }
    static MeshBounds Merge(const MeshBounds& a, const MeshBounds& b)
    {
        return {{(std::min)(a.low.x, b.low.x), (std::min)(a.low.y, b.low.y), (std::min)(a.low.z, b.low.z)},
            {(std::max)(a.high.x, b.high.x), (std::max)(a.high.y, b.high.y), (std::max)(a.high.z, b.high.z)}};
    }
    static bool SphereMatches(const MeshSource& source, std::span<const math::Frustum* const> frusta)
    {
        for (const auto* frustum : frusta) {
            if (frustum->IntersectsSphere(source.center, source.radius)) {
                return true;
            }
        }
        return false;
    }

    static bool SphereMatches(const MeshSource& source, std::span<const math::Frustum* const> frusta, uint64_t mask)
    {
        while (mask != 0) {
            const auto index = std::countr_zero(mask);
            if (frusta[index]->IntersectsSphere(source.center, source.radius)) {
                return true;
            }
            mask &= mask - 1;
        }
        return false;
    }

    /// @note Half the narrowest enclosing span bounds every descendant radius; outward rounding also covers cancellation in the span calculation.
    /// @note The support corner bounds every descendant center. Match Frustum::SignedDistances' separate float operations so the proof remains monotone at numeric boundaries.
    static bool BoundsExcludeDescendantSpheres(const MeshBounds& bounds, const math::Plane& plane)
    {
        const double diameter = (std::min)({static_cast<double>(bounds.high.x) - bounds.low.x,
            static_cast<double>(bounds.high.y) - bounds.low.y, static_cast<double>(bounds.high.z) - bounds.low.z});
        if (!std::isfinite(diameter) || diameter <= 0.0) {
            return false;
        }
        const float radius = std::nextafter(static_cast<float>(diameter * 0.5), std::numeric_limits<float>::infinity());
        const auto x = _mm_set1_ps(plane.normal.x >= 0 ? bounds.high.x : bounds.low.x);
        const auto y = _mm_set1_ps(plane.normal.y >= 0 ? bounds.high.y : bounds.low.y);
        const auto z = _mm_set1_ps(plane.normal.z >= 0 ? bounds.high.z : bounds.low.z);
        auto distance = _mm_mul_ps(_mm_set1_ps(plane.normal.x), x);
        distance = math::simd::MulAdd(_mm_set1_ps(plane.normal.y), y, distance);
        distance = math::simd::MulAdd(_mm_set1_ps(plane.normal.z), z, distance);
        distance = _mm_add_ps(distance, _mm_set1_ps(plane.distance));
        return (_mm_movemask_ps(_mm_cmplt_ps(distance, _mm_set1_ps(-radius))) & 1) != 0;
    }

    /// @note Coordinate magnitudes include both bounds endpoints; a center/radius cancellation can hide float leaf error at the support point.
    static bool BoundsMatch(const MeshBounds& bounds, const math::Frustum& frustum, bool* excludesDescendants = nullptr)
    {
        if (excludesDescendants) {
            *excludesDescendants = false;
        }
        constexpr double ROUNDING = 16.0 * std::numeric_limits<float>::epsilon();
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = frustum.GetPlane(index);
            const double x = static_cast<double>(plane.normal.x) * (plane.normal.x >= 0 ? bounds.high.x : bounds.low.x);
            const double y = static_cast<double>(plane.normal.y) * (plane.normal.y >= 0 ? bounds.high.y : bounds.low.y);
            const double z = static_cast<double>(plane.normal.z) * (plane.normal.z >= 0 ? bounds.high.z : bounds.low.z);
            const double distance = x + y + z + plane.distance;
            const double magnitude = std::abs(static_cast<double>(plane.normal.x))
                    * (std::max)(std::abs(static_cast<double>(bounds.low.x)), std::abs(static_cast<double>(bounds.high.x)))
                + std::abs(static_cast<double>(plane.normal.y))
                    * (std::max)(std::abs(static_cast<double>(bounds.low.y)), std::abs(static_cast<double>(bounds.high.y)))
                + std::abs(static_cast<double>(plane.normal.z))
                    * (std::max)(std::abs(static_cast<double>(bounds.low.z)), std::abs(static_cast<double>(bounds.high.z)))
                + std::abs(plane.distance);
            const double margin = ROUNDING * magnitude + 16.0 * std::numeric_limits<float>::denorm_min();
            if (distance < -margin) {
                if (excludesDescendants) {
                    *excludesDescendants = BoundsExcludeDescendantSpheres(bounds, plane);
                }
                return false;
            }
        }
        return true;
    }
    static bool BoundsMatchAny(const MeshBounds& bounds, std::span<const math::Frustum* const> frusta)
    {
        for (const auto* frustum : frusta) {
            if (BoundsMatch(bounds, *frustum)) {
                return true;
            }
        }
        return false;
    }
};

} // namespace fbzz::renderer::spatial_detail
