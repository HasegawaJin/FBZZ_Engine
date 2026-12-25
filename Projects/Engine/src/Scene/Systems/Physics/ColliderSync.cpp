/// @file    ColliderSync.cpp
/// @brief   ColliderComponent と physics::Collider の同期処理の実体。
/// @author  Hasegawa Jin
/// @date    2026-08-14

/// @note PhysicsSystem と DebugCollidersPass が同じ衝突形状を使うための共通基盤。
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include "Engine/Scene/Systems/Physics/ColliderSync.hpp"
#include "../Geometry/TerrainHeightHelpers.hpp"

#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/GameObject.hpp"
#include "Engine/Scene/Components/Geometry/MeshRenderer.hpp"
#include "Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp"
#include "Engine/Scene/Components/Terrain/TerrainComponent.hpp"
#include "Engine/Scene/Components/Terrain/TerrainGridComponent.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <Engine/Asset/Terrain/TerrainSurfaceGeometry.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace fbzz::scene {

using terrain_height_detail::TerrainNeighbors;
using terrain_height_detail::SampleStitchedTerrainHeight;

namespace {

math::Vector3 ComponentScale(const math::Vector3& a, const math::Vector3& b)
{
    return { a.x * b.x, a.y * b.y, a.z * b.z };
}

TerrainNeighbors ResolveTerrainNeighbors(Scene& scene, EntityID eid)
{
    // 親ごと無効化された Grid は使わない (描画側の TerrainRenderPass と同じ規則)。
    const TerrainGridComponent* terrainGrid = terrain_height_detail::FindActiveTerrainGrid(scene);
    int gx = 0;
    int gz = 0;
    if (!terrainGrid || !terrainGrid->TryGetGridPos(eid, gx, gz)) {
        return {};
    }
    return terrain_height_detail::ResolveTerrainNeighborTiles(scene, *terrainGrid, gx, gz);
}

std::vector<float> BuildColliderHeightData(Scene& scene, GameObject& go, const TerrainComponent& terrain)
{
    const TerrainNeighbors neighbors = ResolveTerrainNeighbors(scene, go.GetID());
    std::vector<float> heights;
    heights.resize(static_cast<size_t>(terrain.rows) * static_cast<size_t>(terrain.columns));

    for (int z = 0; z < terrain.rows; ++z) {
        for (int x = 0; x < terrain.columns; ++x) {
            const float worldHeight = SampleStitchedTerrainHeight(terrain, neighbors, x, z);
            heights[static_cast<size_t>(z) * static_cast<size_t>(terrain.columns) + static_cast<size_t>(x)] =
                terrain.maxHeight != 0.0f ? worldHeight / terrain.maxHeight : 0.0f;
        }
    }
    return heights;
}

/// @note ソースは MeshRenderer → SkinnedMeshRenderer → 明示 meshPath の優先順で解決する。
const renderer::Mesh* ResolveColliderSourceMesh(GameObject& go,
                                                const std::string& meshPath,
                                                int                meshIndex)
{
    const renderer::Mesh* mesh = nullptr;
    if (auto* meshRenderer = go.GetComponent<MeshRenderer>()) {
        mesh = meshRenderer->mesh;
    }
    if (!mesh) {
        if (auto* skinned = go.GetComponent<SkinnedMeshRenderer>()) {
            if (!skinned->model && !skinned->modelPath.empty()) {
                skinned->model = asset::AssetManager::LoadAndGet<asset::Model>(skinned->modelPath);
            }
            // 見た目と衝突形状を合わせるため、Renderer 内のローカルスロットを使い、無指定時は先頭を選ぶ。
            if (skinned->model) {
                const size_t submesh = meshIndex >= 0 ? static_cast<size_t>(meshIndex) : 0u;
                mesh = skinned->SubmeshMesh(submesh);
            }
        }
    }
    if (!mesh && !meshPath.empty()) {
        if (auto* model = asset::AssetManager::LoadAndGet<asset::Model>(meshPath)) {
            if (meshIndex >= 0 && meshIndex < static_cast<int>(model->meshes.size())) {
                mesh = model->meshes[static_cast<size_t>(meshIndex)].get();
            }
        }
    }
    return mesh;
}

}

