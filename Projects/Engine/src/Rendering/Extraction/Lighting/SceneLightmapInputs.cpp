/// @file    SceneLightmapInputs.cpp
/// @brief   シーンの固定ライトと静的メッシュを照度ベイクへ渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#include <Engine/Rendering/Extraction/Lighting/SceneLightmapInputs.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/View/Lighting/ColorTemperature.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace fbzz::scene {
namespace {

class LightmapHash {
public:
    void Add(uint32_t value)
    {
        for (uint32_t shift = 0; shift < 32; shift += 8) {
            m_value ^= (value >> shift) & 255u;
            m_value *= ::fbzz::util::FNV1A_64_PRIME;
        }
    }

    void Add(float value)
    {
        Add(value == 0.0f ? 0u : std::bit_cast<uint32_t>(value));
    }

    void Add(math::Vector3 value)
    {
        Add(value.x);
        Add(value.y);
        Add(value.z);
    }

    int64_t Value() const { return std::bit_cast<int64_t>(m_value); }

private:
    uint64_t m_value = ::fbzz::util::FNV1A_64_OFFSET_BASIS; ///< FNV-1a の途中のハッシュ値。
};

const MeshRenderer* GetStaticMeshRenderer(GameObject& owner)
{
    const auto* component = owner.GetComponent<MeshRenderer>();
    if (!owner.activeInHierarchy() || owner.IsRuntimeGenerated() || !component || !component->enabled
        || owner.GetComponent<SkinnedMeshRenderer>()) {
        return nullptr;
    }
    const auto* mesh = component->mesh;
    if (!mesh || mesh->isSkinned || mesh->cpuVertices.empty() || mesh->cpuIndices.empty()
        || mesh->cpuIndices.size() % 3 != 0) {
        return nullptr;
    }
    return component;
}

} // namespace

bool CaptureLightmapLight(GameObject& owner, asset::LightmapLight& output)
{
    const auto* settings = owner.GetComponent<LightComponent>();
    if (!owner.activeInHierarchy() || owner.IsRuntimeGenerated() || !settings || !settings->enabled) {
        return false;
    }
    const bool spot = settings->type == LightComponent::Type::Spot;
    if (!spot && settings->type != LightComponent::Type::Point) {
        return false;
    }
    if (!settings->cookiePath.empty() || settings->flickerMode != LightComponent::FlickerMode::Off
        || settings->shadowMode == LightComponent::ShadowMode::STENCIL_VOLUME) {
        return false;
    }

    // 抽出済みライトと同じワールド値、色温度、半角をベイクに渡す。
    asset::LightmapLight light{};
    light.position = owner.transform.worldPosition;
    light.color = settings->useColorTemperature
        ? renderer::ColorFromTemperature(settings->colorTemperature) : settings->color;
    light.intensity = settings->intensity;
    light.range = settings->range;
    light.shadowStrength = settings->castShadows ? settings->shadowStrength : 0.0f;
    light.spot = spot;
    if (spot) {
        light.direction = owner.transform.forward.Normalized();
        light.innerCos = std::cos(settings->innerCone * math::DEG2RAD);
        light.outerCos = std::cos(settings->outerCone * math::DEG2RAD);
    }
    output = light;
    return true;
}

bool CaptureLightmapReceiver(GameObject& owner, std::vector<asset::LightmapVertex>& vertices,
    std::vector<uint32_t>& indices)
{
    const auto* component = GetStaticMeshRenderer(owner);
    if (!component) {
        return false;
    }
    const auto& mesh = *component->mesh;
    if (mesh.cpuLightmapUvs.size() != mesh.cpuVertices.size()) {
        return false;
    }

    // 非一様スケールの法線にも対応するため逆転置行列を使う。
    const math::Matrix4 world = owner.transform.GetWorldMatrix();
    const math::Matrix4 normalMatrix = math::Matrix4::InverseTransposeAffine(world);
    vertices.clear();
    vertices.reserve(mesh.cpuVertices.size());
    for (size_t index = 0; index < mesh.cpuVertices.size(); ++index) {
        const auto& vertex = mesh.cpuVertices[index];
        const auto position = (world * math::Vector4{vertex.position, 1.0f}).XYZ();
        const auto normal = (normalMatrix * math::Vector4{vertex.normal, 0.0f}).XYZ();
        vertices.push_back({position, normal, mesh.cpuLightmapUvs[index]});
    }
    indices = mesh.cpuIndices.Values();
    return true;
}

