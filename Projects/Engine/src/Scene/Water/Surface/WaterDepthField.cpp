/// @file    WaterDepthField.cpp
/// @brief   RGBA8 地形水深を不変の浅水波減衰 field へ準備する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Engine/Scene/Water/Surface/WaterDepthField.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <Engine/Scene/Water/Surface/WaterTerrainInfo.hpp>
#include "WaterDepthCacheState.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::scene {
namespace water_depth_detail {
namespace {
/// @note プロセス既定の水深キャッシュ状態。テストが ScopedWaterDepthCacheState で差し替えない限りこれが現在になる。
WaterDepthCacheState g_defaultState;
WaterDepthCacheState* g_currentState = &g_defaultState;
} // namespace

WaterDepthCacheState& CurrentWaterDepthCacheState()
{
    return *g_currentState;
}

WaterDepthCacheState* SetCurrentWaterDepthCacheState(WaterDepthCacheState* state)
{
    WaterDepthCacheState* const previous = g_currentState;
    g_currentState = state ? state : &g_defaultState;
    return previous;
}

WaterDepthSceneCache& WaterDepthCacheState::CacheFor(uint64_t generation)
{
    for (size_t i = 0; i < SCENE_CACHE_CAPACITY; ++i) {
        if (cacheGenerations[i] == generation) {
            cacheUse[i] = ++cacheClock;
            return caches[i];
        }
    }
    size_t target = 0;
    for (size_t i = 1; i < SCENE_CACHE_CAPACITY; ++i)
        if (cacheUse[i] < cacheUse[target]) {
            target = i;
        }
    cacheGenerations[target] = generation;
    cacheUse[target] = ++cacheClock;
    caches[target] = {};
    return caches[target];
}
} // namespace water_depth_detail

namespace {
using water_depth_detail::WaterDepthSceneCache;

WaterDepthSceneCache& DepthCacheFor(const Scene& scene)
{
    return water_depth_detail::CurrentWaterDepthCacheState().CacheFor(scene.GetRenderSceneGeneration());
}

float MaterialFloat(const asset::MaterialAssetAuthoring* material, const char* key, float fallback)
{
    if (!material) {
        return fallback;
    }
    const auto found = material->params.find(key);
    if (found == material->params.end() || found->second.empty()
        || !std::isfinite(found->second.front())) {
        return fallback;
    }
    return found->second.front();
}

/// @brief Smoothstep(0, threshold, depth) による浅瀬の振幅係数。
/// @see Docs/design/water-wave-optics-morph.md 「浅水減衰」。
float SmoothAttenuation(float depth, float threshold)
{
    if (depth <= 0.0f) {
        return 0.0f;
    }
    if (depth >= threshold) {
        return 1.0f;
    }
    const float t = depth / threshold;
    return t * t * (3.0f - 2.0f * t);
}

/// @note Horizon の遡上用の高さ包絡。WaterDepthTexelFactors と揃える。
/// @see https://pubs.usgs.gov/publication/70030520 Stockdon et al. (2006), wave runup and swash elevation.
bool TexelFactor(const WaterDepthField& field, size_t pixel, float& out, float landFadeDepth = 0.0f)
{
    const uint8_t flags = field.rgba[pixel + 3];
    if ((flags & 1u) == 0u) {
        out = 1.0f;
        return true;
    }
    const bool dry = (flags & 2u) != 0u;
    if (dry && landFadeDepth <= 0.0f) {
        out = 0.0f;
        return true;
    }
    float depth = 0.0f;
    if (!TryDecodeWaterTerrainDepth(field.rgba[pixel + 1], field.rgba[pixel + 2],
            field.depthRange, depth)) {
        return false;
    }
    if ((flags & 4u) != 0u) {
        out = !dry && depth > 0.0f ? 1.0f : 0.0f;
        return true;
    }
    if (landFadeDepth > 0.0f) {
        constexpr float SHORE_HEIGHT_FACTOR = 0.65f;
        if (dry) {
            depth = (std::min)(depth, 0.0f);
        }
        out = depth < 0.0f
            ? SHORE_HEIGHT_FACTOR * SmoothAttenuation(depth + landFadeDepth, landFadeDepth)
            : SHORE_HEIGHT_FACTOR + (1.0f - SHORE_HEIGHT_FACTOR) * SmoothAttenuation(depth, field.attenuationDepth);
        return std::isfinite(out);
    }
    out = SmoothAttenuation(depth, field.attenuationDepth);
    return std::isfinite(out);
}

bool ValidMapping(const WaterDepthWorldMapping& mapping)
{
    const double rotationLength = mapping.worldToLocalRotation.Length();
    return math::IsFinite(mapping.worldPosition) && math::IsFinite(mapping.worldToLocalRotation)
        && std::isfinite(mapping.signedScaleX) && std::isfinite(mapping.signedScaleZ)
        && std::abs(mapping.signedScaleX) >= 0.0001f && std::abs(mapping.signedScaleZ) >= 0.0001f
        && std::isfinite(mapping.extentX) && mapping.extentX > 0.0f
        && std::isfinite(mapping.extentZ) && mapping.extentZ > 0.0f
        && std::isfinite(rotationLength) && std::abs(rotationLength - 1.0) <= 0.001;
}

bool TryResolveWaterDepthUv(const WaterDepthField& field, math::Vector2 worldXZ, math::Vector2& out)
{
    // 照会位置を確認し、格納バイト数の計算は寸法が範囲内の場合に限る。
    if (!math::IsFinite(worldXZ)) {
        return false;
    }
    if (field.width < 2 || field.height < 2
        || field.width > MAX_HORIZON_WATER_TERRAIN_RESOLUTION || field.height > MAX_HORIZON_WATER_TERRAIN_RESOLUTION) {
        return false;
    }
    if (field.rgba.size() != static_cast<size_t>(field.width) * field.height * 4u
        || !std::isfinite(field.depthRange) || field.depthRange <= 0.0f) {
        return false;
    }

    // ワールド XZ を深度テクスチャの UV に写せる場合だけ変換する。
    if (!ValidMapping(field.mapping)) {
        return false;
    }

    const math::Vector3 relative{
        worldXZ.x - field.mapping.worldPosition.x, 0.0f,
        worldXZ.y - field.mapping.worldPosition.z};
    const math::Vector3 local = field.mapping.worldToLocalRotation * relative;
    const float localX = local.x - field.domain.x * std::copysign(1.0f, field.mapping.signedScaleX);
    const float localZ = local.z - field.domain.y * std::copysign(1.0f, field.mapping.signedScaleZ);
    out = {localX / field.mapping.signedScaleX / field.mapping.extentX + 0.5f,
        localZ / field.mapping.signedScaleZ / field.mapping.extentZ + 0.5f};
    return math::IsFinite(out);
}
} // namespace

