/// @file    RayPathScene.cpp
/// @brief   Path の実内容比較と版付き CPU 三角形からの発光面分布構築。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include "RayPathSceneInternal.hpp"
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <limits>

namespace fbzz::renderer {
namespace {

using ray_path_detail::BindAreaMesh;
using ray_path_detail::ContentKey;
using ray_path_detail::MakeEmitter;
using ray_path_detail::MakeShape;
using ray_path_detail::MakeVirtualArea;
using ray_path_detail::Nonnegative;
using ray_path_detail::Radiance;
using ray_path_detail::SameOwner;
using ray_path_detail::ValidLight;
using ray_path_detail::ValidTransform;
using ray_path_detail::Values;

bool MatchesTriangleInput(const RaySceneGeometry& geometry)
{
    const auto& key = geometry.key;
    const auto& input = geometry.triangles;
    return key.vertices == input.vertices && key.indices == input.indices
        && key.firstVertex == input.firstVertex && key.vertexCount == input.vertexCount
        && key.positionOffset == input.positionOffset && key.firstIndex == input.firstIndex
        && key.indexCount == input.indexCount && key.opaque == input.opaque;
}

bool ValidBufferVersions(const RayGeometryKey& key, const RayPathBufferLookup& lookup,
    RayPathSceneIssue& issue)
{
    const auto* vertices = lookup ? lookup(key.vertices) : nullptr;
    const auto* indices = key.indices.IsValid() && lookup ? lookup(key.indices) : nullptr;
    if (!vertices || (key.indices.IsValid() && !indices)) {
        issue = RayPathSceneIssue::BUFFER_READER_UNSUPPORTED;
        return false;
    }
    if (key.vertexContentVersion == 0 || vertices->GetContentVersion() != key.vertexContentVersion
        || (indices && (key.indexContentVersion == 0 || indices->GetContentVersion() != key.indexContentVersion))) {
        issue = RayPathSceneIssue::BUFFER_CONTENT_MISMATCH;
        return false;
    }
    return true;
}

double EmissionSides(const RayPathEmitterRecord& emitter)
{
    return (emitter.flags & RAY_PATH_EMITTER_TWO_SIDED) != 0 ? 2.0 : 1.0;
}

double EmissionSides(const RayPathShapeRecord&)
{
    return 1.0;
}

template<class Record>
bool NormalizeSelection(std::vector<Record>& emitters)
{
    if (emitters.empty()) {
        return true;
    }
    std::vector<double> weights;
    double total = 0;
    for (const auto& emitter : emitters) {
        // 同一 radiance の発光面は面積比例。RGB の重みは線形 Rec.709 luminance。
        /// @see https://pbr-book.org/4ed/Light_Sources/Light_Sampling PBRT, power light sampler
        const double luminance = 0.2126 * emitter.emission[0] + 0.7152 * emitter.emission[1] + 0.0722 * emitter.emission[2];
        const double weight = static_cast<double>(emitter.area) * luminance * EmissionSides(emitter);
        if (!std::isfinite(weight) || weight < 0) {
            return false;
        }
        weights.push_back(weight);
        total += weight;
    }
    if (!std::isfinite(total)) {
        return false;
    }
    if (total == 0) {
        return true;
    }
    size_t lastPositive = weights.size() - 1;
    while (weights[lastPositive] == 0) {
        --lastPositive;
    }
    double cumulative = 0;
    float previous = 0;
    for (size_t i = 0; i < emitters.size(); ++i) {
        cumulative += weights[i];
        const float cdf = i >= lastPositive ? 1.0f : static_cast<float>(cumulative / total);
        const float pdf = cdf - previous;
        // float CDF の実際の区間を PDF として保存し、MIS の逆引きと選択分布を一致させる。
        if (!std::isfinite(pdf) || pdf < 0 || (weights[i] > 0 && pdf == 0) || cdf > 1) {
            return false;
        }
        emitters[i].selectionPdf = pdf;
        emitters[i].selectionCdf = cdf;
        previous = cdf;
    }
    return true;
}


/// 頂点・インデックスの範囲が三角形として読める形かを、バッファへ触れずに確かめる。
/// @param[in] key 形状のキー。
/// @param[in] vertices 頂点バッファ。
/// @param[in] indices インデックスバッファ。無ければ nullptr。
/// @param[out] vertexEnd 読む範囲の終端 [byte]。
/// @return 範囲が有効なら true。
bool IsTriangleRangeValid(const RayGeometryKey& key, const IBuffer& vertices, const IBuffer* indices, uint64_t& vertexEnd)
{
    // 各頂点レコード内の位置は float 3 個で、float 境界から読み取れる必要がある。
    constexpr uint32_t POSITION_BYTES = sizeof(float) * 3;
    if (!key.vertices.IsValid() || key.vertexStride < POSITION_BYTES || key.vertexStride % sizeof(float) != 0) {
        return false;
    }
    const bool validPositionOffset = key.positionOffset % sizeof(float) == 0
        && key.positionOffset <= key.vertexStride - POSITION_BYTES;
    if (!validPositionOffset || vertices.GetStride() != key.vertexStride || key.vertexCount == 0) {
        return false;
    }

    // インデックスの有無に応じて、三角形を構成する要素の数を確認する。
    if (indices) {
        if (key.indexCount == 0 || key.indexCount % 3 != 0) {
            return false;
        }
    } else if (key.indexCount != 0 || key.vertexCount % 3 != 0) {
        return false;
    }

    const uint64_t endVertex = static_cast<uint64_t>(key.firstVertex) + key.vertexCount;
    if (endVertex > std::numeric_limits<uint64_t>::max() / key.vertexStride) {
        return false;
    }
    vertexEnd = endVertex * key.vertexStride;
    return vertexEnd <= vertices.GetSize() && vertexEnd <= std::numeric_limits<size_t>::max();
}

/// 頂点バッファからローカル位置を読み出す。
/// @param[in] key 形状のキー。
/// @param[in] vertices 頂点バッファ。
/// @param[in] vertexEnd 読む範囲の終端 [byte]。
/// @param[out] positions 読んだ位置。
/// @param[in,out] issue 読み出しに失敗した理由。
/// @return 読めて全位置が有限なら true。
bool ReadVertexPositions(const RayGeometryKey& key, const IBuffer& vertices, uint64_t vertexEnd,
    std::vector<math::Vector3>& positions, RayPathSceneIssue& issue)
{
    uint8_t lastByte = 0;
    if (!vertices.CopyData(static_cast<size_t>(vertexEnd - 1), 1, &lastByte)) {
        issue = RayPathSceneIssue::BUFFER_READER_UNSUPPORTED;
        return false;
    }
    positions.resize(key.vertexCount);
    for (uint32_t i = 0; i < key.vertexCount; ++i) {
        const uint64_t offset = (static_cast<uint64_t>(key.firstVertex) + i) * key.vertexStride + key.positionOffset;
        std::array<float, 3> position{};
        if (!vertices.CopyData(static_cast<size_t>(offset), sizeof(position), position.data())) {
            issue = RayPathSceneIssue::BUFFER_READER_UNSUPPORTED;
            return false;
        }
        positions[i] = {position[0], position[1], position[2]};
        if (!math::IsFinite(positions[i])) {
            return false;
        }
    }
    return true;
}

/// インデックスバッファから添字を読み出し、頂点数の範囲内かを確かめる。
/// @param[in] key 形状のキー。
/// @param[in] indices インデックスバッファ。
/// @param[out] indexValues 読んだ添字。
/// @param[in,out] issue 読み出しに失敗した理由。
/// @return 読めて全添字が範囲内なら true。
bool ReadIndexValues(const RayGeometryKey& key, const IBuffer& indices, std::vector<uint32_t>& indexValues,
    RayPathSceneIssue& issue)
{
    const uint64_t indexOffset = static_cast<uint64_t>(key.firstIndex) * sizeof(uint32_t);
    const uint64_t indexSize = static_cast<uint64_t>(key.indexCount) * sizeof(uint32_t);
    if (indexOffset > indices.GetSize() || indexSize > indices.GetSize() - indexOffset
        || indexSize > std::numeric_limits<size_t>::max()) {
        return false;
    }
    indexValues.resize(key.indexCount);
    if (!indices.CopyData(static_cast<size_t>(indexOffset), static_cast<size_t>(indexSize), indexValues.data())) {
        issue = RayPathSceneIssue::BUFFER_READER_UNSUPPORTED;
        return false;
    }
    for (uint32_t index : indexValues) {
        if (index >= key.vertexCount) {
            return false;
        }
    }
    return true;
}

/// 診断を 1 件記録する。
void Diagnose(RayPathScene& result, uint32_t instanceId, RayPathSceneIssue issue, RayObjectId owner = {})
{
    result.diagnostics.push_back({instanceId, issue, owner});
}

/// 照明の入力 (有効性・方向・放射輝度・環境) を検証し、問題を診断へ記録する。
/// @param[in] scene 対象のレイシーン。
/// @param[in] lighting 照明の入力。
/// @param[in,out] result 診断の記録先。
void DiagnoseLighting(const RayScene& scene, const RayPathLighting& lighting, RayPathScene& result)
{
    if (scene.sceneGeneration == 0 || !scene.diagnostics.empty()) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::RAY_SCENE_COVERAGE_INCOMPLETE);
    }
    if (!scene.surfaceDiagnostics.empty()) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::SURFACE_UNSUPPORTED);
    }
    if (!lighting.supported) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::LIGHTING_UNSUPPORTED);
    }
    const double directionLength = static_cast<double>(lighting.direction.x) * lighting.direction.x
        + static_cast<double>(lighting.direction.y) * lighting.direction.y
        + static_cast<double>(lighting.direction.z) * lighting.direction.z;
    const bool directionalEnabled = lighting.directionalRadiance.x > 0 || lighting.directionalRadiance.y > 0
        || lighting.directionalRadiance.z > 0;
    if ((!lighting.useSceneLights && (!math::IsFinite(lighting.direction) || (directionalEnabled && directionLength == 0)
        || !Nonnegative(lighting.directionalRadiance))) || !Nonnegative(lighting.environmentRadiance)) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHTING);
    }
    if (!std::isfinite(lighting.environmentRotation) || !std::isfinite(lighting.environmentIntensity)
        || lighting.environmentIntensity < 0) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHTING);
    }
}

