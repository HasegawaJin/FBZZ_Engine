/// @file    RayPathScene.cpp
/// @brief   Path の実内容比較と版付き CPU 三角形からの発光面分布構築。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/Features/RayTracing/PathTracing/RayPathScene.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <limits>

namespace fbzz::renderer {
namespace {

bool Nonnegative(const math::Vector3& value)
{
    return math::IsFinite(value) && value.x >= 0 && value.y >= 0 && value.z >= 0;
}

double TransformDeterminant(const math::Matrix4& transform)
{
    const auto& m = transform.m;
    return static_cast<double>(m[0][0]) * (static_cast<double>(m[1][1]) * m[2][2] - static_cast<double>(m[1][2]) * m[2][1])
        - static_cast<double>(m[0][1]) * (static_cast<double>(m[1][0]) * m[2][2] - static_cast<double>(m[1][2]) * m[2][0])
        + static_cast<double>(m[0][2]) * (static_cast<double>(m[1][0]) * m[2][1] - static_cast<double>(m[1][1]) * m[2][0]);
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
    const double determinant = TransformDeterminant(transform);
    return std::isfinite(determinant) && determinant != 0;
}

void Append(std::vector<uint32_t>& key, uint64_t value)
{
    key.push_back(static_cast<uint32_t>(value));
    key.push_back(static_cast<uint32_t>(value >> 32));
}

void Append(std::vector<uint32_t>& key, float value)
{
    key.push_back(std::bit_cast<uint32_t>(value));
}

void Append(std::vector<uint32_t>& key, const math::Vector3& value)
{
    Append(key, value.x);
    Append(key, value.y);
    Append(key, value.z);
}

void Append(std::vector<uint32_t>& key, const RayObjectId& value)
{
    Append(key, value.sceneGeneration);
    key.push_back(value.index);
    key.push_back(value.generation);
}

void Append(std::vector<uint32_t>& words, const RayGeometryKey& key)
{
    words.push_back(key.vertices.id);
    words.push_back(key.vertices.gen);
    words.push_back(key.indices.id);
    words.push_back(key.indices.gen);
    Append(words, key.vertexContentVersion);
    Append(words, key.indexContentVersion);
    words.push_back(key.vertexStride);
    words.push_back(key.firstVertex);
    words.push_back(key.vertexCount);
    words.push_back(key.positionOffset);
    words.push_back(key.firstIndex);
    words.push_back(key.indexCount);
    words.push_back(key.opaque);
    words.push_back(key.doubleSided);
}

void Append(std::vector<uint32_t>& key, const RayLightInput& light, bool respectArtistShadows)
{
    Append(key, light.objectId);
    key.push_back(light.layerMask);
    key.push_back(static_cast<uint32_t>(light.type));
    Append(key, light.position);
    Append(key, light.direction);
    Append(key, light.tangent);
    Append(key, light.bitangent);
    Append(key, light.color);
    Append(key, light.intensity);
    Append(key, light.range);
    Append(key, light.innerCone);
    Append(key, light.outerCone);
    Append(key, light.areaWidth);
    Append(key, light.areaHeight);
    Append(key, light.sourceRadius);
    Append(key, light.sourceLength);
    key.push_back(light.twoSided);
    key.push_back(light.unsupportedFlags);
    if (respectArtistShadows) {
        key.push_back(light.castShadows);
        Append(key, light.shadowStrength);
    }
}

/// 表面材質の内容を内容キーへ足す。
/// @param[in,out] key 内容キー。
/// @param[in] surface 足す表面材質。
void AppendSurfaceKey(std::vector<uint32_t>& key, const SurfaceMaterialData& surface)
{
    Append(key, surface.baseColor.x);
    Append(key, surface.baseColor.y);
    Append(key, surface.baseColor.z);
    Append(key, surface.baseColor.w);
    Append(key, surface.emission);
    Append(key, surface.metallic);
    Append(key, surface.roughness);
    key.push_back(surface.standardSurfaceSupported);
    key.push_back(static_cast<uint32_t>(surface.issue));
    Append(key, surface.dielectric.transmission);
    Append(key, surface.dielectric.ior);
    Append(key, surface.dielectric.attenuationColor);
    Append(key, surface.dielectric.attenuationDistance);
    key.push_back(surface.dielectric.thinWalled);
    key.push_back(surface.solidDielectricSupported);
    for (const auto& texture : surface.textures) {
        key.push_back(texture.texture.id);
        key.push_back(texture.texture.gen);
        Append(key, texture.contentVersion);
    }
    for (float value : surface.uvTiling) {
        Append(key, value);
    }
    for (float value : surface.uvOffset) {
        Append(key, value);
    }
    Append(key, surface.normalStrength);
    Append(key, surface.occlusionStrength);
    Append(key, surface.alphaCutoff);
    Append(key, surface.explicitTextureLod);
    key.push_back(surface.textureMask);
}

/// インスタンス 1 つ分 (識別子・マスク・ワールド行列・表面材質) を内容キーへ足す。
/// @param[in,out] key 内容キー。
/// @param[in] instance 足すインスタンス。
/// @param[in] respectArtistShadows Hybrid 用のマスクを保つか。
void AppendInstanceKey(std::vector<uint32_t>& key, const RaySceneInstance& instance, bool respectArtistShadows)
{
    Append(key, instance.objectId);
    key.push_back(instance.geometryIndex);
    key.push_back(instance.denseInstanceId);
    key.push_back(instance.sourceSubmesh);
    key.push_back(instance.materialSlot);
    // Reference の全 transport query は PRIMARY だけを消費し、Hybrid 用 opt-out では蓄積を捨てない。
    key.push_back(respectArtistShadows ? instance.mask : instance.mask & RAY_PRIMARY_MASK);
    key.push_back(instance.doubleSided);
    for (const auto& row : instance.world.m) {
        for (float value : row) {
            Append(key, value);
        }
    }
    AppendSurfaceKey(key, instance.surface);
}

/// 光源・環境まわりの内容を内容キーへ足す。
/// @param[in,out] key 内容キー。
/// @param[in] scene 対象のレイシーン。
/// @param[in] path 構築中のパスシーン。
/// @param[in] respectArtistShadows Hybrid 用の影設定を含めるか。
void AppendLightingKey(std::vector<uint32_t>& key, const RayScene& scene, const RayPathScene& path, bool respectArtistShadows)
{
    key.push_back(path.lighting.useSceneLights);
    key.push_back(respectArtistShadows);
    if (path.lighting.useSceneLights) {
        Append(key, static_cast<uint64_t>(std::count_if(path.lighting.lights.begin(), path.lighting.lights.end(),
                        [&](const RayLightInput& light) { return (light.layerMask & scene.layerMask) != 0 || (light.unsupportedFlags & RAY_LIGHT_INVALID_LAYER) != 0; })));
        for (const auto& light : path.lighting.lights) {
            if ((light.layerMask & scene.layerMask) != 0 || (light.unsupportedFlags & RAY_LIGHT_INVALID_LAYER) != 0) {
                Append(key, light, respectArtistShadows);
            }
        }
    } else {
        Append(key, path.lighting.direction);
        Append(key, path.lighting.directionalRadiance);
    }
    Append(key, path.lighting.environmentRadiance);
    Append(key, path.lighting.environmentContentVersion);
    Append(key, path.lighting.environmentRotation);
    Append(key, path.lighting.environmentIntensity);
    key.push_back(path.lighting.supported);
}

/// 診断 (シーン・表面・パス) の一覧を内容キーへ足す。
/// @param[in,out] key 内容キー。
/// @param[in] scene 対象のレイシーン。
/// @param[in] path 構築中のパスシーン。
void AppendDiagnosticsKey(std::vector<uint32_t>& key, const RayScene& scene, const RayPathScene& path)
{
    Append(key, static_cast<uint64_t>(scene.diagnostics.size()));
    for (const auto& diagnostic : scene.diagnostics) {
        Append(key, diagnostic.objectId);
        key.push_back(static_cast<uint32_t>(diagnostic.issue));
    }
    Append(key, static_cast<uint64_t>(scene.surfaceDiagnostics.size()));
    for (const auto& diagnostic : scene.surfaceDiagnostics) {
        Append(key, diagnostic.objectId);
        key.push_back(static_cast<uint32_t>(diagnostic.issue));
    }
    Append(key, static_cast<uint64_t>(path.diagnostics.size()));
    for (const auto& diagnostic : path.diagnostics) {
        key.push_back(diagnostic.instanceId);
        key.push_back(static_cast<uint32_t>(diagnostic.issue));
        Append(key, diagnostic.objectId);
    }
}

std::vector<uint32_t> ContentKey(const RayScene& scene, const RayPathScene& path, bool respectArtistShadows)
{
    std::vector<uint32_t> key;
    Append(key, scene.sceneGeneration);
    key.push_back(scene.layerMask);
    Append(key, static_cast<uint64_t>(scene.geometries.size()));
    for (const auto& geometry : scene.geometries) {
        Append(key, geometry.key);
    }
    Append(key, static_cast<uint64_t>(scene.instances.size()));
    for (const auto& instance : scene.instances) {
        AppendInstanceKey(key, instance, respectArtistShadows);
    }
    AppendLightingKey(key, scene, path, respectArtistShadows);
    AppendDiagnosticsKey(key, scene, path);
    return key;
}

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

bool MakeEmitter(const std::array<math::Vector3, 3>& local, const RaySceneInstance& instance,
    uint32_t primitiveId, RayPathEmitterRecord& record)
{
    std::array<math::Vector3, 3> world;
    for (size_t i = 0; i < world.size(); ++i) {
        const auto value = instance.world * math::Vector4{local[i].x, local[i].y, local[i].z, 1};
        world[i] = {value.x, value.y, value.z};
        if (!math::IsFinite(world[i])) {
            return false;
        }
    }
    const math::Vector3 edge1 = world[1] - world[0];
    const math::Vector3 edge2 = world[2] - world[0];
    if (!math::IsFinite(edge1) || !math::IsFinite(edge2)) {
        return false;
    }
    const std::array<double, 3> cross{
        static_cast<double>(edge1.y) * edge2.z - static_cast<double>(edge1.z) * edge2.y,
        static_cast<double>(edge1.z) * edge2.x - static_cast<double>(edge1.x) * edge2.z,
        static_cast<double>(edge1.x) * edge2.y - static_cast<double>(edge1.y) * edge2.x};
    const double length = std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
    const double doubleArea = 0.5 * length;
    if (!std::isfinite(doubleArea) || doubleArea > std::numeric_limits<float>::max()) {
        return false;
    }
    const float area = static_cast<float>(doubleArea);
    if (!std::isfinite(area) || area <= 0) {
        return false;
    }
    record.v0 = {world[0].x, world[0].y, world[0].z};
    record.area = area;
    record.edge1 = {edge1.x, edge1.y, edge1.z};
    record.instanceId = instance.denseInstanceId;
    record.edge2 = {edge2.x, edge2.y, edge2.z};
    record.primitiveId = primitiveId;
    record.emission = {instance.surface.emission.x, instance.surface.emission.y, instance.surface.emission.z};
    record.objectIndex = instance.objectId.index;
    record.objectGeneration = instance.objectId.generation;
    // DXR の front 面は instance transform で反転しない。cross(M e1, M e2) の determinant 符号を取り除く。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_raytracing_instance_flags DXR instance winding
    const double winding = TransformDeterminant(instance.world) < 0 ? -1.0 : 1.0;
    record.geometricNormal = {static_cast<float>(winding * cross[0] / length),
        static_cast<float>(winding * cross[1] / length), static_cast<float>(winding * cross[2] / length)};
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

std::array<float, 3> Values(const math::Vector3& value)
{
    return {value.x, value.y, value.z};
}

math::Vector3 Vector(const std::array<float, 3>& value)
{
    return {value[0], value[1], value[2]};
}

bool Normalize(const math::Vector3& input, math::Vector3& output)
{
    if (!math::IsFinite(input)) {
        return false;
    }
    const double length = std::sqrt(static_cast<double>(input.x) * input.x
        + static_cast<double>(input.y) * input.y + static_cast<double>(input.z) * input.z);
    if (!std::isfinite(length) || length == 0) {
        return false;
    }
    output = {static_cast<float>(input.x / length), static_cast<float>(input.y / length),
        static_cast<float>(input.z / length)};
    return math::IsFinite(output);
}

bool Radiance(const RayLightInput& light, math::Vector3& radiance)
{
    if (!Nonnegative(light.color) || !std::isfinite(light.intensity) || light.intensity < 0) {
        return false;
    }
    const double scale = static_cast<double>(light.intensity)
        * (light.type == RayLightType::AREA ? 1.0 : 3.14159265358979323846);
    const std::array<double, 3> value{light.color.x * scale, light.color.y * scale, light.color.z * scale};
    for (double channel : value) {
        if (!std::isfinite(channel) || channel > std::numeric_limits<float>::max()) {
            return false;
        }
    }
    radiance = {static_cast<float>(value[0]), static_cast<float>(value[1]), static_cast<float>(value[2])};
    return true;
}

/// 球・チューブ光源の入力が有効かを返す。
bool ValidVolumeLight(RayLightInput& light)
{
    return Nonnegative(light.color) && std::isfinite(light.intensity) && light.intensity >= 0
        && math::IsFinite(light.position) && std::isfinite(light.sourceRadius) && light.sourceRadius > 0
        && (light.type == RayLightType::SPHERE || (std::isfinite(light.sourceLength)
            && light.sourceLength >= 0 && Normalize(light.tangent, light.tangent)));
}

/// スポット光の内外コーンの角度が有効かを返す。
bool ValidSpotCone(const RayLightInput& light)
{
    return std::isfinite(light.innerCone) && std::isfinite(light.outerCone)
        && light.innerCone >= 0 && light.innerCone <= light.outerCone && light.outerCone < 90;
}

/// 面光源の寸法と、方向・接線・従接線が互いに直交する正規基底かを返す。
bool ValidAreaFrame(RayLightInput& light)
{
    if (light.type != RayLightType::AREA || !std::isfinite(light.areaWidth) || light.areaWidth <= 0
        || !std::isfinite(light.areaHeight) || light.areaHeight <= 0
        || !Normalize(light.tangent, light.tangent) || !Normalize(light.bitangent, light.bitangent)) {
        return false;
    }
    return std::abs(math::Vector3::Dot(light.direction, light.tangent)) < 1e-5f
        && std::abs(math::Vector3::Dot(light.direction, light.bitangent)) < 1e-5f
        && std::abs(math::Vector3::Dot(light.tangent, light.bitangent)) < 1e-5f;
}

bool ValidLight(RayLightInput& light, math::Vector3& radiance)
{
    if (!std::isfinite(light.shadowStrength)) {
        return false;
    }
    if (!std::isfinite(light.range) || light.range < 0) {
        return false;
    }
    if (light.type == RayLightType::SPHERE || light.type == RayLightType::TUBE) {
        return ValidVolumeLight(light);
    }
    if (!Radiance(light, radiance)) {
        return false;
    }
    if (light.type == RayLightType::DIRECTIONAL) {
        return Normalize(light.direction, light.direction);
    }
    if (!math::IsFinite(light.position)) {
        return false;
    }
    if (light.type == RayLightType::POINT) {
        return true;
    }
    if (!Normalize(light.direction, light.direction)) {
        return false;
    }
    if (light.type == RayLightType::SPOT) {
        return ValidSpotCone(light);
    }
    return ValidAreaFrame(light);
}

bool MakeShape(const RayLightInput& light, RayPathShapeRecord& record)
{
    constexpr double pi = 3.14159265358979323846;
    const double radius = light.sourceRadius;
    const double length = light.type == RayLightType::TUBE ? light.sourceLength : 0.0;
    const double area = 4 * pi * radius * radius + 2 * pi * radius * length;
    if (!std::isfinite(area) || area <= 0 || area > std::numeric_limits<float>::max()) {
        return false;
    }
    record.area = static_cast<float>(area);
    if (record.area == 0) {
        return false;
    }
    const double scale = 4 * pi * light.intensity / area;
    const std::array<double, 3> emission{light.color.x * scale, light.color.y * scale, light.color.z * scale};
    for (double channel : emission) {
        if (!std::isfinite(channel) || channel > std::numeric_limits<float>::max()) {
            return false;
        }
    }
    record.position = Values(light.position);
    record.radius = light.sourceRadius;
    record.axis = Values(light.type == RayLightType::TUBE ? light.tangent : math::Vector3{0, 1, 0});
    record.halfLength = static_cast<float>(length * 0.5);
    record.emission = {static_cast<float>(emission[0]), static_cast<float>(emission[1]), static_cast<float>(emission[2])};
    record.range = light.range;
    record.type = light.type == RayLightType::SPHERE ? 0u : 1u;
    record.objectIndex = light.objectId.index;
    record.objectGeneration = light.objectId.generation;
    record.shadowStrength = light.castShadows ? std::clamp(light.shadowStrength, 0.0f, 1.0f) : 0;
    return true;
}

bool SameOwner(const RayPathEmitterRecord& emitter, const RayLightInput& light)
{
    return emitter.objectIndex == light.objectId.index && emitter.objectGeneration == light.objectId.generation;
}

double Projection(const math::Vector3& point, const math::Vector3& origin, const math::Vector3& axis)
{
    return (static_cast<double>(point.x) - origin.x) * axis.x
        + (static_cast<double>(point.y) - origin.y) * axis.y
        + (static_cast<double>(point.z) - origin.z) * axis.z;
}

/// 発光三角形のワールド頂点 3 点を返す。
std::array<math::Vector3, 3> EmitterVertices(const RayPathEmitterRecord& emitter)
{
    const auto v0 = Vector(emitter.v0);
    return {v0, v0 + Vector(emitter.edge1), v0 + Vector(emitter.edge2)};
}

/// Area 光源が所有する、光の向きを向いた発光三角形の添字を集める。
std::vector<size_t> SelectFacingEmitters(const RayLightInput& light, const std::vector<RayPathEmitterRecord>& emitters)
{
    std::vector<size_t> selected;
    for (size_t i = 0; i < emitters.size(); ++i) {
        if (SameOwner(emitters[i], light)
            && math::Vector3::Dot(Vector(emitters[i].geometricNormal), light.direction) > 1 - 1e-5f) {
            selected.push_back(i);
        }
    }
    return selected;
}

/// Area proxy の矩形四隅・辺の出現回数と、proxy の平面位置。
struct AreaProxyShape {
    std::array<std::array<uint32_t, 4>, 4> edges{}; ///< 四隅の組ごとの辺の出現回数。
    std::array<uint32_t, 4> corners{}; ///< 四隅ごとの頂点の出現回数。
    double plane = 0; ///< 光の向きへの投影で表した proxy の平面位置。
};

/// 選んだ 2 枚の三角形が、光源の矩形の四隅に載る共面の三角形かを調べ、四隅と辺の出現回数を数える。
/// @param[in] emitters 発光三角形の列。
/// @param[in] selected 選んだ三角形の添字。
/// @param[in] light 対象の Area 光源。
/// @param[in] tolerance 位置の許容差。
/// @param[out] shape 数えた結果。
/// @return 矩形四隅・共面の条件を満たせば true。
bool ClassifyAreaProxyTriangles(const std::vector<RayPathEmitterRecord>& emitters, const std::vector<size_t>& selected,
    const RayLightInput& light, double tolerance, AreaProxyShape& shape)
{
    bool first = true;
    for (size_t index : selected) {
        const auto vertices = EmitterVertices(emitters[index]);
        std::array<uint32_t, 3> ids{};
        for (size_t i = 0; i < vertices.size(); ++i) {
            if (!math::IsFinite(vertices[i])) {
                return false;
            }
            const double x = Projection(vertices[i], light.position, light.tangent);
            const double y = Projection(vertices[i], light.position, light.bitangent);
            const double z = Projection(vertices[i], light.position, light.direction);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)
                || std::abs(std::abs(x) - static_cast<double>(light.areaWidth) * 0.5) > tolerance
                || std::abs(std::abs(y) - static_cast<double>(light.areaHeight) * 0.5) > tolerance) {
                return false;
            }
            if (first) {
                shape.plane = z;
                first = false;
            }
            if (std::abs(z - shape.plane) > tolerance) {
                return false;
            }
            ids[i] = (x > 0 ? 1u : 0u) | (y > 0 ? 2u : 0u);
            ++shape.corners[ids[i]];
        }
        if (ids[0] == ids[1] || ids[1] == ids[2] || ids[2] == ids[0]) {
            return false;
        }
        for (size_t i = 0; i < ids.size(); ++i) {
            const uint32_t a = (std::min)(ids[i], ids[(i + 1) % ids.size()]);
            const uint32_t b = (std::max)(ids[i], ids[(i + 1) % ids.size()]);
            ++shape.edges[a][b];
        }
    }
    return true;
}

/// 数えた四隅・辺が、1 本の対角線を持つ矩形 (2 枚の三角形) として整合し、薄板の厚みが許容内かを返す。
bool IsAreaProxyTopologyValid(const AreaProxyShape& shape, double minimumDimension, double tolerance)
{
    // 薄板の forward 境界を実発光面にする。中心より裏や厚みが短辺の 10% を超える形状は曖昧とする。
    if (shape.plane < -tolerance || shape.plane > minimumDimension * 0.05 + tolerance) {
        return false;
    }
    for (uint32_t count : shape.corners) {
        if (count == 0) {
            return false;
        }
    }
    const auto& edges = shape.edges;
    return !(edges[0][1] != 1 || edges[0][2] != 1 || edges[1][3] != 1 || edges[2][3] != 1
        || !((edges[0][3] == 2 && edges[1][2] == 0) || (edges[0][3] == 0 && edges[1][2] == 2)));
}

/// 同じ所有者の全発光三角形が、proxy の平面より手前にはみ出していないかを返す。
bool IsOwnerBehindPlane(const std::vector<RayPathEmitterRecord>& emitters, const RayLightInput& light,
    double plane, double tolerance)
{
    for (const auto& emitter : emitters) {
        if (!SameOwner(emitter, light)) {
            continue;
        }
        for (const auto& vertex : EmitterVertices(emitter)) {
            if (!math::IsFinite(vertex)) {
                return false;
            }
            const double projection = Projection(vertex, light.position, light.direction);
            if (!std::isfinite(projection) || projection > plane + tolerance) {
                return false;
            }
        }
    }
    return true;
}

/// 選んだ 2 枚だけを Area 光源の proxy として残し、同じ所有者の他の三角形を捨てる。
void RetainAreaProxy(const RayLightInput& light, const math::Vector3& radiance,
    const std::vector<size_t>& selected, std::vector<RayPathEmitterRecord>& emitters)
{
    std::vector<RayPathEmitterRecord> retained;
    retained.reserve(emitters.size());
    for (size_t i = 0; i < emitters.size(); ++i) {
        if (!SameOwner(emitters[i], light)) {
            retained.push_back(emitters[i]);
            continue;
        }
        if (std::find(selected.begin(), selected.end(), i) == selected.end()) {
            continue;
        }
        auto emitter = emitters[i];
        emitter.emission = Values(radiance);
        emitter.range = light.range;
        emitter.flags = RAY_PATH_EMITTER_MESH_LIGHT_PROXY | (light.twoSided ? RAY_PATH_EMITTER_TWO_SIDED : 0u);
        emitter.shadowStrength = light.castShadows ? std::clamp(light.shadowStrength, 0.0f, 1.0f) : 0;
        retained.push_back(emitter);
    }
    emitters = std::move(retained);
}

/// @note 初期 proxy は矩形四隅と一つの diagonal を持つ共面二面だけ。穴・重複・部分 patch を面積一致で誤認しない。
bool BindAreaMesh(const RayLightInput& light, const math::Vector3& radiance,
    std::vector<RayPathEmitterRecord>& emitters)
{
    // 薄い立体の裏面遮蔽を無視して両面発光にはできない。両面 proxy は全所有 geometry の証明まで未対応。
    if (light.twoSided) {
        return false;
    }
    const auto selected = SelectFacingEmitters(light, emitters);
    if (selected.size() != 2) {
        return false;
    }
    // 絶対 floor は小光源の寸法と薄さを誤認する。保存された float 頂点の差と投影を double で検証する。
    const double minimumDimension = (std::min)(light.areaWidth, light.areaHeight);
    const double tolerance = minimumDimension * 1e-4;
    if (!std::isfinite(tolerance) || tolerance <= 0) {
        return false;
    }
    AreaProxyShape shape;
    if (!ClassifyAreaProxyTriangles(emitters, selected, light, tolerance, shape)
        || !IsAreaProxyTopologyValid(shape, minimumDimension, tolerance)
        || !IsOwnerBehindPlane(emitters, light, shape.plane, tolerance)) {
        return false;
    }
    RetainAreaProxy(light, radiance, selected, emitters);
    return true;
}

bool MakeVirtualArea(const RayLightInput& light, const math::Vector3& radiance,
    std::vector<RayPathEmitterRecord>& emitters, uint32_t& primitiveId)
{
    const auto t = light.tangent * (light.areaWidth * 0.5f);
    const auto b = light.bitangent * (light.areaHeight * 0.5f);
    std::array<math::Vector3, 4> vertices{light.position - t - b, light.position + t - b,
        light.position + t + b, light.position - t + b};
    if (math::Vector3::Dot(math::Vector3::Cross(t, b), light.direction) < 0) {
        std::swap(vertices[1], vertices[3]);
    }
    RaySceneInstance instance;
    instance.objectId = light.objectId;
    instance.denseInstanceId = UINT32_MAX;
    instance.surface.emission = radiance;
    for (uint32_t i = 0; i < 2; ++i) {
        RayPathEmitterRecord emitter;
        if (!MakeEmitter({vertices[0], vertices[i + 1], vertices[i + 2]}, instance, primitiveId, emitter)
            || primitiveId == UINT32_MAX) {
            return false;
        }
        ++primitiveId;
        emitter.range = light.range;
        emitter.flags = RAY_PATH_EMITTER_VIRTUAL | (light.twoSided ? RAY_PATH_EMITTER_TWO_SIDED : 0u);
        emitter.shadowStrength = light.castShadows ? std::clamp(light.shadowStrength, 0.0f, 1.0f) : 0;
        emitters.push_back(emitter);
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