bool TryBuildWaterDepthField(const WaterTerrainInfoAtlas& atlas, const WaterComponent& water,
    const Transform& transform, WaterDepthField& out, WaterSurfaceReadView view)
{
    const size_t pixelCount = static_cast<size_t>(atlas.width) * atlas.height;
    const float attenuationDepth = water.EffectiveWaveAttenuationDepth(view);
    const bool hasDomain = atlas.domain.z > 0.0f && atlas.domain.w > 0.0f;

    // アトラスの寸法と RGBA8 の格納範囲を確認してから、中身を参照する。
    if (atlas.width < 2 || atlas.height < 2
        || atlas.width > MAX_HORIZON_WATER_TERRAIN_RESOLUTION || atlas.height > MAX_HORIZON_WATER_TERRAIN_RESOLUTION) {
        return false;
    }
    if (pixelCount > std::numeric_limits<size_t>::max() / 4u || atlas.rgba.size() != pixelCount * 4u) {
        return false;
    }
    if (!std::isfinite(atlas.depthRange) || atlas.depthRange <= 0.0f) {
        return false;
    }

    // 波の減衰に使わない場合も、明示的な領域があれば地形水深を照会できる。
    if (!std::isfinite(attenuationDepth) || attenuationDepth < 0.0f
        || (attenuationDepth == 0.0f && !hasDomain)) {
        return false;
    }
    if (UsesWaterSurfaceGeometry(water, view) && !WaterSurfaceGeometry(water, view)) {
        return false;
    }
    if (!IsWaterSurfaceSupported(water, transform, view)) {
        return false;
    }

    // ワールド XZ とアトラス UV の対応を記録し、検証が済むまで呼び出し元に公開しない。
    WaterDepthField field;
    field.width = atlas.width;
    field.height = atlas.height;
    field.depthRange = atlas.depthRange;
    field.attenuationDepth = attenuationDepth;
    field.signature = atlas.signature;
    field.mapping.worldPosition = transform.worldPosition;
    field.mapping.worldToLocalRotation = transform.worldRotation.Inverse();
    field.mapping.signedScaleX = transform.worldScale.x;
    field.mapping.signedScaleZ = transform.worldScale.z;
    const auto extent = WaterSurfaceLocalExtent(water, view);
    field.domain = atlas.domain;
    field.mapping.extentX = hasDomain ? atlas.domain.z / std::abs(transform.worldScale.x) : extent.x;
    field.mapping.extentZ = hasDomain ? atlas.domain.w / std::abs(transform.worldScale.z) : extent.y;
    field.rgba = atlas.rgba;
    if (!ValidMapping(field.mapping)) {
        return false;
    }
    const float texelWidthX = std::abs(field.mapping.signedScaleX)
        * field.mapping.extentX / static_cast<float>(field.width);
    const float texelWidthZ = std::abs(field.mapping.signedScaleZ)
        * field.mapping.extentZ / static_cast<float>(field.height);
    field.outsideFadeWidth = (std::max)({texelWidthX, texelWidthZ, 1.0f});
    if (!std::isfinite(field.outsideFadeWidth)) {
        return false;
    }
    if (attenuationDepth == 0.0f) {
        out = std::move(field);
        return true;
    }

    std::vector<float> factors(pixelCount);
    float minimumBoundaryFactor = 1.0f;
    for (size_t i = 0; i < pixelCount; ++i) {
        if (!TexelFactor(field, i * 4u, factors[i])) {
            return false;
        }
        const uint32_t x = static_cast<uint32_t>(i % field.width);
        const uint32_t z = static_cast<uint32_t>(i / field.width);
        if (x == 0 || z == 0 || x + 1 == field.width || z + 1 == field.height) {
            minimumBoundaryFactor = (std::min)(minimumBoundaryFactor, factors[i]);
        }
    }

    float maximumU = 0.0f;
    float maximumV = 0.0f;
    for (uint32_t z = 0; z < field.height; ++z) {
        for (uint32_t x = 0; x < field.width; ++x) {
            const size_t index = static_cast<size_t>(z) * field.width + x;
            if (x + 1 < field.width) {
                maximumU = (std::max)(maximumU, std::abs(factors[index + 1] - factors[index]));
            }
            if (z + 1 < field.height) {
                maximumV = (std::max)(maximumV,
                    std::abs(factors[index + field.width] - factors[index]));
            }
        }
    }
    const double gradientX = static_cast<double>(maximumU) * field.width
        / (std::abs(field.mapping.signedScaleX) * field.mapping.extentX);
    const double gradientZ = static_cast<double>(maximumV) * field.height
        / (std::abs(field.mapping.signedScaleZ) * field.mapping.extentZ);
    const double interiorGradient = std::sqrt(gradientX * gradientX + gradientZ * gradientZ);
    // smoothstep の最大傾きは 1.5/width。最小境界 texel が外側の差分を上から抑える。
    const double outsideGradient = 1.5 * (1.0 - minimumBoundaryFactor) / field.outsideFadeWidth;
    field.maximumAttenuationGradient = static_cast<float>(interiorGradient + outsideGradient);
    if (!std::isfinite(field.maximumAttenuationGradient)) {
        return false;
    }
    out = std::move(field);
    return true;
}