/// 光源が対象のレイヤー・所有者・未対応フラグの検査を通るかを調べ、通れば所有者を登録する。
/// @param[in] scene 対象のレイシーン。
/// @param[in] light 検査する光源。
/// @param[in,out] lightOwners 登録済みの所有者。重複の検出に使う。
/// @param[in,out] result 診断の記録先。
/// @return 以降の検証へ進めるなら true。除外や診断済みなら false。
bool AdmitSceneLight(const RayScene& scene, const RayLightInput& light, std::vector<RayObjectId>& lightOwners,
    RayPathScene& result)
{
    if ((light.unsupportedFlags & RAY_LIGHT_INVALID_LAYER) != 0 || light.layerMask == 0) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHT_SOURCE, light.objectId);
        return false;
    }
    if ((light.layerMask & scene.layerMask) == 0) {
        return false;
    }
    if (light.objectId.sceneGeneration != scene.sceneGeneration
        || std::find(lightOwners.begin(), lightOwners.end(), light.objectId) != lightOwners.end()) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHT_SOURCE, light.objectId);
        return false;
    }
    lightOwners.push_back(light.objectId);
    if (light.unsupportedFlags != 0) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::UNSUPPORTED_LIGHT_SOURCE, light.objectId);
        return false;
    }
    return true;
}

