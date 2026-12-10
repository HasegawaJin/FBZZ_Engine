/// @file    WaterTerrainInfo.cpp
/// @brief   複数 Terrain の鉛直水深・岸泡を検証し、水域 UV へ焼く。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Engine/Scene/Water/Surface/WaterTerrainInfo.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Asset/Terrain/TerrainSurfaceGeometry.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <utility>
#include <unordered_set>

namespace fbzz::scene {
namespace {
constexpr uint64_t HASH_BASIS = ::fbzz::util::FNV1A_64_OFFSET_BASIS;

/// @see https://www.ietf.org/archive/id/draft-eastlake-fnv-25.html FNV Basics, section 2（作業草案）。
void Mix(uint64_t& hash, uint64_t value)
{
    for (unsigned byte = 0; byte < 8; ++byte) {
        hash ^= (value >> (byte * 8u)) & 255u;
        hash *= ::fbzz::util::FNV1A_64_PRIME;
    }
}
void MixFloat(uint64_t& hash, float value)
{
    Mix(hash, std::bit_cast<uint32_t>(value));
}
void MixVector(uint64_t& hash, const math::Vector3& value)
{
    MixFloat(hash, value.x);
    MixFloat(hash, value.y);
    MixFloat(hash, value.z);
}
void MixTransform(uint64_t& hash, const Transform& transform)
{
    MixVector(hash, transform.worldPosition);
    MixVector(hash, transform.worldScale);
    MixFloat(hash, transform.worldRotation.x);
    MixFloat(hash, transform.worldRotation.y);
    MixFloat(hash, transform.worldRotation.z);
    MixFloat(hash, transform.worldRotation.w);
}
bool ValidParameters(float waterY, float depthLimit, float threshold, float fade)
{
    return std::isfinite(waterY) && std::isfinite(depthLimit) && depthLimit > 0.0f
        && std::isfinite(threshold) && std::isfinite(fade) && fade >= 0.0f;
}
bool ValidTerrainShape(const TerrainComponent& terrain, const Transform& transform)
{
    if (terrain.columns < 2 || terrain.rows < 2 || !std::isfinite(terrain.cellSize) || terrain.cellSize <= 0.0f
        || !std::isfinite(terrain.maxHeight)) {
        return false;
    }
    const size_t columns = static_cast<size_t>(terrain.columns), rows = static_cast<size_t>(terrain.rows);
    if (rows > std::numeric_limits<size_t>::max() / columns || terrain.heightData.size() != columns * rows
        || (!terrain.holeData.empty() && terrain.holeData.size() != (columns - 1) * (rows - 1))) {
        return false;
    }
    math::Vector3 normal;
    return math::IsFinite(transform.worldPosition) && TryTerrainNormalToWorld(transform, math::Vector3::UP, normal);
}
void MixTerrainLayout(uint64_t& hash, const TerrainComponent& terrain)
{
    Mix(hash, static_cast<uint64_t>(terrain.columns));
    Mix(hash, static_cast<uint64_t>(terrain.rows));
    MixFloat(hash, terrain.cellSize);
    MixFloat(hash, terrain.maxHeight);
    Mix(hash, terrain.heightData.size());
    Mix(hash, terrain.surfacePositions.size());
    Mix(hash, terrain.surfaceIndices.size());
}
uint64_t ContentSignature(const TerrainComponent& terrain)
{
    uint64_t hash = HASH_BASIS;
    Mix(hash, terrain.surfaceRevision);
    Mix(hash, terrain.heightDirty);
    MixTerrainLayout(hash, terrain);
    Mix(hash, terrain.holeData.size());
    return hash;
}
bool IsUpright(const Transform& transform)
{
    const auto up = transform.worldRotation * math::Vector3::UP;
    return up.x == 0.0f && up.z == 0.0f;
}
bool SupportsLocalAtlasProjection(const Transform& transform)
{
    const auto rotation = transform.worldRotation;
    // 高さ照会はクォータニオンの逆元を使う。領域の投影は正規化されたヨー回転に限る。
    return rotation.x == 0.0f && rotation.z == 0.0f && std::abs(rotation.Length() - 1.0f) <= 0.000001f;
}
bool IsContiguousHeightPreview(const TerrainComponent& terrain, uint64_t previousRevision)
{
    const auto& preview = terrain.heightPreview;
    const auto& region = preview.region;
    return !terrain.heightDirty && preview.revision == terrain.surfaceRevision
        && preview.baseRevision == previousRevision && preview.baseRevision != preview.revision
        && !region.Empty() && region.minX >= 0 && region.minZ >= 0
        && region.maxX < terrain.columns && region.maxZ < terrain.rows;
}
bool SourceBounds(WaterTerrainSource& source, float minHeight, float maxHeight)
{
    const auto& terrain = *source.terrain;
    const float width = static_cast<float>(terrain.columns - 1) * terrain.cellSize;
    const float depth = static_cast<float>(terrain.rows - 1) * terrain.cellSize;
    bool first = true;
    for (const float x : {0.0f, width}) for (const float z : {0.0f, depth}) for (const float y : {minHeight, maxHeight}) {
        const auto& pose = source.transform;
        const auto world = pose.worldPosition + pose.worldRotation * math::Vector3{
            x * pose.worldScale.x, y * pose.worldScale.y, z * pose.worldScale.z};
        if (!math::IsFinite(world)) {
            return false;
        }
        if (first) {
            source.boundsMin = source.boundsMax = world;
            first = false;
        } else {
            source.boundsMin = {(std::min)(source.boundsMin.x, world.x), (std::min)(source.boundsMin.y, world.y), (std::min)(source.boundsMin.z, world.z)};
            source.boundsMax = {(std::max)(source.boundsMax.x, world.x), (std::max)(source.boundsMax.y, world.y), (std::max)(source.boundsMax.z, world.z)};
        }
    }
    for (const auto& local : terrain.surfacePositions) {
        const auto& pose = source.transform;
        const auto world = pose.worldPosition + pose.worldRotation * math::Vector3{
            local.x * pose.worldScale.x, local.y * pose.worldScale.y, local.z * pose.worldScale.z};
        if (!math::IsFinite(world)) {
            return false;
        }
        source.boundsMin = {(std::min)(source.boundsMin.x, world.x), (std::min)(source.boundsMin.y, world.y), (std::min)(source.boundsMin.z, world.z)};
        source.boundsMax = {(std::max)(source.boundsMax.x, world.x), (std::max)(source.boundsMax.y, world.y), (std::max)(source.boundsMax.z, world.z)};
    }
    // TRS と鉛直 ray の丸め差で、水際の境界セルを早期除外しないよう外側へ広げる。
    const float marginX = (std::max)(0.0001f, 8.0f * std::numeric_limits<float>::epsilon()
        * (std::max)(std::abs(source.boundsMin.x), std::abs(source.boundsMax.x)));
    const float marginZ = (std::max)(0.0001f, 8.0f * std::numeric_limits<float>::epsilon()
        * (std::max)(std::abs(source.boundsMin.z), std::abs(source.boundsMax.z)));
    source.boundsMin.x -= marginX;
    source.boundsMax.x += marginX;
    source.boundsMin.z -= marginZ;
    source.boundsMax.z += marginZ;
    return math::IsFinite(source.boundsMin) && math::IsFinite(source.boundsMax);
}
float ShoreFoam(double depth, float threshold, float fade)
{
    if (fade == 0.0f) {
        return depth < threshold ? 1.0f : 0.0f;
    }
    const double t = (std::clamp)((depth - (static_cast<double>(threshold) - fade)) / (2.0 * fade), 0.0, 1.0);
    return static_cast<float>(1.0 - t * t * (3.0 - 2.0 * t));
}

bool ValidWaterTerrainSource(const WaterTerrainSource& source)
{
    return source.terrain && math::IsFinite(source.boundsMin) && math::IsFinite(source.boundsMax);
}

void ConsiderWaterTerrainBottom(const WaterTerrainSource& source, math::Vector2 worldXZ, WaterTerrainSample& sample)
{
    if (worldXZ.x < source.boundsMin.x || worldXZ.x > source.boundsMax.x
        || worldXZ.y < source.boundsMin.z || worldXZ.y > source.boundsMax.z) {
        return;
    }
    TerrainSurfaceSample bottom;
    if (TrySampleTerrainWorld(*source.terrain, source.transform, worldXZ.x, worldXZ.y, bottom)
        && (!sample.hasBottom || bottom.position.y > sample.bottomY)) {
        sample.hasBottom = true;
        sample.bottomY = bottom.position.y;
    }
}

void SetWaterTerrainDepth(WaterTerrainSample& sample, float meanWaterY, float depthLimit, float foamThreshold, float foamFade)
{
    sample.signedDepth = sample.depth = depthLimit;
    if (sample.hasBottom) {
        sample.signedDepth = static_cast<double>(meanWaterY) - sample.bottomY;
        sample.dry = sample.signedDepth <= 0.0;
        sample.depth = static_cast<float>((std::clamp)(sample.signedDepth, 0.0, static_cast<double>(depthLimit)));
        sample.shoreFoam = sample.dry ? 0.0f : ShoreFoam(sample.signedDepth, foamThreshold, foamFade);
    }
}
}

bool WaterTerrainInfoCache::TryCollect(const Scene& scene, WaterTerrainInfoInputs& out)
{
    // Scene が作り直されていたら、前回の検証結果を捨てる。
    if (m_sceneGeneration != scene.GetRenderSceneGeneration()) {
        m_sceneGeneration = scene.GetRenderSceneGeneration();
        m_validations.clear();
    }
    WaterTerrainInfoInputs inputs;
    inputs.signature = HASH_BASIS;
    Mix(inputs.signature, m_sceneGeneration);
    // 有効な地形ごとに、形状の検証と高さの範囲の計算を行い、入力の署名へ混ぜる。
    // 検証結果は地形の寿命 ID で保持し、内容の署名が変わらない限り再利用する。無効な地形があれば false で終える。
    std::unordered_set<uint64_t> live;
    for (const EntityID id : scene.GetEntities<TerrainComponent>()) {
        auto* object = scene.GetGameObject(id);
        const auto* terrain = object ? object->GetComponent<TerrainComponent>() : nullptr;
        if (!object || !terrain || !terrain->enabled || !object->activeInHierarchy() || terrain->heightData.empty()) {
            continue;
        }
        if (!ValidTerrainShape(*terrain, object->transform)) {
            return false;
        }
        const uint64_t entityKey = (static_cast<uint64_t>(id.generation) << 32u) | id.index;
        const uint64_t key = scene.GetComponentLifetime<TerrainComponent>(id);
        if (key == 0) {
            return false;
        }
        live.insert(key);
        const uint64_t content = ContentSignature(*terrain);
        auto found = m_validations.find(key);
        const bool upright = IsUpright(object->transform);
        if (found == m_validations.end() || found->second.signature != content
            || (found->second.conservative && !upright)) {
            const Validation* previous = found != m_validations.end() ? &found->second : nullptr;
            found = m_validations.insert_or_assign(key, ValidateTerrain(*terrain, content, previous, upright)).first;
        }
        if (!found->second.valid) {
            return false;
        }
        WaterTerrainSource source{terrain, object->transform, {}, {}, key};
        if (!SourceBounds(source, found->second.minHeight, found->second.maxHeight)) {
            return false;
        }
        inputs.terrains.push_back(source);
        Mix(inputs.signature, entityKey);
        Mix(inputs.signature, key);
        Mix(inputs.signature, content);
        MixTransform(inputs.signature, source.transform);
    }
    // 存在しなくなった地形の検証結果を捨て、集めた入力を出力へ渡す。
    std::erase_if(m_validations, [&live](const auto& entry) { return !live.contains(entry.first); });
    out = std::move(inputs);
    return true;
}

WaterTerrainInfoCache::Validation WaterTerrainInfoCache::ValidateTerrain(const TerrainComponent& terrain,
    uint64_t content, const Validation* previous, bool upright)
{
    uint64_t layout = HASH_BASIS;
    MixTerrainLayout(layout, terrain);
    Validation validation;
    validation.signature = content;
    validation.revision = terrain.surfaceRevision;
    validation.layout = layout;
    const bool local = previous && previous->valid && previous->layout == layout && upright
        && IsContiguousHeightPreview(terrain, previous->revision);
    // 高さの値がすべて有限かを確かめながら、最小・最大の高さを更新する。
    const auto validate = [&](std::span<const float> values) {
        for (const float value : values) {
            const float height = value * terrain.maxHeight;
            if (!std::isfinite(height)) {
                validation.valid = false;
                return;
            }
            validation.minHeight = (std::min)(validation.minHeight, height);
            validation.maxHeight = (std::max)(validation.maxHeight, height);
        }
    };
    // 連続した高さの編集 (プレビュー) で、地形の配置が変わらず傾いてもいないときは、前回の範囲を保守的な境界として使い、
    // 変更された領域だけを検証する。それ以外は全体を検証し直す。
    if (!local) {
        validation.valid = IsValidTerrainSurfaceGeometry(terrain.surfacePositions, terrain.surfaceIndices);
        validation.minHeight = std::numeric_limits<float>::infinity();
        validation.maxHeight = -validation.minHeight;
        validate(terrain.heightData);
        return validation;
    }
    // 従来の極値は引き続き保守的な境界として使える。傾きのない地形の XZ 境界は高さに依存しない。
    validation.valid = true;
    validation.conservative = true;
    validation.minHeight = previous->minHeight;
    validation.maxHeight = previous->maxHeight;
    if (terrain.heightPreview.heightChanged) {
        const auto& region = terrain.heightPreview.region;
        const auto heights = std::span<const float>(terrain.heightData);
        const auto width = static_cast<size_t>(region.maxX - region.minX + 1);
        for (int z = region.minZ; z <= region.maxZ && validation.valid; ++z) {
            validate(heights.subspan(static_cast<size_t>(z) * terrain.columns + region.minX, width));
        }
    }
    return validation;
}

bool TrySampleWaterTerrainInfo(const WaterTerrainInfoInputs& inputs, math::Vector2 worldXZ,
    const WaterTerrainDepthSettings& depth, WaterTerrainSample& out)
{
    if (!std::isfinite(worldXZ.x) || !std::isfinite(worldXZ.y)
        || !ValidParameters(depth.meanWaterY, depth.depthLimit, depth.foamThreshold, depth.foamFade)) {
        return false;
    }
    WaterTerrainSample sample;
    for (const auto& source : inputs.terrains) {
        if (!ValidWaterTerrainSource(source)) {
            return false;
        }
        ConsiderWaterTerrainBottom(source, worldXZ, sample);
    }
    SetWaterTerrainDepth(sample, depth.meanWaterY, depth.depthLimit, depth.foamThreshold, depth.foamFade);
    out = sample;
    return true;
}

math::Vector2 ResolveWaterTerrainBakeResolution(const WaterTerrainInfoInputs& inputs,
    const WaterComponent& water, const Transform& transform, WaterSurfaceReadView view)
{
    if (!inputs.terrains.empty() && WaterSurfaceUsesHorizon(water, view)) {
        constexpr float resolution = static_cast<float>(MAX_HORIZON_WATER_TERRAIN_RESOLUTION);
        return {resolution, resolution};
    }
    const auto extent = WaterSurfaceLocalExtent(water, view);
    constexpr float maxResolution = static_cast<float>(MAX_FINITE_WATER_TERRAIN_RESOLUTION);
    const auto dimension = [maxResolution](float size, float scale) {
        const float meters = size * std::abs(scale);
        return std::isfinite(meters) ? (std::clamp)(std::ceil(meters), 64.0f, maxResolution) : 64.0f;
    };
    return {dimension(extent.x, transform.worldScale.x), dimension(extent.y, transform.worldScale.z)};
}

namespace {
bool TryWaterTerrainSignature(uint64_t sourceSignature, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings, uint64_t& out,
    WaterSurfaceReadView view)
{
    const float depthRange = settings.depthRange == 0.0f ? water.buoyancyDepth : settings.depthRange;
    const float attenuationDepth = water.EffectiveWaveAttenuationDepth(view);
    const bool horizon = WaterSurfaceUsesHorizon(water, view);
    const uint32_t maxResolution = horizon ? MAX_HORIZON_WATER_TERRAIN_RESOLUTION : MAX_FINITE_WATER_TERRAIN_RESOLUTION;
    if (!IsWaterSurfaceSupported(water, transform, view)) {
        return false;
    }

    // 地形との水深を格納するための範囲と、泡の評価パラメーターを確認する。
    const auto isValidDepth = [](float depth) { return std::isfinite(depth) && depth >= 0.0f; };
    if (!isValidDepth(water.buoyancyDepth) || !isValidDepth(attenuationDepth) || !isValidDepth(settings.depthRange)) {
        return false;
    }
    if (!ValidParameters(transform.worldPosition.y, depthRange, settings.foamThreshold, settings.foamFade)) {
        return false;
    }
    if (settings.width == 0 || settings.height == 0 || settings.width > maxResolution || settings.height > maxResolution) {
        return false;
    }

    // ベイク結果に影響する水面形状、焼き込み範囲、設定を署名に含める。
    uint64_t signature = sourceSignature;
    MixTransform(signature, transform);
    MixFloat(signature, water.extentX);
    MixFloat(signature, water.extentZ);
    MixFloat(signature, water.buoyancyDepth);
    MixFloat(signature, attenuationDepth);
    Mix(signature, horizon);
    Mix(signature, static_cast<uint64_t>(WaterSurfaceEffectiveShape(water, view)));
    if (const WaterSplineSnapshot* geometry = WaterSurfaceGeometry(water, view)) {
        Mix(signature, geometry->signature);
    }
    MixFloat(signature, settings.foamThreshold);
    MixFloat(signature, settings.foamFade);
    MixFloat(signature, settings.depthRange);
    Mix(signature, settings.width);
    Mix(signature, settings.height);
    out = signature;
    return true;
}

struct AtlasMapping {
    math::Vector2 center;
    math::Vector2 extent;
};

/// @brief 水面の基準ポーズ・変位前のワールド座標への写像・読み取りビューをまとめた焼き込み対象。
struct AtlasSurface {
    const WaterComponent& water; ///< 水域。
    const Transform& transform; ///< 水面のポーズ。
    WaterSurfaceReadView view; ///< 読み取りビュー。
};

/// @brief 全地形の境界の角をポーズのローカル XZ (符号付きスケールで補正済み) へ写し、範囲を求める。
void ProjectTerrainBoundsToLocal(const WaterTerrainInfoInputs& inputs, const Transform& transform,
    math::Vector2& minimum, math::Vector2& maximum)
{
    const auto inverseRotation = transform.worldRotation.Inverse();
    const float signX = std::copysign(1.0f, transform.worldScale.x);
    const float signZ = std::copysign(1.0f, transform.worldScale.z);
    const float largest = std::numeric_limits<float>::max();
    minimum = {largest, largest};
    maximum = {-largest, -largest};
    for (const auto& terrain : inputs.terrains) {
        for (float x : {terrain.boundsMin.x, terrain.boundsMax.x}) {
            for (float z : {terrain.boundsMin.z, terrain.boundsMax.z}) {
                const auto local = inverseRotation * math::Vector3{
                    x - transform.worldPosition.x, 0.0f, z - transform.worldPosition.z};
                minimum.x = (std::min)(minimum.x, local.x * signX);
                minimum.y = (std::min)(minimum.y, local.z * signZ);
                maximum.x = (std::max)(maximum.x, local.x * signX);
                maximum.y = (std::max)(maximum.y, local.z * signZ);
            }
        }
    }
}

/// @brief Horizon の水面で、全地形を覆う範囲へアトラスの領域と写像を合わせる。
/// @return 範囲が有限でないか、幅が正でなければ false。
bool FitHorizonAtlasDomain(const WaterTerrainInfoInputs& inputs, const Transform& transform,
    WaterTerrainInfoAtlas& atlas, AtlasMapping& mapping)
{
    math::Vector2 minimum;
    math::Vector2 maximum;
    ProjectTerrainBoundsToLocal(inputs, transform, minimum, maximum);
    const auto center = minimum * 0.5f + maximum * 0.5f;
    const auto span = maximum - minimum;
    // 両端に空テクセルを 1 個ずつ置き、境界のクランプで最後の地形タイルが沖へ伸びないようにする。
    const math::Vector2 padded{
        span.x + 2.0f * (std::max)(1.0f, span.x / (std::max)(1.0f, static_cast<float>(atlas.width) - 2.0f)),
        span.y + 2.0f * (std::max)(1.0f, span.y / (std::max)(1.0f, static_cast<float>(atlas.height) - 2.0f))};
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(padded.x)
        || !std::isfinite(padded.y) || padded.x <= 0.0f || padded.y <= 0.0f) {
        return false;
    }
    const float scaleX = std::abs(transform.worldScale.x), scaleZ = std::abs(transform.worldScale.z);
    atlas.domain = {center.x, center.y, padded.x, padded.y};
    mapping.center = {center.x / scaleX, center.y / scaleZ};
    mapping.extent = {padded.x / scaleX, padded.y / scaleZ};
    return true;
}

bool PrepareWaterTerrainAtlas(const WaterTerrainInfoInputs& inputs, const AtlasSurface& surface,
    const WaterTerrainBakeSettings& settings, WaterTerrainInfoAtlas& atlas, AtlasMapping& mapping)
{
    const WaterComponent& water = surface.water;
    if (!TryWaterTerrainSignature(inputs.signature, water, surface.transform, settings, atlas.signature,
            surface.view)) {
        return false;
    }
    atlas.width = settings.width;
    atlas.height = settings.height;
    atlas.depthRange = settings.depthRange == 0.0f ? water.buoyancyDepth : settings.depthRange;
    mapping.extent = WaterSurfaceLocalExtent(water, surface.view);
    if (WaterSurfaceUsesHorizon(water, surface.view) && !inputs.terrains.empty()) {
        return FitHorizonAtlasDomain(inputs, surface.transform, atlas, mapping);
    }
    return true;
}

/// @brief アトラスの領域を地形ごとの鉛直水深で焼く。領域は、重なる地形が 2 つ以上ならタイルへ再帰的に分ける。
class AtlasBaker {
public:
    AtlasBaker(const WaterTerrainInfoInputs& inputs, const AtlasSurface& surface,
        const WaterTerrainBakeSettings& settings, const AtlasMapping& mapping, WaterTerrainInfoAtlas& atlas)
        : m_inputs(inputs), m_settings(settings), m_mapping(mapping), m_atlas(atlas),
          m_world(surface.transform.GetWorldMatrix()),
          m_usesGeometry(UsesWaterSurfaceGeometry(surface.water, surface.view)),
          m_geometry(WaterSurfaceGeometry(surface.water, surface.view)),
          m_validSources(std::all_of(inputs.terrains.begin(), inputs.terrains.end(), ValidWaterTerrainSource))
    {
    }