bool TrySampleWaterDepthField(const WaterDepthField& field, math::Vector2 worldXZ, WaterDepthSample& out)
{
    return TrySampleWaterDepthField(field, worldXZ, out, WaterDepthAxis::HORIZONTAL);
}

bool TrySampleWaterDepthField(const WaterDepthField& field, math::Vector2 worldXZ, WaterDepthSample& out,
    WaterDepthAxis axis)
{
    // 減衰深度が有効で、深度場の UV へ写せる点だけを扱う。
    if (!std::isfinite(field.attenuationDepth) || field.attenuationDepth <= 0.0f
        || !std::isfinite(field.outsideFadeWidth) || field.outsideFadeWidth <= 0.0f
        || !std::isfinite(field.maximumAttenuationGradient) || field.maximumAttenuationGradient < 0.0f) {
        return false;
    }
    math::Vector2 uv;
    if (!TryResolveWaterDepthUv(field, worldXZ, uv)) {
        return false;
    }
    const auto [u, v] = uv;
    // 範囲の外にある点は、はみ出した距離に応じてフェードさせ、フェード幅以上離れたものは対象外にする。
    WaterDepthSample sample;
    const float outsideUvX = u < 0.0f ? -u : (u > 1.0f ? u - 1.0f : 0.0f);
    const float outsideUvZ = v < 0.0f ? -v : (v > 1.0f ? v - 1.0f : 0.0f);
    const float outsideX = outsideUvX * std::abs(field.mapping.signedScaleX) * field.mapping.extentX;
    const float outsideZ = outsideUvZ * std::abs(field.mapping.signedScaleZ) * field.mapping.extentZ;
    const float outsideDistance = std::sqrt(outsideX * outsideX + outsideZ * outsideZ);
    if (outsideDistance >= field.outsideFadeWidth) {
        out = sample;
        return true;
    }
    if (!std::isfinite(outsideDistance)) {
        return false;
    }

    // UV を端へ丸め、テクセル中心を基準にした座標へ直して、4 つの近傍テクセルを求める。
    const float clampedU = std::clamp(u, 0.0f, 1.0f);
    const float clampedV = std::clamp(v, 0.0f, 1.0f);
    const float x = clampedU * static_cast<float>(field.width) - 0.5f;
    const float z = clampedV * static_cast<float>(field.height) - 0.5f;
    const int rawX0 = static_cast<int>(std::floor(x));
    const int rawZ0 = static_cast<int>(std::floor(z));
    const int x0 = std::clamp(rawX0, 0, static_cast<int>(field.width) - 1);
    const int x1 = std::clamp(rawX0 + 1, 0, static_cast<int>(field.width) - 1);
    const int z0 = std::clamp(rawZ0, 0, static_cast<int>(field.height) - 1);
    const int z1 = std::clamp(rawZ0 + 1, 0, static_cast<int>(field.height) - 1);
    const float tx = x - static_cast<float>(rawX0);
    const float tz = z - static_cast<float>(rawZ0);
    const auto pixel = [&field](int px, int pz) {
        return (static_cast<size_t>(pz) * field.width + static_cast<size_t>(px)) * 4u;
    };
    // 4 つのテクセルから値を読み、双一次補間で深さと向きを求める。
    const float landFadeDepth = axis == WaterDepthAxis::VERTICAL && field.domain.z > 0.0f && field.domain.w > 0.0f
        ? (std::min)(field.depthRange, std::clamp(0.35f * field.attenuationDepth, 0.25f, 2.0f)) : 0.0f;
    float f00 = 0.0f, f10 = 0.0f, f01 = 0.0f, f11 = 0.0f;
    if (!TexelFactor(field, pixel(x0, z0), f00, landFadeDepth)
        || !TexelFactor(field, pixel(x1, z0), f10, landFadeDepth)
        || !TexelFactor(field, pixel(x0, z1), f01, landFadeDepth)
        || !TexelFactor(field, pixel(x1, z1), f11, landFadeDepth)) {
        return false;
    }

    const float lower = f00 + (f10 - f00) * tx;
    const float upper = f01 + (f11 - f01) * tx;
    sample.factor = std::clamp(lower + (upper - lower) * tz, 0.0f, 1.0f);
    const float derivativeU = u < 0.0f || u > 1.0f ? 0.0f
        : ((f10 - f00) * (1.0f - tz) + (f11 - f01) * tz) * static_cast<float>(field.width);
    const float derivativeV = v < 0.0f || v > 1.0f ? 0.0f
        : ((f01 - f00) * (1.0f - tx) + (f11 - f10) * tx) * static_cast<float>(field.height);
    const math::Vector3 worldXToLocal = field.mapping.worldToLocalRotation * math::Vector3::RIGHT;
    const math::Vector3 worldZToLocal = field.mapping.worldToLocalRotation * math::Vector3::FORWARD;
    const float duDx = worldXToLocal.x / field.mapping.signedScaleX / field.mapping.extentX;
    const float dvDx = worldXToLocal.z / field.mapping.signedScaleZ / field.mapping.extentZ;
    const float duDz = worldZToLocal.x / field.mapping.signedScaleX / field.mapping.extentX;
    const float dvDz = worldZToLocal.z / field.mapping.signedScaleZ / field.mapping.extentZ;
    sample.gradient = {
        derivativeU * duDx + derivativeV * dvDx,
        derivativeU * duDz + derivativeV * dvDz
    };
    if (outsideDistance > 0.0f) {
        const float t = outsideDistance / field.outsideFadeWidth;
        const float fade = t * t * (3.0f - 2.0f * t);
        const float fadeDerivative = 6.0f * t * (1.0f - t) / field.outsideFadeWidth;
        const float localOutsideX = std::copysign(outsideX,
            field.mapping.signedScaleX * (u < 0.0f ? -1.0f : 1.0f));
        const float localOutsideZ = std::copysign(outsideZ,
            field.mapping.signedScaleZ * (v < 0.0f ? -1.0f : 1.0f));
        const math::Vector3 outsideWorldUnit = field.mapping.worldToLocalRotation.Inverse()
            * math::Vector3{localOutsideX / outsideDistance, 0.0f, localOutsideZ / outsideDistance};
        const float innerFactor = sample.factor;
        sample.factor = innerFactor + (1.0f - innerFactor) * fade;
        sample.gradient = sample.gradient * (1.0f - fade)
            + math::Vector2{outsideWorldUnit.x, outsideWorldUnit.z}
                * ((1.0f - innerFactor) * fadeDerivative);
    }
    if (!std::isfinite(sample.factor) || !math::IsFinite(sample.gradient)) {
        return false;
    }
    out = sample;
    return true;
}