/// 球・チューブ光源を形状レコードとして登録する。所有メッシュがある場合や形状が不正な場合は診断する。
void AddShapeLight(const RayScene& scene, const RayLightInput& light, RayPathScene& result)
{
    RayPathShapeRecord shape;
    const bool hasMesh = std::any_of(scene.instances.begin(), scene.instances.end(),
        [&](const RaySceneInstance& instance) { return instance.objectId == light.objectId; });
    if (hasMesh) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::SHAPE_MESH_BINDING_UNSUPPORTED, light.objectId);
    }
    else if (!MakeShape(light, shape)) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHT_SOURCE, light.objectId);
    }
    else {
        result.shapes.push_back(shape);
    }
}

/// 点・スポット・方向光のレコードを作る。
/// @param[in] light 対象の光源。
/// @param[in] radiance 検証済みの放射輝度。
/// @param[out] record 作ったレコード。
/// @return スポットのコーンが不正なら false。
bool MakeDeltaRecord(const RayLightInput& light, const math::Vector3& radiance, RayPathDeltaRecord& record)
{
    record.position = Values(light.position);
    record.range = light.type == RayLightType::DIRECTIONAL ? 0 : light.range;
    record.radiance = Values(radiance);
    record.direction = Values(light.direction);
    record.type = light.type == RayLightType::POINT ? 0u : light.type == RayLightType::SPOT ? 1u : 2u;
    record.shadowStrength = light.castShadows ? std::clamp(light.shadowStrength, 0.0f, 1.0f) : 0;
    if (light.type == RayLightType::SPOT) {
        constexpr double degrees = 3.14159265358979323846 / 180.0;
        record.innerCos = static_cast<float>(std::cos(light.innerCone * degrees));
        record.outerCos = static_cast<float>(std::cos(light.outerCone * degrees));
        if (light.innerCone != light.outerCone && record.innerCos <= record.outerCos) {
            return false;
        }
    }
    return true;
}