    /// @brief region を焼く。地形ソースが 1 つならそのまま、複数ならタイルごとに重なるソースだけで焼く。
    /// @return 非有限な座標や不正な地形があれば false。
    bool Run(const TerrainHeightRegion& region)
    {
        if (region.Empty()) {
            return true;
        }
        if (!m_validSources || m_inputs.terrains.empty()) {
            return BakeArea(region, {});
        }
        if (m_inputs.terrains.size() == 1u) {
            const std::array source{m_inputs.terrains.data()};
            return BakeArea(region, source);
        }
        SourceList sources;
        sources.reserve(m_inputs.terrains.size());
        for (const auto& source : m_inputs.terrains) {
            sources.push_back(&source);
        }
        return VisitTile(region, sources, 0u);
    }

private:
    using SourceList = std::vector<const WaterTerrainSource*>;
    using SourceSpan = std::span<const WaterTerrainSource* const>;
    static constexpr int TILE_SIZE = 16;
    static constexpr size_t MAX_TILE_DEPTH = std::bit_width(MAX_HORIZON_WATER_TERRAIN_RESOLUTION);

    /// @brief タイルの 4 隅のワールド XZ の範囲。
    struct WorldRect {
        float minX;
        float maxX;
        float minZ;
        float maxZ;
    };