bool TrySampleWaterTerrainColumn(const WaterDepthField& field, math::Vector2 worldXZ, float& out)
{
    math::Vector2 uv;
    if (!TryResolveWaterDepthUv(field, worldXZ, uv) || uv.x < 0.0f || uv.x > 1.0f
        || uv.y < 0.0f || uv.y > 1.0f) {
        return false;
    }
    const float x = uv.x * static_cast<float>(field.width) - 0.5f;
    const float z = uv.y * static_cast<float>(field.height) - 0.5f;
    const int baseX = static_cast<int>(std::floor(x)), baseZ = static_cast<int>(std::floor(z));
    const float tx = x - static_cast<float>(baseX), tz = z - static_cast<float>(baseZ);
    float coverage = 0.0f;
    float sum = 0.0f;
    for (int dz = 0; dz < 2; ++dz) {
        for (int dx = 0; dx < 2; ++dx) {
            const int column = std::clamp(baseX + dx, 0, static_cast<int>(field.width) - 1);
            const int row = std::clamp(baseZ + dz, 0, static_cast<int>(field.height) - 1);
            const size_t pixel = (static_cast<size_t>(row) * field.width + static_cast<size_t>(column)) * 4u;
            const uint8_t flags = field.rgba[pixel + 3];
            const bool dry = (flags & 2u) != 0u;
            if ((flags & 1u) == 0u || ((flags & 4u) != 0u && !dry)) {
                continue;
            }
            float depth = 0.0f;
            if (!TryDecodeWaterTerrainDepth(field.rgba[pixel + 1], field.rgba[pixel + 2], field.depthRange, depth)) {
                return false;
            }
            if (dry) {
                depth = (std::min)(depth, 0.0f);
            }
            const float weight = (dx == 0 ? 1.0f - tx : tx) * (dz == 0 ? 1.0f - tz : tz);
            coverage += weight;
            sum += weight * depth;
        }
    }
    if (coverage <= 1.0e-4f) {
        return false;
    }
    out = sum / coverage;
    return true;
}