/// シーンの光源を検証し、点・方向・形状光源を結果へ登録して、Area 光源を別に集める。
/// @param[in] scene 対象のレイシーン。
/// @param[in] lighting 照明の入力。
/// @param[in] respectArtistShadows Hybrid 用に影設定を保つか。
/// @param[in,out] result 登録先。
/// @param[out] areaLights 集めた Area 光源。
void CollectSceneLights(const RayScene& scene, const RayPathLighting& lighting, bool respectArtistShadows,
    RayPathScene& result, std::vector<RayLightInput>& areaLights)
{
    if (!lighting.useSceneLights) {
        return;
    }
    std::vector<RayObjectId> lightOwners;
    for (auto light : lighting.lights) {
        if (!respectArtistShadows) {
            light.castShadows = true;
            light.shadowStrength = 1;
        }
        if (!AdmitSceneLight(scene, light, lightOwners, result)) {
            continue;
        }
        math::Vector3 radiance;
        if (!ValidLight(light, radiance)) {
            Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHT_SOURCE, light.objectId);
            continue;
        }
        if (light.type == RayLightType::AREA) {
            areaLights.push_back(light);
            continue;
        }
        if (light.type == RayLightType::SPHERE || light.type == RayLightType::TUBE) {
            AddShapeLight(scene, light, result);
            continue;
        }
        RayPathDeltaRecord record;
        if (!MakeDeltaRecord(light, radiance, record)) {
            Diagnose(result, UINT32_MAX, RayPathSceneIssue::INVALID_LIGHT_SOURCE, light.objectId);
            continue;
        }
        result.deltaLights.push_back(record);
    }
}

/// インスタンスの変換・表面・発光が発光面の候補として有効かを調べ、問題を診断へ記録する。
/// @param[in] scene 対象のレイシーン。
/// @param[in] instance 検査するインスタンス。
/// @param[in] index インスタンスの添字。密な InstanceID と一致する必要がある。
/// @param[in,out] result 診断の記録先。
/// @return 続けて検証できるなら true。
bool HasValidEmitterSurface(const RayScene& scene, const RaySceneInstance& instance, size_t index, RayPathScene& result)
{
    if (instance.denseInstanceId != index || instance.geometryIndex >= scene.geometries.size()
        || !ValidTransform(instance.world)) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::INVALID_INSTANCE);
        return false;
    }
    if (MakeRaySurfaceRecord(instance.surface).supported == 0) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::SURFACE_UNSUPPORTED);
        return false;
    }
    if (!Nonnegative(instance.surface.emission)) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::INVALID_EMISSION);
        return false;
    }
    return true;
}