    /// @brief アトラスの格子点 (x, z) の中心をワールド座標へ写す。
    auto WorldAt(int x, int z) const
    {
        return m_world * math::Vector4{
            m_mapping.center.x + ((static_cast<float>(x) + 0.5f) / m_atlas.width - 0.5f) * m_mapping.extent.x, 0.0f,
            m_mapping.center.y + ((static_cast<float>(z) + 0.5f) / m_atlas.height - 0.5f) * m_mapping.extent.y, 1.0f};
    }

    /// @brief 指定した領域を、与えられた地形ソースだけで焼く。
    bool BakeArea(const TerrainHeightRegion& area, SourceSpan sources)
    {
        for (int z = area.minZ; z <= area.maxZ; ++z) {
            for (int x = area.minX; x <= area.maxX; ++x) {
                if (!BakeTexel(x, z, sources)) {
                    return false;
                }
            }
        }
        return true;
    }

    /// @brief テクセル 1 つを焼く。スプライン水面で三角形に含まれない点は書かずに成功とする。
    bool BakeTexel(int x, int z, SourceSpan sources)
    {
        const auto point = WorldAt(x, z);
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
            return false;
        }
        float meanWaterY = point.y;
        WaterSplineSample spline;
        if (m_usesGeometry) {
            if (!m_geometry || !TrySampleWaterSpline(*m_geometry, point.x, point.z, spline)) {
                return true;
            }
            meanWaterY = spline.baseHeight;
        }
        WaterTerrainSample sample;
        if (!m_validSources || !std::isfinite(meanWaterY)) {
            return false;
        }
        for (const auto* source : sources) {
            ConsiderWaterTerrainBottom(*source, {point.x, point.z}, sample);
        }
        SetWaterTerrainDepth(sample, meanWaterY, m_atlas.depthRange, m_settings.foamThreshold, m_settings.foamFade);
        if (m_usesGeometry) {
            LimitDepthBySpline(sample, spline.depth);
        }
        WriteTexel(x, z, sample);
        return true;
    }

