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

/// このファイルの全体像: 描画するエンティティの ID 列 (候補) を、毎回作り直さず、前回の結果を使い回すための索引。
/// スレッドの関係: 索引はスレッドごと (thread_local) に持つので、別のスレッドと共有せず、ロックも要らない。
/// 他のスレッドへ渡すのは、完成済みで以後変わらない ID 列 (shared_ptr<const vector>) だけ。参照カウントは atomic で数えられるので、受け取ったスレッドは安全に保持できる。
/// shadowBindingRevision: 影の描画設定が変わったことを、描画側のキャッシュへ知らせる版番号。任意のスレッドから進められ、描画のスレッドが読む。
/// 欲しいのは「値が変わったか」の比較だけで、他のデータの可視性は要らないので、読み書きとも relaxed (順序なし) で足りる。
/// 用語: データ競合は、複数のスレッドが同期なしに同じメモリを触り、1 つ以上が書くこと。atomic の操作はこれにならない。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
std::atomic<uint64_t> shadowBindingRevision{0};

/// 候補の再利用の方式。LEGACY: 毎回 ID 列と所有順を照合。REVISION: 構造の版が同じなら照合を省く。VALIDATE: 版で省いた結果が、毎回照合した結果と同じかを確かめる (不一致なら LEGACY へ戻る)。
enum class RendererWorksetMode { LEGACY, REVISION, VALIDATE };

const char* RendererWorksetModeName(RendererWorksetMode mode)
{
    // モードの名前 (ログ表示用)。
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
    // 環境変数から方式をプロセスで 1 度だけ決める。呼ばれるスレッド: 任意 (最初に呼んだスレッドが初期化し、同時に来た他のスレッドは完了を待つ。C++11 以降の関数内 static の保証)。
    // 初期化のあとは読み取り専用の const なので、以後はロックなしで全スレッドが読める。指定が無ければ REVISION が既定。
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

/// 候補を集める元のコンポーネントの種類。配列の添字にも使う。
enum RendererSource : size_t { STATIC_MESH, SKINNED_MESH, TERRAIN, RENDERER_SOURCE_COUNT };

/// 候補集合の種類 (Scene::RendererEntitySet) を配列の添字にした値。
constexpr size_t GEOMETRY_SET = static_cast<size_t>(Scene::RendererEntitySet::GEOMETRY);
constexpr size_t GEOMETRY_AND_TERRAIN_SET = static_cast<size_t>(Scene::RendererEntitySet::GEOMETRY_AND_TERRAIN);
constexpr size_t RENDERER_SET_COUNT = GEOMETRY_AND_TERRAIN_SET + 1;

/// 1 種類のコンポーネントについて、いまの所属 (ID 列) と、その版・要求の有無をまとめた入力。
struct RendererMembershipInput {
    std::span<const EntityID> m_entities; ///< コンポーネント配列の密な ID 列。照合中だけ借りる。
    uint64_t m_revision; ///< コンポーネントの所属を識別する版。
    bool m_requested; ///< 要求された候補集合にこの種類を含めるか。
};

using RendererMembershipInputs = std::array<RendererMembershipInput, RENDERER_SOURCE_COUNT>;

/// 「この ID がこの所有位置にいた」という前回の記録 1 件。ID 列と並びが前回と同じかを比べる証拠になる。
struct RendererOrderWitness {
    EntityID m_entity; ///< コンポーネントを持つ個体の世代付き ID。
    size_t m_ownerIndex = SIZE_MAX; ///< 個体を所有する Scene の配列内の位置。
    bool operator==(const RendererOrderWitness&) const = default;
};

/// 1 種類のコンポーネントについて、前回照合した結果を保存する。版が同じなら、ID 列を見直さずに済む。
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
    std::shared_ptr<const std::vector<Scene::RegisteredMeshRenderer>> m_meshRegistrations; ///< 現在の描画登録。
    bool m_revisionRejected = false; ///< この Scene 世代で版の照合に失敗したか。
    std::unique_ptr<RendererEntityIndex> m_legacyOracle; ///< 比較モード専用の現在値から作る候補索引。

    void Reset(const Scene& scene)
    {
        // 索引を空にして、この Scene の現在の世代へ紐づけ直す。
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
        // ある種類の所属が変わったとき、それを含む候補集合を「未完成」に戻す。静的メッシュは GEOMETRY と GEOMETRY_AND_TERRAIN に、スキン付きは全部に、地形は GEOMETRY_AND_TERRAIN だけに含まれる。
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
        // 版による再利用を、この Scene の世代では諦める (版が信用できないため)。以後は毎回照合する。理由を標準エラーへ 1 回出す。
        m_revisionRejected = true;
        m_ready.fill(false);
        std::fprintf(stderr, "RENDERER_WORKSET_FALLBACK reason=%s\n", reason);
    }
};