/// 発光面の候補の形状が、Area proxy と両面・三角形入力・バッファ版の条件を満たすかを調べ、問題を診断へ記録する。
/// @param[in] scene 対象のレイシーン。
/// @param[in] instance 検査するインスタンス。
/// @param[in] areaLights Area 光源の列。
/// @param[in] lookup バッファの引き当て。
/// @param[in,out] result 診断の記録先。
/// @return 発光面として読み出すなら true。発光しない・診断済みなら false。
bool IsEmitterGeometryUsable(const RayScene& scene, const RaySceneInstance& instance,
    const std::vector<RayLightInput>& areaLights, const RayPathBufferLookup& lookup, RayPathScene& result)
{
    const bool areaProxy = std::any_of(areaLights.begin(), areaLights.end(),
        [&](const RayLightInput& light) { return light.objectId == instance.objectId; });
    if (instance.surface.emission.x == 0 && instance.surface.emission.y == 0 && instance.surface.emission.z == 0
        && !areaProxy) {
        return false;
    }
    if (areaProxy && (!instance.surface.standardSurfaceSupported || (instance.surface.textureMask & 8u) != 0)) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::AREA_MESH_BINDING_UNSUPPORTED, instance.objectId);
        return false;
    }
    const auto& geometry = scene.geometries[instance.geometryIndex];
    if (areaProxy && !geometry.key.opaque) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::AREA_MESH_BINDING_UNSUPPORTED, instance.objectId);
        return false;
    }
    if ((instance.doubleSided || geometry.key.doubleSided) && !areaProxy) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::EMITTER_DOUBLE_SIDED_UNSUPPORTED);
        return false;
    }
    if (!MatchesTriangleInput(geometry)) {
        Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::INVALID_EMITTER_GEOMETRY);
        return false;
    }
    RayPathSceneIssue issue = RayPathSceneIssue::INVALID_EMITTER_GEOMETRY;
    if (!ValidBufferVersions(geometry.key, lookup, issue)) {
        Diagnose(result, instance.denseInstanceId, issue);
        return false;
    }
    return true;
}

/// 読み出し済みの三角形を、インスタンスのワールド変換で発光面レコードにして追加する。
/// @param[in] instance 対象のインスタンス。
/// @param[in] triangles ローカル三角形の列。
/// @param[in,out] result 追加先と診断の記録先。
template<class Triangles>
void AppendInstanceEmitters(const RaySceneInstance& instance, const Triangles& triangles, RayPathScene& result)
{
    for (const auto& triangle : triangles) {
        RayPathEmitterRecord emitter;
        if (!MakeEmitter(triangle.vertices, instance, triangle.primitiveId, emitter)) {
            Diagnose(result, instance.denseInstanceId, RayPathSceneIssue::INVALID_EMITTER_GEOMETRY);
            break;
        }
        result.emitters.push_back(emitter);
    }
}

/// Area 光源を、所有メッシュの proxy か仮想の矩形として発光面へ結び付ける。失敗したら診断する。
/// @param[in] areaLights Area 光源の列。
/// @param[in,out] result 発光面と診断。
void BindAreaLights(const std::vector<RayLightInput>& areaLights, RayPathScene& result)
{
    uint32_t virtualPrimitiveId = 0;
    for (const auto& light : areaLights) {
        math::Vector3 radiance;
        const bool validRadiance = Radiance(light, radiance);
        const bool hasMesh = std::any_of(result.emitters.begin(), result.emitters.end(),
            [&](const RayPathEmitterRecord& emitter) { return SameOwner(emitter, light); });
        if (!validRadiance || (hasMesh ? !BindAreaMesh(light, radiance, result.emitters)
            : !MakeVirtualArea(light, radiance, result.emitters, virtualPrimitiveId))) {
            Diagnose(result, UINT32_MAX, hasMesh ? RayPathSceneIssue::AREA_MESH_BINDING_UNSUPPORTED
                : RayPathSceneIssue::INVALID_LIGHT_SOURCE, light.objectId);
        }
    }
}

} // namespace