    /// @brief Splineの指定水深は仮想の底を持つ。地形の底がさらに浅ければ、そちらを水深情報へ使う。
    void LimitDepthBySpline(WaterTerrainSample& sample, float splineDepth) const
    {
        sample.signedDepth = sample.hasBottom
            ? (std::min)(sample.signedDepth, static_cast<double>(splineDepth))
            : static_cast<double>(splineDepth);
        sample.hasBottom = true;
        sample.dry = sample.signedDepth <= 0.0;
        sample.depth = static_cast<float>((std::clamp)(sample.signedDepth, 0.0, static_cast<double>(m_atlas.depthRange)));
        sample.shoreFoam = sample.dry ? 0.0f : ShoreFoam(sample.signedDepth, m_settings.foamThreshold, m_settings.foamFade);
    }

    /// @brief 岸泡・符号付き水深 (16 ビット)・状態フラグを RGBA に書く。
    void WriteTexel(int x, int z, const WaterTerrainSample& sample)
    {
        const double normalized = (std::clamp)(sample.signedDepth / m_atlas.depthRange, -1.0, 1.0) * 0.5 + 0.5;
        const uint32_t word = static_cast<uint32_t>(std::round(normalized * 65535.0));
        const size_t pixel = (static_cast<size_t>(z) * m_atlas.width + x) * 4u;
        m_atlas.rgba[pixel] = static_cast<uint8_t>(std::round(sample.shoreFoam * 255.0f));
        m_atlas.rgba[pixel + 1] = static_cast<uint8_t>(word >> 8u);
        m_atlas.rgba[pixel + 2] = static_cast<uint8_t>(word & 255u);
        const bool clipped = sample.hasBottom
            && (sample.signedDepth < -static_cast<double>(m_atlas.depthRange) || sample.signedDepth > m_atlas.depthRange);
        m_atlas.rgba[pixel + 3] = static_cast<uint8_t>((sample.hasBottom ? 1u : 0u)
            | (sample.dry ? 2u : 0u) | (clipped ? 4u : 0u));
    }

