/// @file    TerrainRaycast.cpp
/// @brief   レイと地形の高さ場の交差判定 (DDA + 二分探索) の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainRaycast.hpp"
#include "TerrainAuthoring.hpp"
#include "TerrainHistory.hpp"
#include "TerrainScatter.hpp"
#include "WorldAuthoring.hpp"
#include "TerrainBrush.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <imgui.h>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

bool RaycastTerrainHeightfield(
    const math::Ray&               ray,
    const scene::TerrainComponent& terrain,
    const scene::Transform&        tf,
    math::Vector3&                 outLocalHit)
{
    FBZZ_PROFILE_SCOPE("TerrainTool::RaycastHeightfield");
    if (terrain.columns < 2 || terrain.rows < 2 || !(terrain.cellSize > 0.0f) || !std::isfinite(terrain.cellSize)
        || terrain.heightData.size() != terrain.VertexCount()) {
        return false;
    }

    // 描画と同じ World Matrix の逆変換でレイをローカル化する。方向は w=0 で平行移動を除く。
    const math::Matrix4 invWorld = math::Matrix4::Inverse(tf.GetWorldMatrix());
    const math::Vector4 localOrigin =
        invWorld * math::Vector4{ ray.origin.x, ray.origin.y, ray.origin.z, 1.0f };
    const math::Vector4 localDirection =
        invWorld * math::Vector4{ ray.direction.x, ray.direction.y, ray.direction.z, 0.0f };
    const math::Vector3 rayOriginLocal = { localOrigin.x, localOrigin.y, localOrigin.z };
    const math::Vector3 rayDir = math::Vector3{
        localDirection.x, localDirection.y, localDirection.z
    }.Normalized();

    const math::Ray localRay{rayOriginLocal, rayDir};
    const double cellSize = terrain.cellSize;
    const double terrainW = (terrain.columns - 1) * cellSize;
    const double terrainD = (terrain.rows - 1) * cellSize;
    constexpr double INFINITE_DISTANCE = std::numeric_limits<double>::infinity();

    const auto slab = [](double origin, double dir, double upper, double& tMin, double& tMax) {
        if (dir == 0.0) {
            return origin >= 0.0 && origin <= upper;
        }
        double t0 = -origin / dir;
        double t1 = (upper - origin) / dir;
        if (t0 > t1) {
            std::swap(t0, t1);
        }
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        return tMin <= tMax;
    };

    const bool finiteOrigin = std::isfinite(rayOriginLocal.x) && std::isfinite(rayOriginLocal.y) && std::isfinite(rayOriginLocal.z);
    if (!finiteOrigin) {
        return false;
    }
    const bool finiteDirection = std::isfinite(rayDir.x) && std::isfinite(rayDir.y) && std::isfinite(rayDir.z);
    if (!finiteDirection) {
        return false;
    }

    // X、Z の順で同じレイ区間を絞り、地形内で始点より前方を通る区間だけを走査する。
    double entry = 0.0;
    double exit = INFINITE_DISTANCE;
    if (!slab(rayOriginLocal.x, rayDir.x, terrainW, entry, exit)
        || !slab(rayOriginLocal.z, rayDir.z, terrainD, entry, exit)) {
        return false;
    }
    if (!std::isfinite(entry) || exit <= 0.0) {
        return false;
    }

    if (rayDir.x == 0.0f && rayDir.z == 0.0f) {
        const float height = terrain.GetHeightAt(rayOriginLocal.x, rayOriginLocal.z);
        if (!(rayDir.y < 0.0f && rayOriginLocal.y > height) || terrain.IsHoleAtLocal(rayOriginLocal.x, rayOriginLocal.z)) {
            return false;
        }
        outLocalHit = {rayOriginLocal.x, height, rayOriginLocal.z};
        return true;
    }
    const auto cellAt = [&](double position, int cells) {
        return static_cast<int>(std::clamp(std::floor(position / cellSize), 0.0, static_cast<double>(cells - 1)));
    };
    int x = cellAt(rayOriginLocal.x + rayDir.x * entry, terrain.columns - 1);
    int z = cellAt(rayOriginLocal.z + rayDir.z * entry, terrain.rows - 1);
    const int stepX = rayDir.x > 0.0f ? 1 : -1;
    const int stepZ = rayDir.z > 0.0f ? 1 : -1;
    const double invX = rayDir.x == 0.0f ? 0.0 : 1.0 / rayDir.x;
    const double invZ = rayDir.z == 0.0f ? 0.0 : 1.0 / rayDir.z;
    const auto nextBoundary = [&](int cell, int step, double origin, double inverse) {
        return inverse == 0.0 ? INFINITE_DISTANCE
            : ((cell + (step > 0 ? 1 : 0)) * cellSize - origin) * inverse;
    };
    const double inverseCellSize = 1.0 / cellSize;
    const double originX = rayOriginLocal.x * inverseCellSize, originZ = rayOriginLocal.z * inverseCellSize;
    const double directionX = rayDir.x * inverseCellSize, directionZ = rayDir.z * inverseCellSize;
    const auto height = [&](std::size_t index) -> double {
        return terrain.heightData[index] * terrain.maxHeight;
    };

    /// @see https://www.cse.yorku.ca/~amana/research/grid.pdf Amanatides/Woo, A Fast Voxel Traversal Algorithm for Ray Tracing.
    // XZ の通過セルだけを調べる。高さ場全体の最小値は不要。
    while (x >= 0 && z >= 0 && x < terrain.columns - 1 && z < terrain.rows - 1) {
        const double nextX = nextBoundary(x, stepX, rayOriginLocal.x, invX);
        const double nextZ = nextBoundary(z, stepZ, rayOriginLocal.z, invZ);
        const auto cellIndex = static_cast<std::size_t>(z) * (terrain.columns - 1) + x;
        if (cellIndex >= terrain.holeData.size() || !terrain.holeData[cellIndex]) {
            const auto i = static_cast<std::size_t>(z) * terrain.columns + x;
            const double h00 = height(i), h10 = height(i + 1);
            const double h01 = height(i + terrain.columns), h11 = height(i + terrain.columns + 1);
            const double u0 = originX - x, v0 = originZ - z;
            double nearest = INFINITE_DISTANCE;
            // Use cell-local coordinates so small cells do not shrink the front-face test determinant.
            const auto test = [&](double u, double v, double du, double dv, double h, double dhdu, double dhdv) {
                const double approach = rayDir.y - dhdu * du - dhdv * dv;
                if (!(approach < 0.0)) {
                    return;
                }
                const double distance = (h + dhdu * u + dhdv * v - rayOriginLocal.y) / approach;
                if (!(distance >= math::EPSILON && distance < nearest)) {
                    return;
                }
                const double hitU = u + distance * du, hitV = v + distance * dv;
                if (hitU >= 0.0 && hitV >= 0.0 && hitU + hitV <= 1.0) {
                    nearest = distance;
                }
            };
            test(u0, v0, directionX, directionZ, h00, h10 - h00, h01 - h00);
            test(1.0 - u0, 1.0 - v0, -directionX, -directionZ, h11, h01 - h11, h10 - h11);
            if (std::isfinite(nearest)) {
                outLocalHit = localRay.At(static_cast<float>(nearest));
                return true;
            }
        }
        if (std::min(nextX, nextZ) >= exit) {
            break;
        }
        if (nextX <= nextZ) {
            x += stepX;
        }
        if (nextZ <= nextX) {
            z += stepZ;
        }
    }
    return false;
}

