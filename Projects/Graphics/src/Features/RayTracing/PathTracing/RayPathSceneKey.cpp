/// @file    RayPathSceneKey.cpp
/// @brief   Path シーンの内容を比べるキー (32 ビット語の列) を、形状・光源・材質・診断から作る。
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

namespace {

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

} // namespace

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

} // namespace fbzz::renderer::ray_path_detail