    /// @brief タイルの 4 隅をワールド XZ へ写し、範囲を求める。
    /// @return 隅のどれかが非有限なら false。
    bool MeasureTile(const TerrainHeightRegion& area, WorldRect& rect) const
    {
        const auto topLeft = WorldAt(area.minX, area.minZ);
        const auto topRight = WorldAt(area.maxX, area.minZ);
        const auto bottomLeft = WorldAt(area.minX, area.maxZ);
        const auto bottomRight = WorldAt(area.maxX, area.maxZ);
        for (const auto& point : {topLeft, topRight, bottomLeft, bottomRight}) {
            if (!std::isfinite(point.x) || !std::isfinite(point.z)) {
                return false;
            }
        }
        // 基準のテクセル写像は、単精度の丸めを含めてもアトラスの各軸で対応するワールド座標に対して単調。
        rect.minX = (std::min)({topLeft.x, topRight.x, bottomLeft.x, bottomRight.x});
        rect.maxX = (std::max)({topLeft.x, topRight.x, bottomLeft.x, bottomRight.x});
        rect.minZ = (std::min)({topLeft.z, topRight.z, bottomLeft.z, bottomRight.z});
        rect.maxZ = (std::max)({topLeft.z, topRight.z, bottomLeft.z, bottomRight.z});
        return true;
    }

