/// @file    RenderSceneShadowBounds.cpp
/// @brief   描画対象のワールド境界を影の投影範囲にまとめる。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "Lighting/RenderShadowPreparation.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Scene/Scene.hpp>
#include "RenderObjectBounds.hpp"
#include "RenderObjectQueries.hpp"
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#if (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(__SSE2__)
#include <emmintrin.h>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
#endif

namespace fbzz::scene {
namespace {

using SceneShadowBounds = renderer::ShadowBounds;

void AccumulateBounds(SceneShadowBounds& aggregate, const renderer::WorldBounds& bounds)
{
    if (bounds.radius <= 0.0f) {
        return;
    }
    if (!aggregate.valid) {
        aggregate.center = bounds.center;
        aggregate.radius = bounds.radius;
        aggregate.valid = true;
        return;
    }

    const math::Vector3 delta = bounds.center - aggregate.center;
    const float distance = delta.Length();
    if (distance + bounds.radius <= aggregate.radius) {
        return;
    }
    if (distance + aggregate.radius <= bounds.radius) {
        aggregate.center = bounds.center;
        aggregate.radius = bounds.radius;
        return;
    }

    const float newRadius = (aggregate.radius + distance + bounds.radius) * 0.5f;
    if (distance > 0.0001f) {
        aggregate.center = aggregate.center + delta * ((newRadius - aggregate.radius) / distance);
    }
    aggregate.radius = newRadius;
}

/// @pre 高さデータに少なくとも 1 要素があること。
/// @note 高さの直接書き換えも影の範囲に反映するため、現在の配列を走査する。
/// @see https://www.intel.com/content/dam/develop/external/us/en/documents/18072-347603.pdf Intel® SSE プログラミング資料のパック単精度浮動小数点の最小・最大演算。
std::pair<float, float> TerrainHeightExtents(const std::vector<float>& heights)
{
#if (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(__SSE2__)
    if (heights.size() >= 4) {
        auto minima = _mm_set1_ps(heights.front());
        auto maxima = minima;
        auto minima1 = minima, minima2 = minima, minima3 = minima;
        auto maxima1 = maxima, maxima2 = maxima, maxima3 = maxima;
        auto unordered = _mm_setzero_ps();
        size_t index = 0;
        // 各極値の依存チェーンを分け、SIMD 命令の待ち時間を重ねる。
        for (; index + 16 <= heights.size(); index += 16) {
            const auto* block = heights.data() + index;
            const auto values0 = _mm_loadu_ps(block);
            const auto values1 = _mm_loadu_ps(block + 4);
            const auto values2 = _mm_loadu_ps(block + 8);
            const auto values3 = _mm_loadu_ps(block + 12);
            minima = _mm_min_ps(minima, values0);
            minima1 = _mm_min_ps(minima1, values1);
            minima2 = _mm_min_ps(minima2, values2);
            minima3 = _mm_min_ps(minima3, values3);
            maxima = _mm_max_ps(maxima, values0);
            maxima1 = _mm_max_ps(maxima1, values1);
            maxima2 = _mm_max_ps(maxima2, values2);
            maxima3 = _mm_max_ps(maxima3, values3);
            const auto unordered01 = _mm_cmpunord_ps(values0, values1);
            const auto unordered23 = _mm_cmpunord_ps(values2, values3);
            unordered = _mm_or_ps(unordered, _mm_or_ps(unordered01, unordered23));
        }
        minima = _mm_min_ps(_mm_min_ps(minima, minima1), _mm_min_ps(minima2, minima3));
        maxima = _mm_max_ps(_mm_max_ps(maxima, maxima1), _mm_max_ps(maxima2, maxima3));
        for (; index + 4 <= heights.size(); index += 4) {
            const auto values = _mm_loadu_ps(heights.data() + index);
            minima = _mm_min_ps(minima, values);
            maxima = _mm_max_ps(maxima, values);
            unordered = _mm_or_ps(unordered, _mm_cmpunord_ps(values, values));
        }
        if (_mm_movemask_ps(unordered) == 0) {
            std::array<float, 4> low, high;
            _mm_storeu_ps(low.data(), minima);
            _mm_storeu_ps(high.data(), maxima);
            float minimum = *std::min_element(low.begin(), low.end());
            float maximum = *std::max_element(high.begin(), high.end());
            for (; index < heights.size() && !std::isnan(heights[index]); ++index) {
                minimum = (std::min)(minimum, heights[index]);
                maximum = (std::max)(maximum, heights[index]);
            }
            if (index == heights.size()) {
                return {minimum, maximum};
            }
        }
    }
#endif
    const auto [minimum, maximum] = std::minmax_element(heights.begin(), heights.end());
    return {*minimum, *maximum};
}

bool ComputeTerrainWorldBounds(const Transform& transform, const TerrainComponent& terrain, renderer::WorldBounds& outBounds)
{
    if (!terrain.enabled || terrain.heightData.empty() || terrain.columns < 2 || terrain.rows < 2) {
        return false;
    }

    const auto [minimum, maximum] = TerrainHeightExtents(terrain.heightData);
    const float minY = minimum * terrain.maxHeight;
    const float maxY = maximum * terrain.maxHeight;
    const math::Vector3 localCenter = {
        static_cast<float>(terrain.columns - 1) * terrain.cellSize * 0.5f,
        (minY + maxY) * 0.5f,
        static_cast<float>(terrain.rows - 1) * terrain.cellSize * 0.5f
    };
    const math::Vector3 localExtents = {
        static_cast<float>(terrain.columns - 1) * terrain.cellSize * 0.5f,
        (maxY - minY) * 0.5f,
        static_cast<float>(terrain.rows - 1) * terrain.cellSize * 0.5f
    };

    const math::Vector4 worldCenter = transform.GetWorldMatrix()
        * math::Vector4{ localCenter.x, localCenter.y, localCenter.z, 1.0f };
    const float maxScale = (std::max)(
        (std::max)(std::abs(transform.worldScale.x), std::abs(transform.worldScale.y)),
        std::abs(transform.worldScale.z));

    outBounds.center = { worldCenter.x, worldCenter.y, worldCenter.z };
    outBounds.radius = localExtents.Length() * (std::max)(maxScale, 0.0001f);
    return outBounds.radius > 0.0f;
}


const renderer::Mesh* FindStaticShadowMesh(const MeshRenderer* meshRenderer)
{
    if (!meshRenderer || !meshRenderer->enabled || !meshRenderer->mesh
        || meshRenderer->mesh->isSkinned || !(meshRenderer->mesh->boundsRadius > 0.0f)) {
        return nullptr;
    }
    return meshRenderer->mesh;
}

struct DynamicShadowBounds {
    renderer::WorldBounds skin{}; ///< 現在のスキン姿勢が作るワールド境界球。
    renderer::WorldBounds terrain{}; ///< 現在の高さデータが作る地形のワールド境界球。
    uint64_t terrainRevision = 0; ///< 地形が境界を持つ場合の地形表面の変更番号。
    bool hasTerrain = false; ///< 地形の境界が有効で、地形表面の変更番号を合成するか。
};

DynamicShadowBounds ReadDynamicShadowBounds(GameObject& object)
{
    DynamicShadowBounds result;
    if (auto* skin = object.GetComponent<SkinnedMeshRenderer>(); skin && skin->enabled && skin->model) {
        renderer::WorldBounds bounds{};
        if (ComputeSkinnedWorldBounds(object, *skin, bounds)) {
            result.skin = bounds;
        }
    }
    if (auto* terrain = object.GetComponent<TerrainComponent>()) {
        result.hasTerrain = ComputeTerrainWorldBounds(object.transform, *terrain, result.terrain);
        result.terrainRevision = terrain->surfaceRevision;
    }
    return result;
}

void AccumulateDynamicShadowSpheres(SceneShadowBounds& aggregate, const DynamicShadowBounds& bounds)
{
    AccumulateBounds(aggregate, bounds.skin);
    if (bounds.hasTerrain) {
        AccumulateBounds(aggregate, bounds.terrain);
    }
}

void AppendTerrainShadowRevision(uint64_t& revision, EntityID id, const DynamicShadowBounds& bounds)
{
    if (!bounds.hasTerrain) {
        return;
    }
    constexpr uint64_t TERRAIN_REVISION_PRIME = ::fbzz::util::FNV1A_64_PRIME;
    revision = revision * TERRAIN_REVISION_PRIME + id.index;
    revision = revision * TERRAIN_REVISION_PRIME + bounds.terrainRevision;
}

bool SameBounds(const renderer::WorldBounds& previous, const renderer::WorldBounds& current)
{
    return std::memcmp(&previous.center, &current.center, sizeof(current.center)) == 0
        && std::memcmp(&previous.radius, &current.radius, sizeof(current.radius)) == 0;
}

bool HaveSameDynamicShadowSpheres(const DynamicShadowBounds& previous, const DynamicShadowBounds& current)
{
    return SameBounds(previous.skin, current.skin)
        && previous.hasTerrain == current.hasTerrain
        && (!current.hasTerrain || SameBounds(previous.terrain, current.terrain));
}

/// @brief 影を落とす候補の顔ぶれを決める入力の変更番号。どれかが変わったら候補を集め直す。
struct ShadowBoundsRevision {
    uint64_t hierarchy; ///< 所有順と親子関係の変更番号。
    uint64_t sceneInputs; ///< レイヤー・表示状態の変更番号。
    uint64_t meshMembership; ///< MeshRenderer の所属集合の変更番号。
    uint64_t skinMembership; ///< SkinnedMeshRenderer の所属集合の変更番号。
    uint64_t terrainMembership; ///< TerrainComponent の所属集合の変更番号。
    unsigned int mathMode = 0; ///< 境界計算時の丸めや非正規化数の扱い。