bool RayPathSceneBuilder::ReadGeometry(const RayGeometryKey& key, const RayPathBufferLookup& lookup,
    std::vector<LocalTriangle>& triangles, RayPathSceneIssue& issue) const
{
    issue = RayPathSceneIssue::INVALID_EMITTER_GEOMETRY;
    if (!ValidBufferVersions(key, lookup, issue)) {
        return false;
    }
    const auto* vertices = lookup(key.vertices);
    const auto* indices = key.indices.IsValid() ? lookup(key.indices) : nullptr;
    uint64_t vertexEnd = 0;
    if (!IsTriangleRangeValid(key, *vertices, indices, vertexEnd)) {
        return false;
    }
    std::vector<math::Vector3> positions;
    if (!ReadVertexPositions(key, *vertices, vertexEnd, positions, issue)) {
        return false;
    }
    std::vector<uint32_t> indexValues;
    if (indices && !ReadIndexValues(key, *indices, indexValues, issue)) {
        return false;
    }
    const uint32_t count = (indices ? key.indexCount : key.vertexCount) / 3;
    triangles.reserve(count);
    for (uint32_t primitive = 0; primitive < count; ++primitive) {
        LocalTriangle triangle;
        triangle.primitiveId = primitive;
        for (uint32_t vertex = 0; vertex < 3; ++vertex) {
            const uint32_t index = primitive * 3 + vertex;
            triangle.vertices[vertex] = positions[indices ? indexValues[index] : index];
        }
        triangles.push_back(triangle);
    }
    return true;
}

RayPathScene RayPathSceneBuilder::Build(const RayScene& scene, ResourceManager& resources,
    const RayPathLighting& lighting, bool respectArtistShadows)
{
    return Build(scene, [&resources](ResourceHandle<BufferTag> handle) { return resources.Get(handle); }, lighting, respectArtistShadows);
}

const RayPathSceneBuilder::CachedGeometry* RayPathSceneBuilder::ActivateGeometry(const RaySceneGeometry& geometry,
    const RayPathBufferLookup& lookup, std::vector<CachedGeometry>& activeGeometry, RayPathSceneIssue& issue) const
{
    auto active = std::find_if(activeGeometry.begin(), activeGeometry.end(),
        [&](const CachedGeometry& cached) { return cached.key == geometry.key; });
    if (active != activeGeometry.end()) {
        return &*active;
    }
    const auto cached = std::find_if(m_geometries.begin(), m_geometries.end(),
        [&](const CachedGeometry& old) { return old.key == geometry.key; });
    if (cached != m_geometries.end()) {
        activeGeometry.push_back(*cached);
    }
    else {
        CachedGeometry local{geometry.key, {}};
        if (!ReadGeometry(geometry.key, lookup, local.triangles, issue)) {
            return nullptr;
        }
        activeGeometry.push_back(std::move(local));
    }
    return &activeGeometry.back();
}

void RayPathSceneBuilder::CollectEmitters(const RayScene& scene, const RayPathBufferLookup& lookup,
    const std::vector<RayLightInput>& areaLights, RayPathScene& result)
{
    std::vector<CachedGeometry> activeGeometry;
    for (size_t i = 0; i < scene.instances.size(); ++i) {
        const auto& instance = scene.instances[i];
        if (!HasValidEmitterSurface(scene, instance, i, result)
            || !IsEmitterGeometryUsable(scene, instance, areaLights, lookup, result)) {
            continue;
        }
        RayPathSceneIssue issue = RayPathSceneIssue::INVALID_EMITTER_GEOMETRY;
        const auto* active = ActivateGeometry(scene.geometries[instance.geometryIndex], lookup, activeGeometry, issue);
        if (!active) {
            Diagnose(result, instance.denseInstanceId, issue);
            continue;
        }
        AppendInstanceEmitters(instance, active->triangles, result);
    }
    m_geometries = std::move(activeGeometry);
}

