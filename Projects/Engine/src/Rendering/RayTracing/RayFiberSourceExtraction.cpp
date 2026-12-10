/// @file    RayFiberSourceExtraction.cpp
/// @brief   RayTracing 拡張が、レイトレーシングで診断対象になる繊維の素材と形状を確認する。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RayTracingExtraction.hpp"
#include "../Extraction/Effects/RenderFiberExtraction.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>

namespace fbzz::scene::ray_tracing_extraction_detail {

namespace {

using namespace fiber_extraction_detail;

/// @brief 通常頂点とスキン頂点の違いを隠し、位置・法線・UV を添字で読む。
struct RayFiberVertexView {
    const renderer::Mesh& mesh;
    size_t count;

    explicit RayFiberVertexView(const renderer::Mesh& source)
        : mesh(source)
        , count(source.isSkinned ? source.cpuSkinnedVertices.size() : source.cpuVertices.size())
    {
    }

    math::Vector3 Position(size_t i) const { return mesh.isSkinned ? mesh.cpuSkinnedVertices[i].position : mesh.cpuVertices[i].position; }
    math::Vector3 Normal(size_t i) const { return mesh.isSkinned ? mesh.cpuSkinnedVertices[i].normal : mesh.cpuVertices[i].normal; }
    auto Uv(size_t i) const { return mesh.isSkinned ? mesh.cpuSkinnedVertices[i].uv : mesh.cpuVertices[i].uv; }
};

bool IsFiniteVector(math::Vector3 vector)
{
    return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
}

/// @brief 全頂点の位置・法線・UV が有限か。
bool HasOnlyFiniteVertices(const RayFiberVertexView& vertices)
{
    for (size_t i = 0; i < vertices.count; ++i) {
        const auto uv = vertices.Uv(i);
        if (!IsFiniteVector(vertices.Position(i)) || !IsFiniteVector(vertices.Normal(i))
            || !std::isfinite(uv.x) || !std::isfinite(uv.y)) {
            return false;
        }
    }
    return true;
}

/// @brief 三角形の 3 辺を数え、非有限値か 3 枚以上が共有する辺があれば false を返す。
bool CountTriangleEdges(const RayFiberVertexView& vertices, const uint32_t (&indices)[3],
    std::map<std::array<float, 6>, uint32_t>& edges)
{
    for (uint32_t edge = 0; edge < 3; ++edge) {
        const uint32_t firstVertex = indices[edge];
        const uint32_t secondVertex = indices[(edge + 1) % 3];
        const auto firstPosition = vertices.Position(firstVertex);
        const auto secondPosition = vertices.Position(secondVertex);
        auto firstEndpoint = std::array{firstPosition.x, firstPosition.y, firstPosition.z};
        auto secondEndpoint = std::array{secondPosition.x, secondPosition.y, secondPosition.z};
        if (secondEndpoint < firstEndpoint) {
            std::swap(firstEndpoint, secondEndpoint);
        }
        const auto deltaUv = vertices.Uv(secondVertex) - vertices.Uv(firstVertex);
        if (!std::isfinite((secondPosition - firstPosition).Length())
            || !std::isfinite(std::sqrt(deltaUv.x * deltaUv.x + deltaUv.y * deltaUv.y))) {
            return false;
        }
        if (++edges[{firstEndpoint[0], firstEndpoint[1], firstEndpoint[2],
                     secondEndpoint[0], secondEndpoint[1], secondEndpoint[2]}] > 2) {
            return false;
        }
    }
    return true;
}

/// @brief 全三角形を走査する。ブレードは面積を足し、フィンは辺の共有数を数える。不正があれば false を返す。
bool ScanRayFiberTriangles(const RayFiberVertexView& vertices, bool blades,
    std::map<std::array<float, 6>, uint32_t>& edges, float& area)
{
    const auto& cpuIndices = vertices.mesh.cpuIndices;
    for (size_t triangleOffset = 0; triangleOffset < cpuIndices.size(); triangleOffset += 3) {
        const uint32_t indices[]{cpuIndices[triangleOffset], cpuIndices[triangleOffset + 1], cpuIndices[triangleOffset + 2]};
        for (uint32_t index : indices) {
            if (index >= vertices.count || !IsFiniteVector(vertices.Position(index)) || !IsFiniteVector(vertices.Normal(index))) {
                return false;
            }
        }
        const auto face = math::Vector3::Cross(vertices.Position(indices[1]) - vertices.Position(indices[0]),
                                             vertices.Position(indices[2]) - vertices.Position(indices[0]));
        if (!IsFiniteVector(face)) {
            return false;
        }
        if (blades) {
            area += face.Length() * 0.5f;
            continue;
        }
        if (face.LengthSq() <= 1.0e-16f) {
            continue;
        }
        if (!CountTriangleEdges(vertices, indices, edges)) {
            return false;
        }
    }
    return true;
}

/// @brief ブレード生成の前提 (スキンでない・密度と幅が正の有限値) を満たすか。
bool HasValidBladeSettings(const renderer::Mesh& mesh, const FiberComponent& fiber)
{
    return !(mesh.isSkinned || !std::isfinite(fiber.m_bladeDensity)
        || fiber.m_bladeDensity <= 0 || !std::isfinite(fiber.m_bladeWidth) || fiber.m_bladeWidth <= 0);
}

/// @note BuildFiberFins と BuildFiberBlades の生成条件を個数だけで評価し、展開後の形状の確保と GPU 転送を省く。
bool HasRayFiberMesh(const renderer::Mesh& mesh, const FiberComponent& fiber,
                     renderer::ResourceHandle<renderer::BufferTag> vertices)
{
    if (!vertices.IsValid() || !mesh.indexBuffer.IsValid()) {
        return false;
    }
    if (fiber.m_mode == FiberRenderMode::SHELL) {
        return mesh.indexCount >= 3;
    }
    if (fiber.m_mode == FiberRenderMode::HYBRID && mesh.indexCount >= 3) {
        return true;
    }
    const bool blades = fiber.m_mode == FiberRenderMode::BLADE;
    if (!blades && fiber.m_mode != FiberRenderMode::FIN && fiber.m_mode != FiberRenderMode::HYBRID) {
        return false;
    }
    if (mesh.cpuIndices.size() % 3 != 0 || mesh.cpuIndices.size() > 600000) {
        return false;
    }
    if (blades && !HasValidBladeSettings(mesh, fiber)) {
        return false;
    }
    const RayFiberVertexView view(mesh);
    if (!blades && !HasOnlyFiniteVertices(view)) {
        return false;
    }
    std::map<std::array<float, 6>, uint32_t> edges;
    float area = 0;
    if (!ScanRayFiberTriangles(view, blades, edges, area)) {
        return false;
    }
    if (!blades) {
        return !edges.empty();
    }
    const float count = area * fiber.m_bladeDensity;
    return std::isfinite(area) && std::isfinite(count) && count >= 1 && count <= static_cast<float>(renderer::FIBER_MAX_BLADES);
}

/// @brief 地形の描画件数から、識別子ごとに描画できる繊維モードのビット集合を作る。
using TerrainFiberModes = std::unordered_map<uint64_t, uint8_t>;

constexpr uint8_t RAY_FIBER_SHELL = 1u << 0;
constexpr uint8_t RAY_FIBER_FIN = 1u << 1;
constexpr uint8_t RAY_FIBER_BLADE = 1u << 2;
constexpr std::array<uint8_t, 4> RAY_FIBER_MODE_MASKS{RAY_FIBER_SHELL, RAY_FIBER_FIN, RAY_FIBER_SHELL | RAY_FIBER_FIN, RAY_FIBER_BLADE};

TerrainFiberModes BuildTerrainFiberModes(const renderer::EffectRenderInputs& extracted)
{
    TerrainFiberModes modes;
    for (const auto& surface : extracted.fibers) {
        if (!surface.identity) {
            continue;
        }
        uint8_t mask = 0;
        if (surface.vertices.IsValid() && surface.indices.IsValid() && surface.indexCount >= 3) {
            mask |= RAY_FIBER_SHELL;
        }
        if (surface.fins.m_vertices.IsValid() && surface.fins.m_indices.IsValid() && surface.fins.m_indexCount > 0) {
            mask |= RAY_FIBER_FIN;
        }
        if (surface.blades.m_blades.IsValid() && surface.blades.m_bladeCount > 0) {
            mask |= RAY_FIBER_BLADE;
        }
        if (mask) {
            modes[surface.identity] |= mask;
        }
    }
    return modes;
}

/// @brief スキンなしの MeshRenderer が繊維を描画できるか。
bool HasRenderableFiberOnMesh(GameObject& owner, const FiberComponent& fiber)
{
    const auto* mesh = owner.GetComponent<MeshRenderer>();
    if (!mesh || !mesh->enabled || !mesh->mesh || mesh->mesh->isSkinned) {
        return false;
    }
    return HasRayFiberMesh(*mesh->mesh, fiber, mesh->mesh->vertexBuffer);
}

/// @brief SkinnedMeshRenderer の可視なサブメッシュのどれかが繊維を描画できるか。
bool HasRenderableFiberOnSkinned(GameObject& owner, const FiberComponent& fiber)
{
    const auto* skinnedRenderer = owner.GetComponent<SkinnedMeshRenderer>();
    if (!skinnedRenderer || !skinnedRenderer->enabled || !skinnedRenderer->model) {
        return false;
    }
    const auto* baseMaterial = owner.GetComponent<MaterialComponent>();
    for (size_t slot = 0; slot < skinnedRenderer->SubmeshCount(); ++slot) {
        const auto* mesh = skinnedRenderer->SubmeshMesh(slot);
        if (!mesh || (baseMaterial && !baseMaterial->SlotAt(slot).visible)) {
            continue;
        }
        if (HasRayFiberMesh(*mesh, fiber, skinnedRenderer->ResolveSlotVertexBuffer(slot, mesh->vertexBuffer))) {
            return true;
        }
    }
    return false;
}

/// @brief 常駐地形が、この繊維のモードを描画できるか。地形の描画件数表は最初に必要になったときだけ作る。
bool HasRenderableFiberOnTerrain(GameObject& owner, const FiberComponent& fiber,
    const renderer::EffectRenderInputs& extracted, std::optional<TerrainFiberModes>& terrainModes)
{
    const auto* terrain = owner.GetComponent<TerrainComponent>();
    if (!terrain || !terrain->enabled || !fiber.m_renderIdentity) {
        return false;
    }
    // 頂点アルファとシードによる除外を反映した常駐地形の描画件数を再利用し、診断用のパッチ生成を省く。
    if (!terrainModes) {
        terrainModes = BuildTerrainFiberModes(extracted);
    }
    const auto modes = terrainModes->find(fiber.m_renderIdentity);
    const auto mode = static_cast<size_t>(fiber.m_mode);
    return modes != terrainModes->end() && mode < RAY_FIBER_MODE_MASKS.size()
        && (modes->second & RAY_FIBER_MODE_MASKS[mode]) != 0;
}

}

void ExtractRayFiberSources(Scene& scene, renderer::ResourceManager& resources,
    const renderer::EffectRenderInputs& extracted, renderer::RayEffectPayload& output, uint64_t frameCount)
{
    auto& cache = GetFiberResources(resources, frameCount);
    std::optional<TerrainFiberModes> terrainModes;
    for (EntityID entity : scene.GetEntities<FiberComponent>()) {
        auto* ownerObject = scene.GetGameObject(entity);
        const auto* fiber = ownerObject ? ownerObject->GetComponent<FiberComponent>() : nullptr;
        if (!ownerObject || !ownerObject->activeInHierarchy() || !fiber || !fiber->m_enabled || fiber->m_materialPath.empty()) {
            continue;
        }
        const auto& material = GetFiberMaterial(cache, resources, fiber->m_materialPath, frameCount);
        if (!material.m_valid) {
            continue;
        }
        const auto settings = ApplyFiberOverrides(material.m_settings, *fiber, cache, resources);
        if (settings.m_length <= 0 || settings.m_density <= 0) {
            continue;
        }
        const bool hasRenderableFiber = HasRenderableFiberOnMesh(*ownerObject, *fiber)
            || HasRenderableFiberOnSkinned(*ownerObject, *fiber)
            || HasRenderableFiberOnTerrain(*ownerObject, *fiber, extracted, terrainModes);
        if (hasRenderableFiber) {
            const uint32_t layerMask = ownerObject->layer >= 0 && ownerObject->layer < 32 ? uint32_t{1} << ownerObject->layer : 0;
            output.unsupportedEffects.push_back({entity.index, entity.generation, layerMask,
                renderer::RenderRayUnsupportedEffect::FIBER});
        }
    }
}

} // namespace fbzz::scene::ray_tracing_extraction_detail