    bool operator==(const ShadowBoundsRevision&) const = default;
};

/// @brief 候補の顔ぶれを変えずに、静的メッシュの境界だけを変える入力の変更番号。
/// @note 車のように動く物や、煙のように毎フレーム形を作り直す物があると、ほぼ毎フレーム変わる。
struct StaticMeshRevision {
    uint64_t poses = 0; ///< 境界に使った個体の、ワールド姿勢の変更番号。
    uint64_t bindings = 0; ///< 境界に使ったレンダラーの、メッシュの参照と有効状態の変更番号。
    uint64_t meshBounds = 0; ///< 境界に使ったメッシュの、ローカル球と頂点形式の変更番号。

    bool operator==(const StaticMeshRevision&) const = default;
};

/// @brief 静的メッシュ 1 つの、境界を作った入力と結果。
struct StaticShadowBounds {
    static constexpr size_t POSE_INPUT_COUNT = 10; ///< ワールド TRS の浮動小数点成分の数。
    static constexpr size_t INPUT_COUNT = POSE_INPUT_COUNT + 4; ///< ワールド TRS とローカル境界球の浮動小数点成分の合計。

    const renderer::Mesh* source = nullptr; ///< 境界を作ったメッシュ。同じ物かを比べるだけで、中身は読まない。境界を作れるメッシュが無ければ null。
    std::array<float, INPUT_COUNT> inputs{}; ///< 境界を作ったワールド姿勢とローカル境界球の成分。先頭が姿勢。
    renderer::WorldBounds sphere{}; ///< 入力が変わるまで使い回すワールド境界球。source が null なら半径 0。
    bool reusable = false; ///< sphere を同じ入力で使い回せるか。
};

struct ShadowBoundsEntry {
    EntityID id; ///< 境界を持つ個体の世代付き ID。
    bool hasRenderer = false; ///< MeshRenderer を持ち、割り当て・ローカル球・姿勢の変更を追うか。
    StaticShadowBounds mesh; ///< 静的メッシュの境界。
    DynamicShadowBounds dynamic; ///< スキン付きメッシュと地形の前回の境界。
};

struct DynamicShadowBoundsCheckpoint {
    size_t entryIndex; ///< 動的な境界を持つ entries 内の添字。
    SceneShadowBounds before; ///< この個体の合成前の球。地形の変更世代はここに保持しない。
    SceneShadowBounds after; ///< この個体の合成後の球。地形の変更世代はここに保持しない。
};

struct ShadowBoundsCache {
    uint64_t sceneGeneration = 0; ///< 境界を取得した Scene の寿命世代。
    fbzz::LayerMask cullingMask = 0; ///< 候補の採用に使ったレイヤーマスク。
    std::optional<ShadowBoundsRevision> revision; ///< 最後に候補を走査したときの変更番号。
    StaticMeshRevision meshInputs; ///< 最後に静的メッシュの入力を確かめたときの変更番号。
    std::vector<ShadowBoundsEntry> entries; ///< 所有順に並べた境界。キャッシュ外の文脈を参照しない。
    std::vector<DynamicShadowBoundsCheckpoint> dynamicEntries; ///< 動的な個体ごとに保持する、Scene 順合成の途中結果。
    SceneShadowBounds aggregate; ///< 現在保持している境界を所有順に合成した結果。
};

ShadowBoundsCache& CacheFor(const Scene& scene, fbzz::LayerMask cullingMask)
{
    // Scene View と Game View のレイヤーが違っても、互いのキャッシュを上書きしない。
    constexpr size_t CACHE_SIZE = 4;
    thread_local std::array<ShadowBoundsCache, CACHE_SIZE> caches;
    thread_local size_t next = 0;

    const uint64_t generation = scene.GetRenderSceneGeneration();
    for (auto& cache : caches) {
        if (cache.sceneGeneration == generation && cache.cullingMask == cullingMask) {
            return cache;
        }
    }
    auto& cache = caches[next];
    next = (next + 1) % caches.size();
    cache.sceneGeneration = generation;
    cache.cullingMask = cullingMask;
    cache.revision.reset();
    cache.entries.clear();
    return cache;
}

/// @brief 静的メッシュの境界に使う入力を、ワールド姿勢・ローカル球の順に並べる。
std::array<float, StaticShadowBounds::INPUT_COUNT> ReadStaticInputs(const Transform& transform, const renderer::Mesh& mesh)
{
    const auto& position = transform.worldPosition;
    const auto& rotation = transform.worldRotation;
    const auto& scale = transform.worldScale;
    const auto& center = mesh.boundsCenter;
    return {position.x, position.y, position.z, rotation.x, rotation.y, rotation.z, rotation.w,
        scale.x, scale.y, scale.z, center.x, center.y, center.z, mesh.boundsRadius};
}

/// @brief 今の割り当てと姿勢から、静的メッシュの境界を作る。以後の変更を知らせるように印も付ける。
/// @param[in] previous 同じ個体の前回の境界。入力が同じなら、その球を使い回す。
/// @return 無効・未割り当てなど、境界を作れるメッシュが無ければ source が null。
StaticShadowBounds MeasureStaticBounds(GameObject& object, MeshRenderer& component, const StaticShadowBounds& previous)
{
    // 無効や未割り当てから描画可能になる変更も、次の呼び出しで見つける。
    component.ObserveShadowBounds();
    if (component.mesh) {
        component.mesh->ObserveShadowBounds();
    }
    StaticShadowBounds bounds;
    bounds.source = FindStaticShadowMesh(&component);
    if (!bounds.source) {
        return bounds;
    }

    auto& transform = object.transform;
    transform.ObserveShadowBounds(object);
    bounds.inputs = ReadStaticInputs(transform, *bounds.source);

    // 不正な回転は次の呼び出しでも数学契約の診断を実行する。
    constexpr float MIN_REUSABLE_ROTATION_COMPONENT = 0.01f;
    const auto& rotation = transform.worldRotation;
    bounds.reusable = std::isfinite(rotation.x) && std::isfinite(rotation.y)
        && std::isfinite(rotation.z) && std::isfinite(rotation.w)
        && std::max({std::abs(rotation.x), std::abs(rotation.y),
            std::abs(rotation.z), std::abs(rotation.w)}) >= MIN_REUSABLE_ROTATION_COMPONENT;

    const bool sameInputs = previous.reusable
        && std::memcmp(previous.inputs.data(), bounds.inputs.data(), sizeof(bounds.inputs)) == 0;
    bounds.sphere = sameInputs ? previous.sphere : ComputeWorldBounds(transform, *bounds.source);
    return bounds;
}

SceneShadowBounds RebuildShadowBounds(Scene& scene, ShadowBoundsCache& cache, const ShadowBoundsRevision& revision)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ComputeShadowBounds");
    const auto candidates = scene.AcquireRendererCandidates(Scene::RendererEntitySet::GEOMETRY_AND_TERRAIN);
    size_t written = 0;
    uint64_t terrainRevision = 0;
    cache.dynamicEntries.clear();
    cache.aggregate = {};
    if (!cache.revision || cache.revision->mathMode != revision.mathMode) {
        cache.entries.clear();
    }
    cache.revision = revision;

