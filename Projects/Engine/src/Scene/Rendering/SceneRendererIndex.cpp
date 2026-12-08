/// @file    SceneRendererIndex.cpp
/// @brief   描画候補の登録と所有順を照合し、候補集合を再利用する。
/// @author  Hasegawa Jin
/// @date    2026-11-22
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <vector>

namespace fbzz::scene {
namespace {

std::atomic<uint64_t> shadowBindingRevision{0};

enum class RendererWorksetMode { LEGACY, REVISION, VALIDATE };

const char* RendererWorksetModeName(RendererWorksetMode mode)
{
    switch (mode) {
    case RendererWorksetMode::LEGACY:
        return "legacy";
    case RendererWorksetMode::REVISION:
        return "revision";
    case RendererWorksetMode::VALIDATE:
        return "validate";
    }
    return "legacy";
}

RendererWorksetMode RendererWorksetModeForProcess()
{
    static const RendererWorksetMode mode = [] {
        const char* value = std::getenv("FBZZ_RENDERER_WORKSET_MODE");
        const std::string_view requested = value ? value : "";
        RendererWorksetMode selected = RendererWorksetMode::LEGACY;
        if (requested.empty() || requested == "revision") {
            selected = RendererWorksetMode::REVISION;
        } else if (requested == "validate") {
            selected = RendererWorksetMode::VALIDATE;
        }
        std::fprintf(stderr, "RENDERER_WORKSET_CONFIG mode=%s\n", RendererWorksetModeName(selected));
        return selected;
    }();
    return mode;
}

enum RendererSource : size_t { STATIC_MESH, SKINNED_MESH, TERRAIN, RENDERER_SOURCE_COUNT };

constexpr size_t GEOMETRY_SET = static_cast<size_t>(Scene::RendererEntitySet::GEOMETRY);
constexpr size_t GEOMETRY_AND_TERRAIN_SET = static_cast<size_t>(Scene::RendererEntitySet::GEOMETRY_AND_TERRAIN);
constexpr size_t RENDERER_SET_COUNT = GEOMETRY_AND_TERRAIN_SET + 1;

struct RendererMembershipInput {
    std::span<const EntityID> m_entities; ///< コンポーネント配列の密な ID 列。照合中だけ借りる。
    uint64_t m_revision; ///< コンポーネントの所属を識別する版。
    bool m_requested; ///< 要求された候補集合にこの種類を含めるか。
};

using RendererMembershipInputs = std::array<RendererMembershipInput, RENDERER_SOURCE_COUNT>;

struct RendererOrderWitness {
    EntityID m_entity; ///< コンポーネントを持つ個体の世代付き ID。
    size_t m_ownerIndex = SIZE_MAX; ///< 個体を所有する Scene の配列内の位置。
    bool operator==(const RendererOrderWitness&) const = default;
};

struct RendererMembershipIndex {
    std::vector<RendererOrderWitness> m_order; ///< 前回照合した ID と所有位置。
    uint64_t m_revision = 0; ///< 前回照合したコンポーネントの所属の版。
    uint64_t m_ownerRevision = 0; ///< 前回照合した Scene の所有順の版。
};

/// @note Scene はアドレスと寿命世代で識別する。候補の公開版は取得した側でも保持できる。
struct RendererEntityIndex {
    const Scene* m_scene = nullptr; ///< 候補を取得した Scene の識別用アドレス。
    uint64_t m_generation = 0; ///< 候補を取得した Scene の寿命世代。
    std::array<RendererMembershipIndex, RENDERER_SOURCE_COUNT> m_memberships; ///< 描画種別ごとの所属と所有順。
    std::array<std::shared_ptr<const std::vector<EntityID>>, RENDERER_SET_COUNT> m_ordered; ///< 完成済みの候補集合。
    std::array<bool, RENDERER_SET_COUNT> m_ready{};
    std::shared_ptr<const std::vector<EntityID>> m_geometryCandidates; ///< メッシュ登録の順を決めた候補の版。
    std::array<uint64_t, 2> m_meshStructure{}; ///< 静的メッシュとスキン付きメッシュの格納位置を照合する版。
    std::shared_ptr<const std::vector<Scene::RegisteredMeshRenderer>> m_meshRegistrations; ///< 現在の描画登録。 ///< 種別の変更を候補の公開版に反映済みか。
    bool m_revisionRejected = false; ///< この Scene 世代で版の照合に失敗したか。
    std::unique_ptr<RendererEntityIndex> m_legacyOracle; ///< 比較モード専用の現在値から作る候補索引。

