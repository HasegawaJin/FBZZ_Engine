/// @file    TerrainChunkCulling.hpp
/// @brief   地形チャンクのワールド AABB と視錐台との交差判定。GPU を使わない純粋な計算。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>

namespace fbzz::renderer {

/// @brief 地形チャンクのワールド空間の AABB (中心と半径)。
struct TerrainChunkCullBounds {
    math::Vector3 center; ///< AABB の中心 [m]。
    math::Vector3 halfExtents; ///< 各軸の半径 [m]。
};

/// @brief チャンクのローカル AABB をワールド行列で変換し、ワールド軸に揃えた AABB を返す。
/// @param[in] world 地形のワールド行列。回転・スケールを含んでよい。
/// @param[in] localMin チャンクのローカル AABB の最小点。
/// @param[in] localMax チャンクのローカル AABB の最大点。
inline TerrainChunkCullBounds ComputeTerrainChunkCullBounds(const math::Matrix4& world,
    const math::Vector3& localMin, const math::Vector3& localMax)
{
    math::Vector3 worldMin = {  1e30f,  1e30f,  1e30f };
    math::Vector3 worldMax = { -1e30f, -1e30f, -1e30f };
    const math::Vector3 corners[8] = {
        { localMin.x, localMin.y, localMin.z }, { localMax.x, localMin.y, localMin.z },
        { localMin.x, localMax.y, localMin.z }, { localMax.x, localMax.y, localMin.z },
        { localMin.x, localMin.y, localMax.z }, { localMax.x, localMin.y, localMax.z },
        { localMin.x, localMax.y, localMax.z }, { localMax.x, localMax.y, localMax.z },
    };
    for (const auto& c : corners) {
        const math::Vector4 wp = world * math::Vector4{ c.x, c.y, c.z, 1.0f };
        worldMin.x = std::min(worldMin.x, wp.x);
        worldMax.x = std::max(worldMax.x, wp.x);
        worldMin.y = std::min(worldMin.y, wp.y);
        worldMax.y = std::max(worldMax.y, wp.y);
        worldMin.z = std::min(worldMin.z, wp.z);
        worldMax.z = std::max(worldMax.z, wp.z);
    }
    return {(worldMin + worldMax) * 0.5f, (worldMax - worldMin) * 0.5f};
}

/// @brief チャンクが視錐台と交差するか。
/// @param[in] frustum 判定する視錐台 (ワールド空間)。
/// @param[in] world 地形のワールド行列。
/// @param[in] localMin チャンクのローカル AABB の最小点。
/// @param[in] localMax チャンクのローカル AABB の最大点。
inline bool IsTerrainChunkVisible(const math::Frustum& frustum, const math::Matrix4& world,
    const math::Vector3& localMin, const math::Vector3& localMax)
{
    const auto bounds = ComputeTerrainChunkCullBounds(world, localMin, localMax);
    return frustum.IntersectsAABB(bounds.center, bounds.halfExtents);
}

} // namespace fbzz::renderer