    /// @brief parent のうち rect と重なるソースを candidates へ集める。
    /// @return 重なるソースの境界が全て rect を含む (全域が覆われる) ときは true。
    static bool CollectCandidates(const WorldRect& rect, SourceSpan parent, SourceList& candidates)
    {
        bool covered = true;
        for (const auto* source : parent) {
            if (rect.minX <= source->boundsMax.x && rect.maxX >= source->boundsMin.x
                && rect.minZ <= source->boundsMax.z && rect.maxZ >= source->boundsMin.z) {
                candidates.push_back(source);
                covered &= rect.minX >= source->boundsMin.x && rect.maxX <= source->boundsMax.x
                    && rect.minZ >= source->boundsMin.z && rect.maxZ <= source->boundsMax.z;
            }
        }
        return covered;
    }

    /// @brief タイルを再帰的に分割する。ソースが重ならないタイルは飛ばす。
    bool VisitTile(const TerrainHeightRegion& area, SourceSpan parent, size_t depth)
    {
        WorldRect rect{};
        if (!MeasureTile(area, rect)) {
            return BakeArea(area, parent);
        }
        auto& candidates = m_candidatesAtDepth[depth];
        candidates.clear();
        const bool covered = CollectCandidates(rect, parent, candidates);
        const bool splitX = area.maxX - area.minX >= TILE_SIZE;
        const bool splitZ = area.maxZ - area.minZ >= TILE_SIZE;
        if (covered || candidates.size() <= 1u || (!splitX && !splitZ)) {
            return BakeArea(area, candidates);
        }
        const int midX = splitX ? (area.minX + area.maxX) / 2 : area.maxX;
        const int midZ = splitZ ? (area.minZ + area.maxZ) / 2 : area.maxZ;
        return VisitTile({area.minX, area.minZ, midX, midZ}, candidates, depth + 1u)
            && (!splitX || VisitTile({midX + 1, area.minZ, area.maxX, midZ}, candidates, depth + 1u))
            && (!splitZ || VisitTile({area.minX, midZ + 1, midX, area.maxZ}, candidates, depth + 1u))
            && (!(splitX && splitZ) || VisitTile({midX + 1, midZ + 1, area.maxX, area.maxZ}, candidates, depth + 1u));
    }