GameObject* FindColliderBodyOwner(GameObject& go, const ColliderComponent& col)
{
    const auto hasBody = [](GameObject& object) {
        const auto* component = object.GetComponent<RigidBodyComponent>();
        return component && component->enabled && component->rigidBody;
    };
    if (hasBody(go)) {
        return &go;
    }
    if (!col.attachToParentBody) {
        return nullptr;
    }
    for (GameObject* parent = go.GetParent(); parent; parent = parent->GetParent()) {
        if (hasBody(*parent)) {
            return parent;
        }
    }
    return nullptr;
}

math::Vector3 ColliderTransformScale(const GameObject& go)
{
    return go.transform.worldScale;
}

math::Vector3 ColliderCenterOffset(const GameObject& go, const ColliderComponent& col)
{
    return ComponentScale(col.center, go.transform.worldScale);
}

math::Vector3 ColliderWorldCenter(const GameObject& go, const ColliderComponent& col)
{
    return go.transform.worldPosition + go.transform.worldRotation * ColliderCenterOffset(go, col);
}

namespace {

/// @note 反転スケールでも物理形状の寸法は正のまま扱う。
[[nodiscard]] math::Vector3 AbsScale(const math::Vector3& scale)
{
    return { std::abs(scale.x), std::abs(scale.y), std::abs(scale.z) };
}

/// @note 球を最大スケールへ合わせ、大きい軸でメッシュがコライダーからはみ出すことを防ぐ。
[[nodiscard]] float MaxAxis(const math::Vector3& v)
{
    return std::max({ v.x, v.y, v.z });
}

physics::AABBCollider MakePrimitiveShape(const AabbColliderComponent& col, const math::Vector3& scale)
{
    return physics::AABBCollider(ComponentScale(col.size * 0.5f, AbsScale(scale)));
}

physics::OBBCollider MakePrimitiveShape(const BoxColliderComponent& col, const math::Vector3& scale)
{
    return physics::OBBCollider(ComponentScale(col.size * 0.5f, AbsScale(scale)));
}

physics::SphereCollider MakePrimitiveShape(const SphereColliderComponent& col, const math::Vector3& scale)
{
    return physics::SphereCollider(col.radius * MaxAxis(AbsScale(scale)));
}

physics::CapsuleCollider MakePrimitiveShape(const CapsuleColliderComponent& col, const math::Vector3& scale)
{
    const auto absolute = AbsScale(scale);
    return physics::CapsuleCollider(col.radius * std::max(absolute.x, absolute.z), col.halfHeight * absolute.y);
}

physics::CylinderCollider MakePrimitiveShape(const CylinderColliderComponent& col, const math::Vector3& scale)
{
    const auto absolute = AbsScale(scale);
    return physics::CylinderCollider(col.radius * std::max(absolute.x, absolute.z), col.halfHeight * absolute.y);
}

template<typename T>
void MergePrimitiveBounds(GameObject& go, physics::AABB& bounds, bool& found)
{
    const auto* component = go.GetComponent<T>();
    if (!component) {
        return;
    }
    auto shape = MakePrimitiveShape(*component, go.transform.worldScale);
    shape.Update(ColliderWorldCenter(go, *component), go.transform.worldRotation);
    const auto candidate = shape.GetAABB();
    bounds = found ? bounds.Merge(candidate) : candidate;
    found = true;
}

}

bool TryGetPrimitiveColliderBounds(GameObject& go, physics::AABB& outBounds)
{
    if (!go.IsValid()) {
        return false;
    }
    physics::AABB bounds{};
    bool found = false;
    MergePrimitiveBounds<SphereColliderComponent>(go, bounds, found);
    MergePrimitiveBounds<CapsuleColliderComponent>(go, bounds, found);
    MergePrimitiveBounds<BoxColliderComponent>(go, bounds, found);
    MergePrimitiveBounds<AabbColliderComponent>(go, bounds, found);
    MergePrimitiveBounds<CylinderColliderComponent>(go, bounds, found);
    if (!found) {
        return false;
    }
    outBounds = bounds;
    return true;
}

void SyncColliderShape(ColliderComponent&, const math::Vector3&) {}