bool RaycastTerrainScene(
    scene::Scene&       scene,
    const math::Ray&    ray,
    math::Vector3&      outHitWorld,
    scene::GameObject*& outGO)
{
    float bestT = 1e30f;
    scene::GameObject* bestGO = nullptr;
    math::Vector3 bestLocalHit;

    for (scene::EntityID eid : scene.GetEntities<scene::TerrainComponent>()) {
        auto* tc = scene.GetComponent<scene::TerrainComponent>(eid);
        auto* go = scene.GetGameObject(eid);
        if (!tc || !go || !tc->enabled || tc->heightData.empty()) {
            continue;
        }

        math::Vector3 localHit;
        if (!RaycastTerrainHeightfield(ray, *tc, go->transform, localHit)) {
            continue;
        }

        // 地形ごとにローカル空間が違うので、ワールドへ戻した距離で最近傍を選ぶ。
        const math::Vector3 hitWorld = ToTerrainWorld(go->transform, localHit);
        const math::Vector3 toHit = {
            hitWorld.x - ray.origin.x,
            hitWorld.y - ray.origin.y,
            hitWorld.z - ray.origin.z
        };
        const float t = math::Vector3::Dot(toHit, ray.direction);
        if (t < bestT) {
            bestT        = t;
            bestGO       = go;
            bestLocalHit = localHit;
        }
    }

    if (!bestGO) {
        return false;
    }

    outHitWorld = ToTerrainWorld(bestGO->transform, bestLocalHit);
    outGO = bestGO;
    return true;
}

} // namespace fbzz::editor