/// 1 スレッドが同時に保持する Scene 数の上限。エディターのプレビューなど複数の Scene を描くときに、互いの索引を追い出し合わないための数。
constexpr size_t RETAINED_SCENES = 4;
using RetainedRendererIndices = std::array<RendererEntityIndex, RETAINED_SCENES>;

/// @note スレッドごとに最大 4 Scene の ID 列を保持し、退役した個体と Component は参照しない。
RetainedRendererIndices& RetainedRendererCandidateIndices()
{
    // このスレッドの索引の置き場を返す。thread_local なので、スレッドごとに別の実体 (初回アクセスで作られ、スレッド終了で破棄される)。
    // 利点: ロックが要らない。注意: 別のスレッドで同じ Scene の候補を取ると、そのスレッドでもう一度構築する (キャッシュはスレッド間で共有されない)。
    static thread_local RetainedRendererIndices indices;
    return indices;
}

/// @brief この Scene の候補索引を探す。状態は変えない。
/// @param[in] scene 候補を取得する Scene。
/// @return 保持中の索引。この Scene のものが無ければ nullptr。
[[nodiscard]] RendererEntityIndex* FindRendererCandidateIndex(const Scene& scene)
{
    // このスレッドの保持枠から、この Scene の索引を探す。Scene のアドレスで識別する (アドレスが再利用されても、世代で後から見分ける)。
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
    // 新しい Scene 用に枠を 1 つ割り当てる。順番に (ラウンドロビンで) 使うので、最も前に割り当てた枠が押し出される。nextIndex も thread_local なので、スレッド間で競合しない。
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
    // 同じアドレスに別の Scene が作り直されても、世代が違えば古い索引を使わない。アドレスだけの比較だと、破棄された Scene の ID 列を誤って使ってしまう。
    if (index.m_generation != scene.GetRenderSceneGeneration()) {
        index.Reset(scene);
    }
}

bool HasRendererStructureRevisions(const RendererMembershipInputs& inputs, uint64_t ownerRevision)
{
    // 版による判定を使えるか。版 0 は「版を持たない (不明)」を表すので、要求された種類で、要素があるのに版が 0 のものがあれば使えない。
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
    // 前回の記録 (ID と所有位置の並び) が、いまの ID 列と所有位置に完全に一致するか。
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
    // 要求された種類の ID を集め、Scene の所有順に並べ、重複を除いて、候補集合として公開する。
    // 公開した ID 列は const の shared_ptr で、以後は書き換えない。だから受け取った側 (別スレッドでも) は、ロックなしで読み続けられる。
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
    // 同じ ID が複数の種類にあることがある (例: 静的メッシュとスキン付き)。所有順に並べてから、隣り合う重複を消す。
    scene.SortEntitiesBySceneOrder(ordered);
    ordered.erase(std::unique(ordered.begin(), ordered.end()), ordered.end());

    // 種別を追加しても重複排除後の ID 列が同じなら、取得済みの公開版を再利用する。
    // 並べた結果が前回の公開と同じなら、作り直さず前回の shared_ptr を残す。すでにそれを受け取った側のポインターが、そのまま「同じ版」として比較できる (AcquireMeshRegistrations がこれを見て再利用を決める)。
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
    // 種類ごとに、所属が前回から変わったかを確かめ、変わっていれば記録を更新して、関係する候補集合を未完成に戻す。
    // 版と所有の版がどちらも前回と同じなら、中身の比較を省く (useRevision のとき)。戻り値は、1 つでも照合したか。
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
    // 候補集合が未完成のときだけ、組み立てて公開する。
    if (index.m_ready[setIndex]) {
        return;
    }
    FBZZ_PROFILE_SCOPE("Scene::RendererIndexRebuild");
    PublishOrderedRendererCandidates(scene, index, inputs, setIndex);
}

bool RendererCandidateListsMatch(const RendererEntityIndex& index, const RendererEntityIndex& oracle,
    const RendererMembershipInputs& inputs, size_t setIndex)
{
    // VALIDATE モードの照合: 版で再利用した結果 (index) が、毎回現在値から作った結果 (oracle) と、候補も所属の並びも同じか。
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
    // 影の描画設定の版を読む。呼ばれるスレッド: 任意。relaxed (上の説明のとおり、比較だけに使う)。
    return shadowBindingRevision.load(std::memory_order_relaxed);
}