RayPathScene RayPathSceneBuilder::Build(const RayScene& scene, const RayPathBufferLookup& lookup,
    const RayPathLighting& lighting, bool respectArtistShadows)
{
    RayPathScene result;
    result.sceneGeneration = scene.sceneGeneration;
    result.lighting = lighting;
    DiagnoseLighting(scene, lighting, result);
    std::vector<RayLightInput> areaLights;
    CollectSceneLights(scene, lighting, respectArtistShadows, result, areaLights);
    CollectEmitters(scene, lookup, areaLights, result);
    BindAreaLights(areaLights, result);
    if (!NormalizeSelection(result.emitters)) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::UNREPRESENTABLE_SELECTION_PDF);
    }
    if (!NormalizeSelection(result.shapes)) {
        Diagnose(result, UINT32_MAX, RayPathSceneIssue::UNREPRESENTABLE_SELECTION_PDF);
    }
    result.coverageComplete = result.diagnostics.empty();
    auto key = ContentKey(scene, result, respectArtistShadows);
    if (m_contentRevision == 0 || key != m_contentKey) {
        assert(m_contentRevision != std::numeric_limits<uint64_t>::max());
        ++m_contentRevision;
        m_contentKey = std::move(key);
    }
    result.contentRevision = m_contentRevision;
    if (!result.coverageComplete) {
        result.emitters.clear();
        result.deltaLights.clear();
        result.shapes.clear();
    }
    return result;
}

void RayPathSceneBuilder::Reset()
{
    m_geometries.clear();
    m_contentKey.clear();
}

const char* DescribeRayPathSceneIssue(RayPathSceneIssue issue)
{
    switch (issue) {
    case RayPathSceneIssue::RAY_SCENE_COVERAGE_INCOMPLETE:
        return "Path geometry / opacity coverage incomplete";
    case RayPathSceneIssue::SURFACE_UNSUPPORTED:
        return "Path surface unsupported";
    case RayPathSceneIssue::LIGHTING_UNSUPPORTED:
        return "Path light / environment unsupported";
    case RayPathSceneIssue::INVALID_LIGHTING:
        return "Path light radiance / direction invalid";
    case RayPathSceneIssue::INVALID_INSTANCE:
        return "Path dense instance / transform invalid";
    case RayPathSceneIssue::EMITTER_DOUBLE_SIDED_UNSUPPORTED:
        return "Double-sided Path emitter unsupported";
    case RayPathSceneIssue::BUFFER_READER_UNSUPPORTED:
        return "Path emitter CPU snapshot unavailable";
    case RayPathSceneIssue::BUFFER_CONTENT_MISMATCH:
        return "Path emitter buffer content version mismatch";
    case RayPathSceneIssue::INVALID_EMITTER_GEOMETRY:
        return "Path emitter range / index / triangle invalid";
    case RayPathSceneIssue::INVALID_EMISSION:
        return "Path emitter radiance invalid";
    case RayPathSceneIssue::UNREPRESENTABLE_SELECTION_PDF:
        return "Path emitter probability not representable";
    case RayPathSceneIssue::UNSUPPORTED_LIGHT_SOURCE:
        return "Path cookie / particle / day-night light unsupported";
    case RayPathSceneIssue::INVALID_LIGHT_SOURCE:
        return "Path owner / layer / light unit / shape invalid";
    case RayPathSceneIssue::AREA_MESH_BINDING_UNSUPPORTED:
        return "Path Area proxy is not a proven two-triangle rectangle";
    case RayPathSceneIssue::SHAPE_MESH_BINDING_UNSUPPORTED:
        return "Path Sphere / Tube owner mesh binding is ambiguous";
    }
    return "Unknown Path scene issue";
}

} // namespace fbzz::renderer