    for (EntityID id : *candidates) {
        auto* object = scene.GetGameObject(id);
        if (!object || !ShouldRenderGameObject(*object, cache.cullingMask)) {
            continue;
        }

        ShadowBoundsEntry entry{id};
        const bool hasPrevious = written < cache.entries.size();
        if (auto* component = object->GetComponent<MeshRenderer>()) {
            // 同じ順の候補が残っていれば、別の個体が変わってもこのワールド球を再計算しない。
            const bool samePlace = hasPrevious && cache.entries[written].id == id;
            entry.hasRenderer = true;
            entry.mesh = MeasureStaticBounds(*object, *component, samePlace ? cache.entries[written].mesh : StaticShadowBounds{});
            if (entry.mesh.source && !entry.mesh.reusable) {
                cache.revision.reset();
            }
        }

        const bool hasDynamic = object->GetComponent<SkinnedMeshRenderer>() || object->GetComponent<TerrainComponent>();
        if (hasDynamic) {
            entry.dynamic = ReadDynamicShadowBounds(*object);
            const auto before = cache.aggregate;
            AccumulateBounds(cache.aggregate, entry.mesh.sphere);
            AccumulateDynamicShadowSpheres(cache.aggregate, entry.dynamic);
            AppendTerrainShadowRevision(terrainRevision, id, entry.dynamic);
            cache.dynamicEntries.push_back({written, before, cache.aggregate});
        } else {
            // 未割り当てや大きさ 0 のメッシュも残す。後で割り当てや姿勢だけが変わって境界を持つことがある。
            if (!entry.hasRenderer) {
                continue;
            }
            AccumulateBounds(cache.aggregate, entry.mesh.sphere);
        }

        // 前回の並びへ上書きし、足りない分だけ増やす。候補の数まで先に広げると、使わない要素まで初期化することになる。
        if (hasPrevious) {
            cache.entries[written] = entry;
        } else {
            cache.entries.push_back(entry);
        }
        ++written;
    }
    cache.entries.resize(written);
    cache.aggregate.terrainRevision = terrainRevision;
    return cache.aggregate;
}

/// @brief 前に境界を作ったときから、メッシュの割り当て・ローカル球・ワールド姿勢のどれも変わっていないか。
/// @note 候補の数だけ毎フレーム呼ぶので、成分は途中で分岐せずにまとめて比べる。
bool HasSameStaticInputs(const GameObject& object, const renderer::Mesh* mesh, const StaticShadowBounds& bounds)
{
    if (mesh != bounds.source) {
        return false;
    }
    if (!mesh) {
        return true;
    }

    const auto current = ReadStaticInputs(object.transform, *mesh);
    uint32_t difference = 0;
    for (size_t index = 0; index < current.size(); ++index) {
        difference |= std::bit_cast<uint32_t>(current[index]) ^ std::bit_cast<uint32_t>(bounds.inputs[index]);
    }
    return difference == 0;
}

/// @brief 割り当て・ローカル球・姿勢のどれかが変わった静的メッシュだけ、ワールド境界を計算し直す。
/// @param[in,out] cache 候補の採用が変わっていないキャッシュ。合成結果はまだ更新しない。
/// @return 計算し直した個体があるか。
bool RefreshChangedMeshBounds(Scene& scene, ShadowBoundsCache& cache)
{
    bool changed = false;
    for (auto& entry : cache.entries) {
        if (!entry.hasRenderer) {
            continue;
        }
        auto& object = *scene.GetGameObject(entry.id);
        auto& component = *object.GetComponent<MeshRenderer>();
        if (HasSameStaticInputs(object, FindStaticShadowMesh(&component), entry.mesh)) {
            continue;
        }

        entry.mesh = MeasureStaticBounds(object, component, entry.mesh);
        if (entry.mesh.source && !entry.mesh.reusable) {
            cache.revision.reset();
        }
        changed = true;
    }
    return changed;
}

/// @param[in] meshesChanged 前の合成の後で、静的メッシュの境界を計算し直したか。
SceneShadowBounds RefreshDynamicShadowBounds(Scene& scene, ShadowBoundsCache& cache, bool meshesChanged)
{
    size_t firstChange = cache.dynamicEntries.size();
    size_t lastChange = 0;
    uint64_t terrainRevision = 0;
    for (size_t checkpointIndex = 0; checkpointIndex < cache.dynamicEntries.size(); ++checkpointIndex) {
        const auto& checkpoint = cache.dynamicEntries[checkpointIndex];
        auto& entry = cache.entries[checkpoint.entryIndex];
        const auto current = ReadDynamicShadowBounds(*scene.GetGameObject(entry.id));
        // 地形表面が変わっても球が同じなら、球の再合成を避けたまま地形の世代だけを公開できる。
        AppendTerrainShadowRevision(terrainRevision, entry.id, current);
        if (!HaveSameDynamicShadowSpheres(entry.dynamic, current)) {
            entry.dynamic = current;
            firstChange = (std::min)(firstChange, checkpointIndex);
            lastChange = checkpointIndex;
        }
    }
    if (firstChange == cache.dynamicEntries.size() && !meshesChanged) {
        cache.aggregate.terrainRevision = terrainRevision;
        return cache.aggregate;
    }

    // 球の合成は順序に依存する。最初に変わった個体の直前の合成結果から、同じ順序で再計算する。
    FBZZ_PROFILE_SCOPE("RenderSystem::ComputeShadowBounds");
    SceneShadowBounds aggregate;
    size_t nextEntry = 0;
    if (meshesChanged) {
        // どの静的メッシュが変わったかは記録していない。先頭から合成し、前回の途中結果へは合流させない。
        firstChange = 0;
        lastChange = cache.dynamicEntries.size();
    } else {
        aggregate = cache.dynamicEntries[firstChange].before;
        nextEntry = cache.dynamicEntries[firstChange].entryIndex;
    }
    for (size_t checkpointIndex = firstChange; checkpointIndex < cache.dynamicEntries.size(); ++checkpointIndex) {
        auto& checkpoint = cache.dynamicEntries[checkpointIndex];
        for (; nextEntry < checkpoint.entryIndex; ++nextEntry) {
            AccumulateBounds(aggregate, cache.entries[nextEntry].mesh.sphere);
        }

        checkpoint.before = aggregate;
        const auto& entry = cache.entries[nextEntry++];
        AccumulateBounds(aggregate, entry.mesh.sphere);
        AccumulateDynamicShadowSpheres(aggregate, entry.dynamic);

        // 最後の変更を通過し、以前と同じ値に合流したら、以降の演算も前回と同じ結果になる。
        const auto& previous = checkpoint.after;
        const bool matchesPrevious = aggregate.valid == previous.valid
            && SameBounds(renderer::WorldBounds{aggregate.center, aggregate.radius},
                renderer::WorldBounds{previous.center, previous.radius});
        if (checkpointIndex >= lastChange && nextEntry < cache.entries.size() && matchesPrevious) {
            FBZZ_PROFILE_MARKER("RenderSystem::ReuseShadowBoundsTail");
            cache.aggregate.terrainRevision = terrainRevision;
            return cache.aggregate;
        }
        checkpoint.after = aggregate;
    }
    for (; nextEntry < cache.entries.size(); ++nextEntry) {
        AccumulateBounds(aggregate, cache.entries[nextEntry].mesh.sphere);
    }
    aggregate.terrainRevision = terrainRevision;
    cache.aggregate = aggregate;
    return cache.aggregate;
}

SceneShadowBounds ComputeUncachedBounds(Scene& scene, fbzz::LayerMask cullingMask,
    std::span<const EntityID> candidates)
{
    SceneShadowBounds result{};
    for (EntityID id : candidates) {
        auto* source = scene.GetGameObject(id);
        if (!source) {
            continue;
        }
        auto& go = *source;
        if (!ShouldRenderGameObject(go, cullingMask)) {
            continue;
        }

        if (const auto* mesh = FindStaticShadowMesh(go.GetComponent<MeshRenderer>())) {
            AccumulateBounds(result, ComputeWorldBounds(go.transform, *mesh));
        }
        const auto dynamicBounds = ReadDynamicShadowBounds(go);
        AccumulateDynamicShadowSpheres(result, dynamicBounds);
        AppendTerrainShadowRevision(result.terrainRevision, id, dynamicBounds);
    }
    return result;
}

}