void MeshRenderer::AdvanceShadowBindingRevision()
{
    // 影の設定が変わったので版を進める。呼ばれるスレッド: 任意。fetch_add は不可分なので、2 つのスレッドが同時に進めても、版が失われず 1 つずつ増える。
    shadowBindingRevision.fetch_add(1, std::memory_order_relaxed);
}

std::shared_ptr<const std::vector<EntityID>> Scene::AcquireRendererCandidates(RendererEntitySet set) const
{
    // 描画候補の ID 列を返す。呼ばれるスレッド: 描画の準備をするスレッド (メインスレッドや描画ワーカー)。同じ Scene を複数のスレッドが同時に呼んでもよい (各スレッドが自分の索引を持ち、Scene は読むだけ)。ただし、その間に Scene へ追加・削除をするスレッドが無いこと。
    // 手順: (1) このスレッドの索引を探す (無ければ割り当てる)、(2) 世代が違えば空にする、(3) 版が使えるか判断する、(4) 所属が変わっていれば照合して更新し、(5) 必要なら組み立てて公開、(6) 公開版を返す。
    FBZZ_PROFILE_SCOPE("Scene::RendererCandidates");
    const size_t setIndex = static_cast<size_t>(set);
    if (setIndex >= RENDERER_SET_COUNT) {
        return {};
    }

    // 3 種類 (静的メッシュ・スキン付きメッシュ・地形) の、いまの ID 列と版と、この集合に含めるかを集める。SKINNED の集合はスキン付きだけ、GEOMETRY_AND_TERRAIN は地形も含む。
    const RendererMembershipInputs inputs{{
        {GetEntities<MeshRenderer>(), GetArray<MeshRenderer>().GetStructureRevision(), set != RendererEntitySet::SKINNED},
        {GetEntities<SkinnedMeshRenderer>(), GetArray<SkinnedMeshRenderer>().GetStructureRevision(), true},
        {GetEntities<TerrainComponent>(), GetArray<TerrainComponent>().GetStructureRevision(),
            set == RendererEntitySet::GEOMETRY_AND_TERRAIN},
    }};
    // ID から、その個体を所有する Scene 配列内の位置を引く。個体が無ければ SIZE_MAX。並びが変わったかを検出する証拠に使う。
    const auto resolveOwnerIndex = [this](EntityID id) {
        const auto* object = GetGameObject(id);
        return object ? object->m_sceneStorageIndex : SIZE_MAX;
    };

    // 候補の構造が同じなら既存の公開版を使う。版が不明な Scene では ID 列と所有順を現在値で照合する。
    const auto mode = RendererWorksetModeForProcess();
    auto* retained = FindRendererCandidateIndex(*this);
    auto& index = retained ? *retained : ClaimRendererCandidateIndex(*this);
    ResetRendererCandidateIndexIfStale(index, *this);
    // 版を使うか: LEGACY 以外で、この Scene の世代で版を拒否していないとき。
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

    // どの経路を通ったかをプロファイラーへ記録する (照合した・版で更新した・版で再利用した)。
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
    // メッシュ描画の登録 (エンティティと、各コンポーネントの格納位置・寿命の組) を返す。呼ばれるスレッド: AcquireRendererCandidates と同じ。結果は const の shared_ptr で、以後変わらない。
    // 候補の公開版と、コンポーネント配列の構造の版がどちらも前回と同じなら、前回の結果を返す。違えば作り直す。
    // 先に候補を取る。これが、このスレッドの索引の割り当てと世代の更新を済ませる。
    const auto candidates = AcquireRendererCandidates();
    // AcquireRendererCandidates が索引の割り当てと世代の更新を済ませている。ここでは探すだけ。
    auto* retained = FindRendererCandidateIndex(*this);
    auto& index = retained ? *retained : ClaimRendererCandidateIndex(*this);
    const auto& meshes = GetArray<MeshRenderer>();
    const auto& skins = GetArray<SkinnedMeshRenderer>();
    // 配列の構造 (追加・削除) の版。これが同じなら、格納位置も前回のままで、登録を作り直さなくてよい。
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
        // 寿命識別値が 0 なら、そのコンポーネントを持たない。持つ場合だけ、格納位置 (密な配列の添字) を記録する。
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