bool AppendLightmapOccluder(GameObject& owner, std::vector<asset::LightmapTriangle>& triangles)
{
    const auto* component = GetStaticMeshRenderer(owner);
    if (!component || !component->castShadows || !component->bakeStaticShadow) {
        return false;
    }
    const auto& mesh = *component->mesh;
    if (std::any_of(mesh.cpuIndices.begin(), mesh.cpuIndices.end(), [&mesh](uint32_t index) {
            return index >= mesh.cpuVertices.size();
        })) {
        return false;
    }

    const math::Matrix4 world = owner.transform.GetWorldMatrix();
    for (size_t index = 0; index < mesh.cpuIndices.size(); index += 3) {
        asset::LightmapTriangle triangle{};
        for (size_t corner = 0; corner < triangle.positions.size(); ++corner) {
            const auto& vertex = mesh.cpuVertices[mesh.cpuIndices[index + corner]];
            triangle.positions[corner] = (world * math::Vector4{vertex.position, 1.0f}).XYZ();
        }
        triangles.push_back(triangle);
    }
    return true;
}

int64_t LightmapReceiverSignature(std::span<const asset::LightmapVertex> vertices, std::span<const uint32_t> indices)
{
    LightmapHash hash;
    hash.Add(static_cast<uint32_t>(vertices.size()));
    hash.Add(static_cast<uint32_t>(indices.size()));
    for (const auto& vertex : vertices) {
        hash.Add(vertex.position);
        hash.Add(vertex.normal);
        hash.Add(vertex.uv2.x);
        hash.Add(vertex.uv2.y);
    }
    for (const uint32_t index : indices) {
        hash.Add(index);
    }
    return hash.Value();
}

int64_t LightmapLightSignature(const asset::LightmapLight& light)
{
    LightmapHash hash;
    hash.Add(static_cast<uint32_t>(light.spot));
    hash.Add(light.position);
    hash.Add(light.direction);
    hash.Add(light.color);
    hash.Add(light.intensity);
    hash.Add(light.range);
    hash.Add(light.innerCos);
    hash.Add(light.outerCos);
    hash.Add(light.shadowStrength);
    return hash.Value();
}

bool MatchesLightmapLightSource(const asset::LightmapLight& current, const math::Vector3& bakedPosition,
    const math::Vector3& bakedDirection, int64_t bakedSignature)
{
    if (LightmapLightSignature(current) == bakedSignature) {
        return true;
    }

    // シーンのクォータニオンを再読込すると、正規化後の照射軸がわずかに丸め直される。
    constexpr float POSITION_TOLERANCE_METERS = 0.0001f;
    constexpr float DIRECTION_TOLERANCE = 0.00001f;
    if (!((current.position - bakedPosition).LengthSq() <= POSITION_TOLERANCE_METERS * POSITION_TOLERANCE_METERS
        && (current.direction - bakedDirection).LengthSq() <= DIRECTION_TOLERANCE * DIRECTION_TOLERANCE)) {
        return false;
    }
    auto resolved = current;
    resolved.position = bakedPosition;
    resolved.direction = bakedDirection;
    return LightmapLightSignature(resolved) == bakedSignature;
}

int64_t LightmapOccluderSignature(std::span<const asset::LightmapTriangle> triangles)
{
    LightmapHash hash;
    for (const auto& triangle : triangles) {
        for (const auto& position : triangle.positions) {
            hash.Add(position);
        }
    }
    return hash.Value();
}

} // namespace fbzz::scene