/// @brief 既存の Collider が同じ種類ならそれを返し、違えば引数から作り直して返す。
/// @param[in,out] col  Collider を所有するコンポーネント
/// @param[in]     type Shape に対応する Collider の種類
/// @param[in]     args Shape の生成に使う寸法
/// @return col.collider が指す Shape
template <typename Shape, typename... Args>
Shape& EnsureShape(ColliderComponent& col, physics::ColliderType type, const Args&... args)
{
    if (!col.collider || col.collider->GetType() != type) {
        col.collider = std::make_unique<Shape>(args...);
    }
    return static_cast<Shape&>(*col.collider);
}

void SyncColliderShape(AabbColliderComponent& col, const math::Vector3& worldScale)
{
    const math::Vector3 half = MakePrimitiveShape(col, worldScale).m_halfExtents;
    EnsureShape<physics::AABBCollider>(col, physics::ColliderType::AABB, half).m_halfExtents = half;
}

void SyncColliderShape(BoxColliderComponent& col, const math::Vector3& worldScale)
{
    const math::Vector3 half = MakePrimitiveShape(col, worldScale).m_halfExtents;
    EnsureShape<physics::OBBCollider>(col, physics::ColliderType::OBB, half).m_halfExtents = half;
}

void SyncColliderShape(SphereColliderComponent& col, const math::Vector3& worldScale)
{
    // 球は半径 1 つしか持てない。非一様スケールでは最大軸に合わせて包む。
    const float radius = MakePrimitiveShape(col, worldScale).m_radius;
    EnsureShape<physics::SphereCollider>(col, physics::ColliderType::SPHERE, radius).m_radius = radius;
}

/// @brief Y 軸のカプセル / 円柱の半径と半長を反映する。
/// @note 半径は水平 2 軸の大きい方、円柱部の半長は Y。
template <typename Shape, typename Component>
void SyncYAxisShape(Component& col, physics::ColliderType type, const math::Vector3& worldScale)
{
    const auto scaled = MakePrimitiveShape(col, worldScale);
    Shape& shape = EnsureShape<Shape>(col, type, scaled.m_radius, scaled.m_halfHeight);
    shape.m_radius = scaled.m_radius;
    shape.m_halfHeight = scaled.m_halfHeight;
}

void SyncColliderShape(CapsuleColliderComponent& col, const math::Vector3& worldScale)
{
    SyncYAxisShape<physics::CapsuleCollider>(col, physics::ColliderType::CAPSULE, worldScale);
}

void SyncColliderShape(CylinderColliderComponent& col, const math::Vector3& worldScale)
{
    SyncYAxisShape<physics::CylinderCollider>(col, physics::ColliderType::CYLINDER, worldScale);
}

void SyncMeshCollider(GameObject& go, MeshColliderComponent& col)
{
    if (col.collider) {
        return;
    }

    const renderer::Mesh* mesh = ResolveColliderSourceMesh(go, col.meshPath, col.meshIndex);
    if (!mesh || mesh->cpuVertices.empty() || mesh->cpuIndices.empty()) {
        return;
    }

    std::vector<math::Vector3> positions;
    positions.reserve(mesh->cpuVertices.size());
    for (const auto& vertex : mesh->cpuVertices) {
        positions.push_back(vertex.position);
    }
    col.collider = std::make_unique<physics::TriangleMeshCollider>(positions, mesh->cpuIndices);
}

void SyncConvexHullCollider(GameObject& go, ConvexHullColliderComponent& col)
{
    if (col.collider) {
        return;
    }

    const renderer::Mesh* mesh = ResolveColliderSourceMesh(go, col.meshPath, col.meshIndex);
    if (!mesh || mesh->cpuVertices.empty()) {
        return;
    }

    std::vector<math::Vector3> positions;
    positions.reserve(mesh->cpuVertices.size());
    for (const auto& vertex : mesh->cpuVertices) {
        positions.push_back(vertex.position);
    }
    col.collider = std::make_unique<physics::ConvexHullCollider>(std::move(positions));
}