    const WaterTerrainInfoInputs& m_inputs; ///< 地形入力。
    const WaterTerrainBakeSettings& m_settings; ///< 焼き込み設定。
    const AtlasMapping& m_mapping; ///< アトラスのテクセルとローカル XZ の対応。
    WaterTerrainInfoAtlas& m_atlas; ///< 焼き先のアトラス。
    math::Matrix4 m_world; ///< 水面のワールド行列。
    bool m_usesGeometry; ///< スプライン幾何を水面の高さに使うか。
    const WaterSplineSnapshot* m_geometry; ///< スプラインの幾何。
    bool m_validSources; ///< 全ての地形ソースが有効か。
    std::array<SourceList, MAX_TILE_DEPTH> m_candidatesAtDepth; ///< 深さごとの、重なるソースの作業領域。
};

bool BakeWaterTerrainAtlasRegion(const WaterTerrainInfoInputs& inputs, const AtlasSurface& surface,
    const WaterTerrainBakeSettings& settings, const AtlasMapping& mapping, const TerrainHeightRegion& region,
    WaterTerrainInfoAtlas& atlas)
{
    return AtlasBaker(inputs, surface, settings, mapping, atlas).Run(region);
}

TerrainHeightRegion FullAtlasRegion(const WaterTerrainInfoAtlas& atlas)
{
    return {0, 0, static_cast<int>(atlas.width) - 1, static_cast<int>(atlas.height) - 1};
}

uint64_t SourceLayout(const WaterTerrainSource& source)
{
    uint64_t layout = HASH_BASIS;
    Mix(layout, source.lifetime);
    MixTerrainLayout(layout, *source.terrain);
    MixTransform(layout, source.transform);
    MixFloat(layout, source.boundsMin.x);
    MixFloat(layout, source.boundsMin.z);
    MixFloat(layout, source.boundsMax.x);
    MixFloat(layout, source.boundsMax.z);
    return layout;
}

/// @note 変更した頂点は隣接セルの高さ三角形と補間法線に影響する。
bool TryAtlasEditRegion(const WaterTerrainSource& source, const Transform& waterTransform, const AtlasMapping& mapping,
    const WaterTerrainInfoAtlas& atlas, TerrainHeightRegion& out)
{
    const auto& terrain = *source.terrain;
    const auto& edit = terrain.heightPreview.region;
    const int minX = (std::max)(0, edit.minX - 2), minZ = (std::max)(0, edit.minZ - 2);
    const int maxX = (std::min)(terrain.columns - 1, edit.maxX + 2);
    const int maxZ = (std::min)(terrain.rows - 1, edit.maxZ + 2);
    const auto& pose = source.transform;
    const auto terrainInverse = pose.worldRotation.Inverse();
    const auto terrainRight = terrainInverse * math::Vector3{1.0f, 0.0f, 0.0f};
    const auto terrainForward = terrainInverse * math::Vector3{0.0f, 0.0f, 1.0f};
    const double terrainDeterminant = static_cast<double>(terrainRight.x) * terrainForward.z
        - static_cast<double>(terrainForward.x) * terrainRight.z;
    if (!std::isfinite(terrainDeterminant) || terrainDeterminant == 0.0) {
        return false;
    }
    const auto waterWorld = waterTransform.GetWorldMatrix();
    const double a = waterWorld.m[0][0], b = waterWorld.m[0][2];
    const double c = waterWorld.m[2][0], d = waterWorld.m[2][2];
    const double determinant = a * d - b * c;
    if (!std::isfinite(determinant) || determinant == 0.0) {
        return false;
    }
    const auto coordinateScale = (std::max)({std::abs(source.boundsMin.x), std::abs(source.boundsMin.z),
        std::abs(source.boundsMax.x), std::abs(source.boundsMax.z), std::abs(waterTransform.worldPosition.x),
        std::abs(waterTransform.worldPosition.z), 1.0f});
    const double worldMargin = coordinateScale * 32.0 * std::numeric_limits<float>::epsilon();
    const double texelWorldX = std::abs(static_cast<double>(mapping.extent.x) * waterTransform.worldScale.x) / atlas.width;
    const double texelWorldZ = std::abs(static_cast<double>(mapping.extent.y) * waterTransform.worldScale.z) / atlas.height;
    if (worldMargin >= (std::min)(texelWorldX, texelWorldZ)) {
        return false;
    }
    double lowX = std::numeric_limits<double>::infinity(), lowZ = lowX;
    double highX = -lowX, highZ = -lowX;
    for (const int x : {minX, maxX}) for (const int z : {minZ, maxZ}) {
        // 高さ場の鉛直照会が入力セルを特定するために使う XZ 写像と同じ写像を逆変換する。
        const double terrainX = static_cast<double>(x) * terrain.cellSize * pose.worldScale.x;
        const double terrainZ = static_cast<double>(z) * terrain.cellSize * pose.worldScale.z;
        const double worldX = (terrainX * terrainForward.z - terrainForward.x * terrainZ) / terrainDeterminant + pose.worldPosition.x;
        const double worldZ = (terrainRight.x * terrainZ - terrainX * terrainRight.z) / terrainDeterminant + pose.worldPosition.z;
        const double dx = worldX - waterWorld.m[0][3];
        const double dz = worldZ - waterWorld.m[2][3];
        const double localX = (dx * d - b * dz) / determinant;
        const double localZ = (a * dz - dx * c) / determinant;
        const double u = (localX - mapping.center.x) / mapping.extent.x;
        const double v = (localZ - mapping.center.y) / mapping.extent.y;
        if (!std::isfinite(u) || !std::isfinite(v)) {
            return false;
        }
        lowX = (std::min)(lowX, (u + 0.5) * atlas.width);
        highX = (std::max)(highX, (u + 0.5) * atlas.width);
        lowZ = (std::min)(lowZ, (v + 0.5) * atlas.height);
        highZ = (std::max)(highZ, (v + 0.5) * atlas.height);
    }
    // テクセルを 1 個余分に含め、ワールド座標への順変換と逆変換の丸め差を吸収する。
    const auto low = [](double value, uint32_t limit) {
        return static_cast<int>((std::clamp)(std::floor(value) - 1.0, 0.0, static_cast<double>(limit)));
    };
    const auto high = [](double value, uint32_t limit) {
        return static_cast<int>((std::clamp)(std::ceil(value) + 1.0, -1.0, static_cast<double>(limit - 1u)));
    };
    out.Include({low(lowX, atlas.width), low(lowZ, atlas.height),
        high(highX, atlas.width), high(highZ, atlas.height)});
    return true;
}
}