renderer::ShadowBounds shadow_preparation_detail::ComputeSceneBounds(Scene& scene, fbzz::LayerMask cullingMask)
{
    const auto candidates = scene.AcquireRendererCandidates(Scene::RendererEntitySet::GEOMETRY_AND_TERRAIN);
    return ComputeUncachedBounds(scene, cullingMask, *candidates);
}

renderer::ShadowBounds shadow_preparation_detail::ResolveSceneBounds(
    Scene& scene, fbzz::LayerMask cullingMask)
{
    if (cullingMask == fbzz::Layer::Nothing) {
        return {};
    }
    const auto& meshes = detail::ComponentStorageAccess<MeshRenderer>::Get(scene);
    const auto& skins = detail::ComponentStorageAccess<SkinnedMeshRenderer>::Get(scene);
    const auto& terrains = detail::ComponentStorageAccess<TerrainComponent>::Get(scene);
    if (meshes.Count() == 0 && skins.Count() == 0 && terrains.Count() == 0) {
        return {};
    }

    // 数学契約の診断から再入しても、処理中のキャッシュを差し替えない。
    thread_local bool resolving = false;
    if (resolving) {
        FBZZ_PROFILE_SCOPE("RenderSystem::ComputeShadowBounds");
        return ComputeSceneBounds(scene, cullingMask);
    }
    struct ActiveQuery {
        bool& m_resolving; ///< このスレッドが影の境界を処理中か。
        ~ActiveQuery() { m_resolving = false; }
    } activeQuery{resolving};
    resolving = true;

    // 構造と描画入力の変更番号を先に確認し、無変更時は描画候補を取得しない。
    ShadowBoundsRevision revision{
        scene.GetHierarchyRevision(),
        scene.RenderState().GetStaticShadowRevision(),
        meshes.GetStructureRevision(),
        skins.GetStructureRevision(),
        terrains.GetStructureRevision()
    };
#if (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(__SSE2__)
    revision.mathMode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
#endif
    // 変更番号は中身より先に読む。確かめた後の変更は、次の呼び出しで見つかる。
    const StaticMeshRevision meshInputs{
        scene.RenderState().GetShadowPoseRevision(),
        MeshRenderer::ShadowBindingRevision(),
        renderer::Mesh::ShadowBoundsRevision()
    };
    auto& cache = CacheFor(scene, cullingMask);
    const bool meshInputsChanged = std::exchange(cache.meshInputs, meshInputs) != meshInputs;
    if (cache.revision != revision) {
        return RebuildShadowBounds(scene, cache, revision);
    }

    // 動く物や、毎フレーム形を作り直す物が 1 つあっても、候補の集合は変わらない。変わった物の境界だけを計算し直して合成する。
    const bool meshesChanged = meshInputsChanged && RefreshChangedMeshBounds(scene, cache);
    return RefreshDynamicShadowBounds(scene, cache, meshesChanged);
}

}