void SyncTerrainCollider(Scene& scene, GameObject& go, TerrainColliderComponent& col)
{
    auto* terrain = go.GetComponent<TerrainComponent>();
    if (!terrain || !terrain->enabled || terrain->heightData.empty()
        || !IsValidTerrainSurfaceGeometry(terrain->surfacePositions, terrain->surfaceIndices)) {
        col.collider.reset();
        return;
    }

    if (terrain->colliderDirty || !col.collider) {
        const std::vector<float> colliderHeights = BuildColliderHeightData(scene, go, *terrain);
        // 大きさの合わない穴マスクは «穴なし» として渡さない。
        /// @see Docs/design/terrain-layers.md §4 穴
        std::vector<std::uint8_t> colliderHoles;
        if (terrain->holeData.size() == terrain->CellCount()) {
            colliderHoles = terrain->holeData;
        }
        if (!terrain->surfaceIndices.empty()) {
            std::vector<math::Vector3> positions;
            std::vector<uint32_t> indices;
            positions.reserve(terrain->heightData.size() + terrain->surfacePositions.size());
            for (int z = 0; z < terrain->rows; ++z) for (int x = 0; x < terrain->columns; ++x)
                positions.push_back({x * terrain->cellSize,
                    colliderHeights[static_cast<size_t>(z) * terrain->columns + x] * terrain->maxHeight, z * terrain->cellSize});
            for (int z = 0; z < terrain->rows - 1; ++z) for (int x = 0; x < terrain->columns - 1; ++x) {
                if (terrain->IsHoleCell(x, z)) {
                    continue;
                }
                const auto a = static_cast<uint32_t>(z * terrain->columns + x), b = a + terrain->columns;
                indices.insert(indices.end(), {a, b, a + 1, a + 1, b, b + 1});
            }
            const auto offset = static_cast<uint32_t>(positions.size());
            positions.insert(positions.end(), terrain->surfacePositions.begin(), terrain->surfacePositions.end());
            for (uint32_t index : terrain->surfaceIndices) {
                indices.push_back(offset + index);
            }
            col.collider = std::make_unique<physics::TriangleMeshCollider>(positions, indices);
        } else if (auto* hf = col.collider
                && col.collider->GetType() == physics::ColliderType::HEIGHT_FIELD
                ? static_cast<physics::HeightFieldCollider*>(col.collider.get())
                : nullptr) {
            // 既存 HeightFieldCollider に再適用して BVH を再構築する (WorldHandle を維持できる)。
            hf->Rebuild(colliderHeights,
                        terrain->rows, terrain->columns,
                        terrain->cellSize, terrain->maxHeight,
                        std::move(colliderHoles));
        } else {
            col.collider = std::make_unique<physics::HeightFieldCollider>(
                colliderHeights,
                terrain->rows, terrain->columns,
                terrain->cellSize, terrain->maxHeight,
                std::move(colliderHoles));
        }
        terrain->colliderDirty = false;
    }
}

void UpdateColliderPose(GameObject& go, ColliderComponent& col, bool useTransformScale)
{
    if (!col.collider) {
        return;
    }

    const math::Vector3 worldCenter = ColliderWorldCenter(go, col);
    const GameObject* bodyOwner = FindColliderBodyOwner(go, col);
    const math::Quaternion worldRotation = bodyOwner ? bodyOwner->transform.worldRotation : go.transform.worldRotation;
    const math::Vector3 scale = useTransformScale ? go.transform.worldScale : math::Vector3::ONE;

    switch (col.collider->GetType()) {
    case physics::ColliderType::TRIANGLE_MESH:
        static_cast<physics::TriangleMeshCollider*>(col.collider.get())
            ->UpdateWithScale(worldCenter, worldRotation, scale);
        break;
    case physics::ColliderType::CONVEX_HULL:
        static_cast<physics::ConvexHullCollider*>(col.collider.get())
            ->UpdateWithScale(worldCenter, worldRotation, scale);
        break;
    case physics::ColliderType::HEIGHT_FIELD:
        // 地形は useTransformScale を持たないため常に Transform スケールを適用する。
        static_cast<physics::HeightFieldCollider*>(col.collider.get())
            ->UpdateWithScale(worldCenter, worldRotation, go.transform.worldScale);
        break;
    default:
        // 基本形状の寸法には SyncColliderShape でスケールを反映済みなので、二重に掛けない。
        col.collider->Update(worldCenter, worldRotation);
        break;
    }
}

}