void PrepareWaterDepthFields(Scene& scene, WaterSurfaceReadView view)
{
    // シーンごとのキャッシュを引き、地形情報の入力を集める。
    auto& cache = DepthCacheFor(scene);
    WaterTerrainInfoInputs inputs;
    if (!cache.terrain.TryCollect(scene, inputs)) {
        cache.atlases.clear();
        for (EntityID id : scene.GetEntities<WaterComponent>())
            if (auto* water = scene.GetComponent<WaterComponent>(id)) {
                const bool hasPublishedSimulation = view == WaterSurfaceReadView::SIMULATION
                    && water->simulationReadEnabled && water->simulationSurfacePublished;
                if (!hasPublishedSimulation) {
                    water->depthField.reset();
                }
            }
        return;
    }

    // 水のコンポーネントごとに、深度場を作り直すかキャッシュを再利用するかを決める。
    std::unordered_map<std::string, asset::MaterialAsset::AuthoringSnapshotPtr> materials;
    std::unordered_set<uint64_t> liveAtlases;
    for (EntityID id : scene.GetEntities<WaterComponent>()) {
        WaterComponent* water = scene.GetComponent<WaterComponent>(id);
        GameObject* object = scene.GetGameObject(id);
        const bool hasPublishedSimulation = water && view == WaterSurfaceReadView::SIMULATION
            && water->simulationReadEnabled && water->simulationSurfacePublished;
        if (hasPublishedSimulation) {
            continue;
        }
        if (water && WaterSurfaceZoneOwner(*water, view).IsValid()) {
            water->depthField.reset();
            continue;
        }
        const float attenuationDepth = water ? water->EffectiveWaveAttenuationDepth(view) : 0.0f;
        const bool needsTerrainColumn = water && !inputs.terrains.empty() && WaterSurfaceUsesHorizon(*water, view);

        // 有効な水面のうち、波の減衰か地形水深の照会でアトラスが必要なものだけを処理する。
        const bool activeWater = water && object && water->enabled && object->activeInHierarchy();
        const bool needsDepthField = activeWater && std::isfinite(attenuationDepth) && attenuationDepth >= 0.0f
            && (attenuationDepth != 0.0f || needsTerrainColumn);
        if (!needsDepthField) {
            if (water) {
                water->depthField.reset();
            }
            continue;
        }

        // ベイク対象外の姿勢や形状では、前回の深度フィールドも無効にする。
        if (!IsWaterSurfaceSupported(*water, WaterSurfaceTransform(*water, object->transform, view), view)) {
            water->depthField.reset();
            continue;
        }

        // マテリアルの泡・減衰の設定から、ベイクの解像度と範囲を決める。
        asset::MaterialAsset::AuthoringSnapshotPtr materialSnapshot;
        if (!water->materialPath.empty()) {
            const auto found = materials.find(water->materialPath);
            if (found != materials.end()) {
                materialSnapshot = found->second;
            } else {
                const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(water->materialPath);
                materialSnapshot = asset::ReadMaterialAuthoring(handle);
                materials.emplace(water->materialPath, materialSnapshot);
            }
        }

        const auto* material = materialSnapshot ? &materialSnapshot->Data() : nullptr;
        WaterTerrainBakeSettings settings;
        const Transform& pose = WaterSurfaceTransform(*water, object->transform, view);
        const auto resolution = ResolveWaterTerrainBakeResolution(inputs, *water, pose, view);
        settings.width = static_cast<uint32_t>(resolution.x);
        settings.height = static_cast<uint32_t>(resolution.y);
        settings.foamThreshold = (std::max)(MaterialFloat(material, "foamThreshold", 0.3f), 0.0f);
        settings.foamFade = (std::max)(MaterialFloat(material, "foamFade", 0.5f), 0.0f);
        settings.depthRange = (std::max)(water->buoyancyDepth, attenuationDepth);

        uint64_t signature = 0;
        if (!TryComputeWaterTerrainInfoSignature(inputs, *water, pose, settings, signature, view)) {
            water->depthField.reset();
            continue;
        }
        // 生きているアトラスを記録し、署名と減衰深度が前回と同じなら再ベイクしない。
        const auto lifetime = scene.GetComponentLifetime<WaterComponent>(id);
        if (lifetime != 0) {
            liveAtlases.insert(lifetime);
        }
        if (water->depthField && water->depthField->signature == signature
            && water->depthField->attenuationDepth == attenuationDepth) {
            continue;
        }

        WaterTerrainInfoAtlas atlas;
        WaterDepthField field;
        const bool baked = lifetime != 0
            ? cache.atlases[lifetime].TryBake(inputs, *water, pose, settings, atlas, view)
            : TryBakeWaterTerrainInfo(inputs, *water, pose, settings, atlas, view);
        if (!baked
            || !TryBuildWaterDepthField(atlas, *water, pose, field, view)) {
            water->depthField.reset();
            continue;
        }
        water->depthField = std::make_shared<const WaterDepthField>(std::move(field));
    }
    // もう使われないアトラスをキャッシュから捨てる。
    std::erase_if(cache.atlases, [&](const auto& entry) { return !liveAtlases.contains(entry.first); });
}
} // namespace fbzz::scene