bool TryComputeWaterTerrainInfoSignature(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings, uint64_t& out,
    WaterSurfaceReadView view)
{
    return TryWaterTerrainSignature(inputs.signature, water, transform, settings, out, view);
}

bool TryBakeWaterTerrainInfo(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings, WaterTerrainInfoAtlas& out,
    WaterSurfaceReadView view)
{
    WaterTerrainInfoAtlas atlas;
    AtlasMapping mapping;
    const AtlasSurface surface{water, transform, view};
    if (!PrepareWaterTerrainAtlas(inputs, surface, settings, atlas, mapping)) {
        return false;
    }
    atlas.rgba.resize(static_cast<size_t>(atlas.width) * atlas.height * 4u);
    if (!BakeWaterTerrainAtlasRegion(inputs, surface, settings, mapping, FullAtlasRegion(atlas), atlas)) {
        return false;
    }
    out = std::move(atlas);
    return true;
}

bool WaterTerrainInfoAtlasCache::TryBake(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings, WaterTerrainInfoAtlas& out,
    WaterSurfaceReadView view)
{
    std::shared_ptr<const WaterTerrainInfoAtlas> snapshot;
    if (!TryBakeSnapshot(inputs, water, transform, settings, snapshot, view)) {
        return false;
    }
    out = *snapshot;
    return true;
}

bool WaterTerrainInfoAtlasCache::TryBakeSnapshot(const WaterTerrainInfoInputs& inputs, const WaterComponent& water,
    const Transform& transform, const WaterTerrainBakeSettings& settings,
    std::shared_ptr<const WaterTerrainInfoAtlas>& out, WaterSurfaceReadView view)
{
    WaterTerrainInfoAtlas atlas;
    AtlasMapping mapping;
    const AtlasSurface surface{water, transform, view};
    if (!PrepareWaterTerrainAtlas(inputs, surface, settings, atlas, mapping)) {
        return false;
    }
    uint64_t layout = 0;
    if (!TryWaterTerrainSignature(HASH_BASIS, water, transform, settings, layout, view)) {
        return false;
    }
    for (const float coordinate : {mapping.center.x, mapping.center.y, mapping.extent.x, mapping.extent.y}) {
        MixFloat(layout, coordinate);
    }

    std::vector<SourceVersion> sources;
    sources.reserve(inputs.terrains.size());
    bool local = m_atlas && m_layout == layout && m_sources.size() == inputs.terrains.size()
        && SupportsLocalAtlasProjection(transform);
    TerrainHeightRegion changed;
    for (size_t i = 0; i < inputs.terrains.size(); ++i) {
        const auto& source = inputs.terrains[i];
        if (!source.terrain || !math::IsFinite(source.boundsMin) || !math::IsFinite(source.boundsMax)) {
            return false;
        }
        const auto& terrain = *source.terrain;
        const auto& current = sources.emplace_back(SourceVersion{
            SourceLayout(source), ContentSignature(terrain), terrain.surfaceRevision});
        if (!local) {
            continue;
        }
        const auto& previous = m_sources[i];
        if (source.lifetime == 0 || current.layout != previous.layout) {
            local = false;
        } else if (current.signature != previous.signature) {
            local = SupportsLocalAtlasProjection(source.transform) && IsContiguousHeightPreview(terrain, previous.revision)
                && TryAtlasEditRegion(source, transform, mapping, atlas, changed);
        }
    }
    if (local) {
        atlas.rgba = m_atlas->rgba;
    } else {
        atlas.rgba.resize(static_cast<size_t>(atlas.width) * atlas.height * 4u);
        changed = FullAtlasRegion(atlas);
    }
    if (!BakeWaterTerrainAtlasRegion(inputs, surface, settings, mapping, changed, atlas)) {
        return false;
    }
    auto snapshot = std::make_shared<const WaterTerrainInfoAtlas>(std::move(atlas));
    m_layout = layout;
    m_sources = std::move(sources);
    m_atlas = snapshot;
    out = std::move(snapshot);
    return true;
}

bool TryDecodeWaterTerrainDepth(uint8_t highByte, uint8_t lowByte, float depthRange, float& out)
{
    if (!std::isfinite(depthRange) || depthRange <= 0.0f) {
        return false;
    }
    const uint32_t word = (static_cast<uint32_t>(highByte) << 8u) | lowByte;
    const double depth = (static_cast<double>(word) / 65535.0 * 2.0 - 1.0) * depthRange;
    const float result = static_cast<float>(depth);
    if (!std::isfinite(result)) {
        return false;
    }
    out = result;
    return true;
}
}