    void Reset(const Scene& scene)
    {
        m_scene = &scene;
        m_generation = scene.GetRenderSceneGeneration();
        for (auto& membership : m_memberships) {
            membership.m_order.clear();
            membership.m_revision = 0;
            membership.m_ownerRevision = 0;
        }
        m_ordered.fill(nullptr);
        m_geometryCandidates.reset();
        m_meshRegistrations.reset();
        m_ready.fill(false);
        m_revisionRejected = false;
        m_legacyOracle.reset();
    }

    void InvalidateSetsUsing(size_t sourceIndex)
    {
        if (sourceIndex == SKINNED_MESH) {
            m_ready.fill(false);
            return;
        }
        if (sourceIndex == STATIC_MESH) {
            m_ready[GEOMETRY_SET] = false;
        }
        m_ready[GEOMETRY_AND_TERRAIN_SET] = false;
    }

    void RejectStructureRevisions(const char* reason)
    {
        m_revisionRejected = true;
        m_ready.fill(false);
        std::fprintf(stderr, "RENDERER_WORKSET_FALLBACK reason=%s\n", reason);
    }
};

constexpr size_t RETAINED_SCENES = 4;
using RetainedRendererIndices = std::array<RendererEntityIndex, RETAINED_SCENES>;

/// @note スレッドごとに最大 4 Scene の ID 列を保持し、退役した個体と Component は参照しない。
RetainedRendererIndices& RetainedRendererCandidateIndices()
{
    static thread_local RetainedRendererIndices indices;
    return indices;
}

/// @brief この Scene の候補索引を探す。状態は変えない。
/// @param[in] scene 候補を取得する Scene。
/// @return 保持中の索引。この Scene のものが無ければ nullptr。
[[nodiscard]] RendererEntityIndex* FindRendererCandidateIndex(const Scene& scene)
{
    for (auto& index : RetainedRendererCandidateIndices()) {
        if (index.m_scene == &scene) {
            return &index;
        }
    }
    return nullptr;
}

/// @brief この Scene の索引を保持枠へ割り当てて空の状態から始める。最も古い枠を押し出す。
/// @param[in] scene 候補を取得する Scene。
/// @pre FindRendererCandidateIndex(scene) が nullptr であること。
RendererEntityIndex& ClaimRendererCandidateIndex(const Scene& scene)
{
    static thread_local size_t nextIndex = 0;
    auto& indices = RetainedRendererCandidateIndices();
    auto& index = indices[nextIndex];
    nextIndex = (nextIndex + 1) % indices.size();
    index.Reset(scene);
    return index;
}

/// @brief Scene の寿命世代が変わっていたら索引を空に戻す。
/// @param[in,out] index 保持中の索引。
/// @param[in]     scene 索引の持ち主の Scene。
void ResetRendererCandidateIndexIfStale(RendererEntityIndex& index, const Scene& scene)
{
    if (index.m_generation != scene.GetRenderSceneGeneration()) {
        index.Reset(scene);
    }
}

bool HasRendererStructureRevisions(const RendererMembershipInputs& inputs, uint64_t ownerRevision)
{
    if (ownerRevision == 0) {
        return false;
    }
    for (const auto& input : inputs) {
        if (input.m_requested && !input.m_entities.empty() && input.m_revision == 0) {
            return false;
        }
    }
    return true;
}

template<class ResolveOwnerIndex>
bool RendererMembershipMatches(const RendererMembershipIndex& previous, std::span<const EntityID> entities,
    ResolveOwnerIndex resolveOwnerIndex)
{
    if (previous.m_order.size() != entities.size()) {
        return false;
    }
    for (size_t position = 0; position < entities.size(); ++position) {
        const auto& witness = previous.m_order[position];
        if (witness.m_entity != entities[position] || witness.m_ownerIndex != resolveOwnerIndex(entities[position])) {
            return false;
        }
    }
    return true;
}

void PublishOrderedRendererCandidates(const Scene& scene, RendererEntityIndex& index,
    const RendererMembershipInputs& inputs, size_t setIndex)
{
    std::vector<EntityID> ordered;
    size_t candidateCount = 0;
    for (const auto& input : inputs) {
        if (input.m_requested) {
            candidateCount += input.m_entities.size();
        }
    }
    ordered.reserve(candidateCount);
    for (const auto& input : inputs) {
        if (input.m_requested) {
            ordered.insert(ordered.end(), input.m_entities.begin(), input.m_entities.end());
        }
    }
    scene.SortEntitiesBySceneOrder(ordered);
    ordered.erase(std::unique(ordered.begin(), ordered.end()), ordered.end());

    // 種別を追加しても重複排除後の ID 列が同じなら、取得済みの公開版を再利用する。
    auto& published = index.m_ordered[setIndex];
    if (!published || *published != ordered) {
        published = std::make_shared<const std::vector<EntityID>>(std::move(ordered));
    }
    index.m_ready[setIndex] = true;
}

template<class ResolveOwnerIndex>
bool CheckRendererCandidateMemberships(RendererEntityIndex& index, const RendererMembershipInputs& inputs,
    uint64_t ownerRevision, bool useRevision, ResolveOwnerIndex resolveOwnerIndex)
{
    bool checked = false;
    for (size_t sourceIndex = 0; sourceIndex < inputs.size(); ++sourceIndex) {
        const auto& input = inputs[sourceIndex];
        if (!input.m_requested) {
            continue;
        }

        auto& previous = index.m_memberships[sourceIndex];
        if (useRevision && previous.m_revision == input.m_revision && previous.m_ownerRevision == ownerRevision) {
            continue;
        }
        checked = true;

        if (!RendererMembershipMatches(previous, input.m_entities, resolveOwnerIndex)) {
            previous.m_order.resize(input.m_entities.size());
            for (size_t position = 0; position < input.m_entities.size(); ++position) {
                const EntityID entity = input.m_entities[position];
                previous.m_order[position] = {entity, resolveOwnerIndex(entity)};
            }
            index.InvalidateSetsUsing(sourceIndex);
        }
        previous.m_revision = input.m_revision;
        previous.m_ownerRevision = ownerRevision;
    }
    return checked;
}

void PublishRendererCandidatesIfNeeded(const Scene& scene, RendererEntityIndex& index,
    const RendererMembershipInputs& inputs, size_t setIndex)
{
    if (index.m_ready[setIndex]) {
        return;
    }
    FBZZ_PROFILE_SCOPE("Scene::RendererIndexRebuild");
    PublishOrderedRendererCandidates(scene, index, inputs, setIndex);
}

bool RendererCandidateListsMatch(const RendererEntityIndex& index, const RendererEntityIndex& oracle,
    const RendererMembershipInputs& inputs, size_t setIndex)
{
    if (*index.m_ordered[setIndex] != *oracle.m_ordered[setIndex]) {
        return false;
    }
    for (size_t sourceIndex = 0; sourceIndex < inputs.size(); ++sourceIndex) {
        if (inputs[sourceIndex].m_requested
            && index.m_memberships[sourceIndex].m_order != oracle.m_memberships[sourceIndex].m_order) {
            return false;
        }
    }
    return true;
}

}

uint64_t MeshRenderer::ShadowBindingRevision()
{
    return shadowBindingRevision.load(std::memory_order_relaxed);
}

void MeshRenderer::AdvanceShadowBindingRevision()
{
    shadowBindingRevision.fetch_add(1, std::memory_order_relaxed);
}

std::shared_ptr<const std::vector<EntityID>> Scene::AcquireRendererCandidates(RendererEntitySet set) const
{
    FBZZ_PROFILE_SCOPE("Scene::RendererCandidates");
    const size_t setIndex = static_cast<size_t>(set);
    if (setIndex >= RENDERER_SET_COUNT) {
        return {};
    }

    const RendererMembershipInputs inputs{{
        {GetEntities<MeshRenderer>(), GetArray<MeshRenderer>().GetStructureRevision(), set != RendererEntitySet::SKINNED},
        {GetEntities<SkinnedMeshRenderer>(), GetArray<SkinnedMeshRenderer>().GetStructureRevision(), true},
        {GetEntities<TerrainComponent>(), GetArray<TerrainComponent>().GetStructureRevision(),
            set == RendererEntitySet::GEOMETRY_AND_TERRAIN},
    }};
    const auto resolveOwnerIndex = [this](EntityID id) {
        const auto* object = GetGameObject(id);
        return object ? object->m_sceneStorageIndex : SIZE_MAX;
    };

    // 候補の構造が同じなら既存の公開版を使う。版が不明な Scene では ID 列と所有順を現在値で照合する。
    const auto mode = RendererWorksetModeForProcess();
    auto* retained = FindRendererCandidateIndex(*this);
    auto& index = retained ? *retained : ClaimRendererCandidateIndex(*this);
    ResetRendererCandidateIndexIfStale(index, *this);
    bool useRevision = mode != RendererWorksetMode::LEGACY && !index.m_revisionRejected;
    if (useRevision && !HasRendererStructureRevisions(inputs, m_rendererOwnerRevision)) {
        index.RejectStructureRevisions("unknown_structure_token");
        useRevision = false;
    }
    const bool checked = CheckRendererCandidateMemberships(index, inputs, m_rendererOwnerRevision, useRevision, resolveOwnerIndex);
    PublishRendererCandidatesIfNeeded(*this, index, inputs, setIndex);

    // 比較モードは構造の版に依存せず候補を毎回照合し、差があれば現在値の経路へ戻す。
    if (mode == RendererWorksetMode::VALIDATE && useRevision) {
        if (!index.m_legacyOracle) {
            index.m_legacyOracle = std::make_unique<RendererEntityIndex>();
            index.m_legacyOracle->Reset(*this);
        }
        auto& oracle = *index.m_legacyOracle;
        CheckRendererCandidateMemberships(oracle, inputs, m_rendererOwnerRevision, false, resolveOwnerIndex);
        PublishOrderedRendererCandidates(*this, oracle, inputs, setIndex);
        if (!RendererCandidateListsMatch(index, oracle, inputs, setIndex)) {
            index.RejectStructureRevisions("validation_mismatch");
            useRevision = false;
            CheckRendererCandidateMemberships(index, inputs, m_rendererOwnerRevision, false, resolveOwnerIndex);
            PublishRendererCandidatesIfNeeded(*this, index, inputs, setIndex);
        }
    }

    if (!useRevision) {
        FBZZ_PROFILE_MARKER("Scene::RendererIndexLegacy");
    } else if (checked) {
        FBZZ_PROFILE_MARKER("Scene::RendererIndexRevisionRefresh");
    } else {
        FBZZ_PROFILE_MARKER("Scene::RendererIndexRevisionReuse");
    }
    return index.m_ordered[setIndex];
}

std::shared_ptr<const std::vector<Scene::RegisteredMeshRenderer>> Scene::AcquireMeshRegistrations() const
{
    const auto candidates = AcquireRendererCandidates();
    // AcquireRendererCandidates が索引の割り当てと世代の更新を済ませている。ここでは探すだけ。
    auto* retained = FindRendererCandidateIndex(*this);
    auto& index = retained ? *retained : ClaimRendererCandidateIndex(*this);
    const auto& meshes = GetArray<MeshRenderer>();
    const auto& skins = GetArray<SkinnedMeshRenderer>();
    const std::array structure{meshes.GetStructureRevision(), skins.GetStructureRevision()};
    if (index.m_meshRegistrations && index.m_geometryCandidates == candidates
        && index.m_meshStructure == structure) {
        return index.m_meshRegistrations;
    }

    auto registrations = std::make_shared<std::vector<RegisteredMeshRenderer>>();
    registrations->reserve(candidates->size());
    for (const auto entity : *candidates) {
        auto& registration = registrations->emplace_back();
        registration.entity = entity;
        registration.meshLifetime = meshes.GetLifetime(entity);
        if (registration.meshLifetime != 0) {
            registration.meshIndex = meshes.GetDenseIndex(entity);
        }
        registration.skinLifetime = skins.GetLifetime(entity);
        if (registration.skinLifetime != 0) {
            registration.skinIndex = skins.GetDenseIndex(entity);
        }
    }
    index.m_geometryCandidates = candidates;
    index.m_meshStructure = structure;
    index.m_meshRegistrations = std::move(registrations);
    return index.m_meshRegistrations;
}

}
