/// @file    RaySceneBuilder.cpp
/// @brief   全カメラ共通の描画候補から用途 mask 付きの静的レイ入力を収集する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/RayTracing/Scene/RayScene.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <cmath>
#include <functional>
#include <optional>
#include <unordered_map>

namespace fbzz::renderer {
namespace {

bool MatchesLayer(uint32_t layer, uint32_t mask)
{
    return layer < 32 && (mask & (uint32_t{1} << layer)) != 0;
}

bool ValidTransform(const math::Matrix4& transform)
{
    for (const auto& row : transform.m) {
        for (float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    if (transform.m[3][0] != 0 || transform.m[3][1] != 0
        || transform.m[3][2] != 0 || transform.m[3][3] != 1) {
        return false;
    }
    const auto& m = transform.m;
    const double determinant = static_cast<double>(m[0][0]) * (static_cast<double>(m[1][1]) * m[2][2] - static_cast<double>(m[1][2]) * m[2][1])
        - static_cast<double>(m[0][1]) * (static_cast<double>(m[1][0]) * m[2][2] - static_cast<double>(m[1][2]) * m[2][0])
        + static_cast<double>(m[0][2]) * (static_cast<double>(m[1][0]) * m[2][1] - static_cast<double>(m[1][1]) * m[2][0]);
    return std::isfinite(determinant) && determinant != 0;
}

template<typename T>
void DiagnoseUnsupported(const std::vector<T>& input, RayScene& output)
{
    for (const auto& value : input) {
        if (MatchesLayer(value.layer, output.layerMask)) {
            output.diagnostics.push_back({{output.sceneGeneration, 0, 0}, UINT32_MAX,
                RaySceneIssue::NONMESH_GEOMETRY_UNSUPPORTED});
        }
    }
}

/// @note Only resolved empty counts prove absence; camera bounds, distance, LOD ratios and unknown modes do not.
bool HasResolvedFiberGeometry(const RenderFiberInput& fiber)
{
    if (!std::isfinite(fiber.material.m_length) || !std::isfinite(fiber.material.m_density)) {
        return true;
    }
    if (fiber.material.m_length <= 0 || fiber.material.m_density <= 0) {
        return false;
    }
    const bool shell = (fiber.vertices.IsValid() || (fiber.skinned && fiber.skinnedVertices.IsValid()))
        && fiber.indices.IsValid() && fiber.indexCount >= 3;
    const bool fin = fiber.fins.m_vertices.IsValid() && fiber.fins.m_indices.IsValid() && fiber.fins.m_indexCount > 0;
    switch (fiber.settings.m_mode) {
    case FiberRenderMode::SHELL:
        return shell;
    case FiberRenderMode::FIN:
        return fin;
    case FiberRenderMode::HYBRID:
        return shell || fin;
    case FiberRenderMode::BLADE:
        return !fiber.skinned && fiber.blades.m_blades.IsValid() && fiber.blades.m_bladeCount > 0;
    }
    return true;
}

RaySceneIssue GeometryIssue(const RenderObject& object, const RenderMeshItem& item, const RaySceneBuildOptions& options)
{
    if (object.skinned && (!item.Geometry().deformedVertexBuffer.IsValid() || item.Geometry().deformedContentVersion == 0)) {
        return RaySceneIssue::SKINNED_UNSUPPORTED;
    }
    if (!item.material.valid) {
        return RaySceneIssue::MATERIAL_UNRESOLVED;
    }
    if (!RayMaterialOf(item.material).capabilities.staticGeometry) {
        return RaySceneIssue::CUSTOM_GEOMETRY_UNSUPPORTED;
    }
    if (!IsOpaqueBlend(item.material.capabilities.blend)) {
        return RaySceneIssue::TRANSPARENT_UNSUPPORTED;
    }
    if (RayMaterialOf(item.material).capabilities.opacity != RayOpacity::OPAQUE_SURFACE
        && !(RayMaterialOf(item.material).capabilities.opacity == RayOpacity::ALPHA_TEST && RayMaterialOf(item.material).surface.standardSurfaceSupported)) {
        return RaySceneIssue::ALPHA_TEST_UNSUPPORTED;
    }
    if (RayMaterialOf(item.material).surface.dielectric.transmission != 0
        && (!options.allowSolidDielectrics || !RayMaterialOf(item.material).surface.solidDielectricSupported)) {
        return RaySceneIssue::SOLID_DIELECTRIC_UNSUPPORTED;
    }
    if (item.Geometry().vertexContentVersion == 0 || (item.Geometry().indexBuffer.IsValid() && item.Geometry().indexContentVersion == 0)) {
        return RaySceneIssue::CONTENT_VERSION_UNAVAILABLE;
    }
    return RaySceneIssue::INVALID_GEOMETRY;
}

/// 材質が静的ジオメトリ・不透明ブレンド・対応する不透明度・対応する誘電体の条件を満たすかを返す。
bool IsMaterialCollectible(const RenderMeshItem& item, const RaySceneBuildOptions& options)
{
    return item.material.valid && RayMaterialOf(item.material).capabilities.staticGeometry
        && IsOpaqueBlend(item.material.capabilities.blend)
        && (RayMaterialOf(item.material).capabilities.opacity == RayOpacity::OPAQUE_SURFACE
            || (RayMaterialOf(item.material).capabilities.opacity == RayOpacity::ALPHA_TEST && RayMaterialOf(item.material).surface.standardSurfaceSupported))
        && (RayMaterialOf(item.material).surface.dielectric.transmission == 0
            || (options.allowSolidDielectrics && RayMaterialOf(item.material).surface.solidDielectricSupported));
}

/// 頂点形式 (位置の読める間隔とオフセット) と三角形の範囲が妥当かを返す。
bool IsGeometryRangeCollectible(const RenderObject& object, const RenderMeshItem& item)
{
    const auto vertices = object.skinned ? item.Geometry().deformedVertexBuffer : item.Geometry().vertexBuffer;
    const auto version = object.skinned ? item.Geometry().deformedContentVersion : item.Geometry().vertexContentVersion;
    const auto stride = object.skinned ? sizeof(Vertex) : item.Geometry().vertexStride;
    return vertices.IsValid() && version != 0
        && stride >= 12 && stride % 4 == 0
        && item.Geometry().vertexPositionOffset % 4 == 0 && item.Geometry().vertexPositionOffset <= stride - 12
        && item.Geometry().vertexCount != 0 && (item.Geometry().indexBuffer.IsValid()
            ? item.Geometry().indexContentVersion != 0 && item.Geometry().indexCount != 0 && item.Geometry().indexCount % 3 == 0
            : item.Geometry().indexCount == 0 && item.Geometry().vertexCount % 3 == 0);
}

bool CanCollect(const RenderObject& object, const RenderMeshItem& item, const RaySceneBuildOptions& options)
{
    const bool deformed = object.skinned && item.Geometry().deformedVertexBuffer.IsValid() && item.Geometry().deformedContentVersion != 0;
    return (!object.skinned || deformed) && IsMaterialCollectible(item, options)
        && IsGeometryRangeCollectible(object, item);
}

/// レイシーンの収集中に共有する状態。
struct SceneCollector {
    const RenderInputs& scene; ///< 収集元の描画入力。
    const RaySceneBuildOptions& options; ///< 収集の条件。
    RayScene& output; ///< 収集結果の書き込み先。
    std::unordered_map<RayGeometryKey, uint32_t, RayGeometryKeyHash> geometryIndices; ///< 形状キーから形状の添字への対応。
};

/// LOD の選択が解決できなかったオブジェクトを診断へ記録する。
void DiagnoseLodSelection(const RenderInputs& scene, const RaySceneBuildOptions& options, RayScene& output)
{
    for (const auto& diagnostic : RayLodDiagnosticsOf(scene.View())) {
        if ((diagnostic.layerMask & options.layerMask) != 0) {
            output.diagnostics.push_back({{scene.sceneGeneration, diagnostic.sourceIndex,
                diagnostic.sourceGeneration}, UINT32_MAX, RaySceneIssue::LOD_SELECTION_UNRESOLVED});
        }
    }
}

/// オブジェクトが収集の対象になるかを調べ、問題があれば診断へ記録する。
/// @return 収集するなら true。見えない・診断済みなら false。
bool IsObjectCollectible(const RenderInputs& scene, const RenderObject& object, const RayObjectId& objectId,
    RayScene& output)
{
    if (object.lodSelectionCameraIndependent) {
        output.diagnostics.push_back({objectId, UINT32_MAX, RaySceneIssue::LOD_SELECTION_UNRESOLVED});
        return false;
    }
    if (!object.lodZeroVisible) {
        return false;
    }
    if (object.firstItem > scene.items.size() || object.itemCount > scene.items.size() - object.firstItem) {
        output.diagnostics.push_back({objectId, UINT32_MAX, RaySceneIssue::INVALID_OBJECT_RANGE});
        return false;
    }
    if (!ValidTransform(object.world)) {
        output.diagnostics.push_back({objectId, UINT32_MAX, RaySceneIssue::INVALID_TRANSFORM});
        return false;
    }
    return true;
}

/// 形状のキーを作る。スキンありは変形後の頂点バッファを使う。
RayGeometryKey MakeRayGeometryKey(const RenderObject& object, const RenderMeshItem& item, bool opaque, bool doubleSided)
{
    return RayGeometryKey{object.skinned ? item.Geometry().deformedVertexBuffer : item.Geometry().vertexBuffer, item.Geometry().indexBuffer,
        object.skinned ? item.Geometry().deformedContentVersion : item.Geometry().vertexContentVersion,
        item.Geometry().indexContentVersion, object.skinned ? static_cast<uint32_t>(sizeof(Vertex)) : item.Geometry().vertexStride, 0, item.Geometry().vertexCount,
        item.Geometry().vertexPositionOffset, 0, item.Geometry().indexCount,
        opaque, doubleSided};
}

/// 形状を (未登録なら) 登録し、アイテム 1 つをレイのインスタンスとして追加する。
void AddRayInstance(SceneCollector& collector, const RenderObject& object, const RayObjectId& objectId,
    const RenderMeshItem& item, uint32_t sourceItem)
{
    auto& output = collector.output;
    const auto& options = collector.options;
    const bool dielectric = RayMaterialOf(item.material).surface.dielectric.transmission != 0.0f;
    const bool opaque = RayMaterialOf(item.material).capabilities.opacity == RayOpacity::OPAQUE_SURFACE
        && !(options.hybridCandidatePolicy && dielectric);
    const bool doubleSided = options.hybridCandidatePolicy ? dielectric : item.material.doubleSided;
    RayGeometryKey key = MakeRayGeometryKey(object, item, opaque, doubleSided);
    const auto [geometry, inserted] = collector.geometryIndices.emplace(key,
        static_cast<uint32_t>(output.geometries.size()));
    if (inserted) {
        output.geometries.push_back({key, {key.vertices, key.indices, key.firstVertex,
            key.vertexCount, key.positionOffset, key.firstIndex, key.indexCount, key.opaque}});
        output.geometries.back().triangles.preparedSkinning = item.Geometry().preparedSkinning;
        output.geometries.back().triangles.preparedSkinningRow = item.Geometry().preparedSkinningWrite;
    }
    RaySceneInstance instance;
    instance.objectId = objectId;
    instance.geometryIndex = geometry->second;
    instance.denseInstanceId = static_cast<uint32_t>(output.instances.size());
    instance.sourceItem = sourceItem;
    instance.sourceSubmesh = item.Geometry().sourceSubmesh;
    instance.materialSlot = item.Geometry().materialSlot;
    instance.surface = RayMaterialOf(item.material).surface;
    instance.world = object.world;
    instance.previousWorld = object.previousWorld;
    instance.doubleSided = doubleSided;
    if (!object.castShadows) {
        instance.mask &= static_cast<uint8_t>(~RAY_SHADOW_MASK);
    }
    output.instances.push_back(instance);
}

/// オブジェクトのアイテム 1 つを検証し、収集できればインスタンスとして追加する。問題は診断へ記録する。
void CollectItem(SceneCollector& collector, const RenderObject& object, uint32_t objectIndex,
    const RayObjectId& objectId, uint32_t sourceItem)
{
    auto& output = collector.output;
    const auto& options = collector.options;
    const auto& capturedItem = collector.scene.items[sourceItem];
    if (!capturedItem.slotVisible || RayMaterialOf(capturedItem.material).capabilities.opacity == RayOpacity::EMPTY) {
        return;
    }
    std::optional<RenderMeshItem> resolvedItem;
    const auto& capturedGeometry = capturedItem.Geometry();
    if (object.skinned && capturedGeometry.preparedSkinning) {
        resolvedItem = capturedItem;
        auto& geometry = resolvedItem->EditGeometry();
        if (!ResolvePreparedSkinningOutput(capturedGeometry.preparedSkinning, capturedGeometry.preparedSkinningWrite,
            geometry.deformedVertexBuffer, &geometry.deformedContentVersion)) {
            output.diagnostics.push_back({objectId, sourceItem, RaySceneIssue::SKINNED_UNSUPPORTED});
            return;
        }
    }
    const auto& item = resolvedItem ? *resolvedItem : capturedItem;
    if (!RayMaterialOf(item.material).surface.standardSurfaceSupported
        && !(options.allowSolidDielectrics && RayMaterialOf(item.material).surface.solidDielectricSupported)) {
        output.surfaceDiagnostics.push_back({objectId, sourceItem,
            RayMaterialOf(item.material).surface.solidDielectricSupported
                ? SurfaceMaterialIssue::SOLID_DIELECTRIC_UNSUPPORTED : RayMaterialOf(item.material).surface.issue});
    }
    if (item.Geometry().objectIndex != objectIndex || !CanCollect(object, item, options)) {
        output.diagnostics.push_back({objectId, sourceItem, item.Geometry().objectIndex != objectIndex
            ? RaySceneIssue::INVALID_OBJECT_RANGE : GeometryIssue(object, item, options)});
        return;
    }
    if (output.instances.size() >= (1u << 24)) {
        output.diagnostics.push_back({objectId, sourceItem, RaySceneIssue::INSTANCE_LIMIT_EXCEEDED});
        return;
    }
    AddRayInstance(collector, object, objectId, item, sourceItem);
}

/// メッシュ以外 (地形・水・軌跡・パーティクル・ファイバー・デカールなど) の描画を、被覆を失う診断として記録する。
void DiagnoseNonMeshGeometry(const RenderInputs& scene, RayScene& output)
{
    DiagnoseUnsupported(scene.View().terrains, output);
    DiagnoseUnsupported(scene.View().water, output);
    DiagnoseUnsupported(scene.View().trails, output);
    DiagnoseUnsupported(scene.View().meshTrails, output);
    // Resident raster instances are not yet TLAS instances; report coverage loss instead of silently omitting trees from ray reflections/shadows.
    for (const auto& source : scene.View().instances) {
        if (MatchesLayer(source.layer,output.layerMask) && source.data
            && std::any_of(source.data->placements.begin(),source.data->placements.end(),[](const auto& value){return value.active;})) {
            output.diagnostics.push_back({{source.identity[0],static_cast<uint32_t>(source.identity[1]),static_cast<uint32_t>(source.identity[1]>>32)},
                UINT32_MAX,RaySceneIssue::NONMESH_GEOMETRY_UNSUPPORTED});
        }
    }
    for (const auto& source : RayUnsupportedEffectsOf(scene.View())) {
        if ((source.layerMask & output.layerMask) != 0) {
            output.diagnostics.push_back({{output.sceneGeneration, source.sourceIndex, source.sourceGeneration},
                UINT32_MAX, RaySceneIssue::NONMESH_GEOMETRY_UNSUPPORTED});
        }
    }
    // Partial metadata cannot prove that another legacy particle owner or layer is absent; duplicate diagnostics are conservative.
    DiagnoseUnsupported(scene.View().particles, output);
    // Fiber draw lists can include terrain sources absent from mesh metadata; retaining their conservative diagnosis cannot hide another owner or layer.
    for (const auto& fiber : scene.View().fibers) {
        if (MatchesLayer(fiber.layer, output.layerMask) && HasResolvedFiberGeometry(fiber)) {
            output.diagnostics.push_back({{output.sceneGeneration, 0, 0}, UINT32_MAX,
                RaySceneIssue::NONMESH_GEOMETRY_UNSUPPORTED});
        }
    }
    DiagnoseUnsupported(scene.View().decals, output);
}

} // namespace

size_t RayGeometryKeyHash::operator()(const RayGeometryKey& key) const
{
    size_t hash = 0;
    const auto add = [&](uint64_t value) { hash = hash * 131u + std::hash<uint64_t>{}(value); };
    add(key.vertices.id);
    add(key.vertices.gen);
    add(key.indices.id);
    add(key.indices.gen);
    add(key.vertexContentVersion);
    add(key.indexContentVersion);
    add(key.vertexStride);
    add(key.firstVertex);
    add(key.vertexCount);
    add(key.positionOffset);
    add(key.firstIndex);
    add(key.indexCount);
    add(key.opaque);
    add(key.doubleSided);
    return hash;
}

RayScene BuildRayScene(const RenderInputs& scene, RaySceneBuildOptions options)
{
    RayScene output;
    output.sceneGeneration = scene.sceneGeneration;
    output.snapshotSerial = scene.snapshotSerial;
    output.frameStamp = scene.frameStamp;
    output.layerMask = options.layerMask;
    output.allowSolidDielectrics = options.allowSolidDielectrics;
    output.hybridCandidatePolicy = options.hybridCandidatePolicy;
    if (scene.sceneGeneration == 0) {
        output.diagnostics.push_back({{}, UINT32_MAX, RaySceneIssue::SCENE_ID_UNAVAILABLE});
        return output;
    }
    SceneCollector collector{scene, options, output};
    DiagnoseLodSelection(scene, options, output);
    for (uint32_t objectIndex = 0; objectIndex < scene.Objects().size(); ++objectIndex) {
        const auto& object = scene.Objects()[objectIndex];
        if (!MatchesLayer(object.layer, options.layerMask)) {
            continue;
        }
        const RayObjectId objectId{scene.sceneGeneration, object.sourceIndex, object.sourceGeneration};
        if (!IsObjectCollectible(scene, object, objectId, output)) {
            continue;
        }
        for (uint32_t offset = 0; offset < object.itemCount; ++offset) {
            CollectItem(collector, object, objectIndex, objectId, object.firstItem + offset);
        }
    }
    DiagnoseNonMeshGeometry(scene, output);
    return output;
}

const char* DescribeRaySceneIssue(RaySceneIssue issue)
{
    switch (issue) {
    case RaySceneIssue::SCENE_ID_UNAVAILABLE:
        return "Scene generation unavailable";
    case RaySceneIssue::INVALID_OBJECT_RANGE:
        return "Invalid object / submesh association";
    case RaySceneIssue::INVALID_TRANSFORM:
        return "Nonfinite, projective or singular transform";
    case RaySceneIssue::INVALID_GEOMETRY:
        return "Invalid vertex format or triangle range";
    case RaySceneIssue::CONTENT_VERSION_UNAVAILABLE:
        return "Buffer content version unavailable";
    case RaySceneIssue::MATERIAL_UNRESOLVED:
        return "Material unresolved";
    case RaySceneIssue::SKINNED_UNSUPPORTED:
        return "Skinned / morph geometry unsupported";
    case RaySceneIssue::CUSTOM_GEOMETRY_UNSUPPORTED:
        return "Custom shader geometry unsupported";
    case RaySceneIssue::ALPHA_TEST_UNSUPPORTED:
        return "Alpha / opacity evaluation unsupported";
    case RaySceneIssue::TRANSPARENT_UNSUPPORTED:
        return "Transparent surface unsupported";
    case RaySceneIssue::NONMESH_GEOMETRY_UNSUPPORTED:
        return "Instanced mesh / terrain / water / VFX / decal unsupported";
    case RaySceneIssue::INSTANCE_LIMIT_EXCEEDED:
        return "DXR 24-bit instance ID capacity exceeded";
    case RaySceneIssue::SOLID_DIELECTRIC_UNSUPPORTED:
        return "Solid dielectric requires Path opt-in and supported material";
    case RaySceneIssue::LOD_SELECTION_UNRESOLVED:
        return "Ray LOD0 selection is ambiguous";
    }
    return "Unknown ray scene issue";
}

} // namespace fbzz::renderer
