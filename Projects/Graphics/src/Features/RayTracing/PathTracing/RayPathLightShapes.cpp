/// @file    RayPathLightShapes.cpp
/// @brief   光源と発光三角形から、Path の発光面レコードと光源の形 (矩形・円盤など) を作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayPathSceneInternal.hpp"

#include <Graphics/Features/RayTracing/PathTracing/RayPathScene.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <limits>

namespace fbzz::renderer::ray_path_detail {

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

namespace {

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

} // namespace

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

namespace {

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

} // namespace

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

namespace {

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

} // namespace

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

} // namespace fbzz::renderer::ray_path_detail
