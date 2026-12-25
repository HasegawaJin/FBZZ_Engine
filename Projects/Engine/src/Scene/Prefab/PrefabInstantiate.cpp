/// @file    PrefabInstantiate.cpp
/// @brief   .prefab / .vfx の TOML を読み、GUID と名前を振り直してシーンへ展開する。
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Scene/Prefab/PrefabInstantiate.hpp>
#include "PrefabWarmup.hpp"
#include "../Serialization/SceneDocument.hpp"
#include <vector>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>

#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <span>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::scene {

struct PreparedPrefabDefinition {
    toml::table document;
    std::string sourceSnapshot;
    bool hasScripts = false;
};

struct PrefabInstantiationContext {
    explicit PrefabInstantiationContext(Scene& destination) : scene(&destination) {}
    Scene* scene;
    PrefabInstantiationContext* previous = nullptr;
    std::string diskPath;
    uint64_t revision = 0;
    std::shared_ptr<const PreparedPrefabDefinition> prepared;
    bool sceneReuseAllowed = true;
    bool scenePrepared = false;
    std::vector<uint8_t> existingEntities;
    std::unordered_set<std::string> usedNames;
    std::unordered_map<std::string, size_t> nextSuffixes;
};

namespace {

thread_local PrefabInstantiationContext* s_prefabBatch = nullptr;

std::string UniqueName(const std::string& base, std::unordered_set<std::string>& used,
    std::unordered_map<std::string, size_t>* nextSuffixes = nullptr)
{
    if (!used.contains(base)) {
        used.insert(base);
        return base;
    }
    size_t index = nextSuffixes ? std::max(size_t{1}, (*nextSuffixes)[base]) : 1;
    for (; ; ++index) {
        const std::string candidate = base + " (" + std::to_string(index) + ")";
        if (!used.contains(candidate)) {
            used.insert(candidate);
            if (nextSuffixes) {
                (*nextSuffixes)[base] = index + 1;
            }
            return candidate;
        }
    }
}

bool ReadToml(const std::string& path, toml::table& outTable)
{
    std::string text;
    if (!util::file_io::ReadText(path, text)) {
        return false;
    }

    toml::parse_result result = toml::parse(text);
    if (!result) {
        return false;
    }

    outTable = result.table();
    return true;
}

/// @note 解析済みプレファブの取り置き。鍵は実ファイルパス、鮮度は最終更新時刻で見る。
/// @note 展開は «読む → TOML 解析 → 木を複製する» の順で、同じファイルなら結果が変わらないため
/// @note 取り置く。更新時刻を見るのは保存し直したら次の生成から反映させるためで、読み直すより
/// @note 時刻の問い合わせの方が桁で安い。
const toml::table* CachedPrefabDoc(const std::string& diskPath, uint64_t* revision = nullptr)
{
    struct Entry {
        toml::table                    doc;
        std::filesystem::file_time_type stamp{};
        uint64_t revision = 0;
    };
    static std::unordered_map<std::string, Entry> cache;
    static uint64_t nextRevision = 0;

    const auto found = cache.find(diskPath);
    std::error_code error;
    const std::filesystem::file_time_type stamp =
        std::filesystem::last_write_time(std::filesystem::path(diskPath), error);

    // 実体の削除・読込失敗を古い取り置きで隠さず、差し替えを拒否する。
    if (!error && found != cache.end() && found->second.stamp == stamp) {
        if (revision) {
            *revision = found->second.revision;
        }
        return &found->second.doc;
    }

    Entry entry;
    if (!ReadToml(diskPath, entry.doc)) {
        return nullptr;
    }
    entry.stamp = error ? std::filesystem::file_time_type{} : stamp;
    entry.revision = ++nextRevision;

    Entry& stored = cache[diskPath] = std::move(entry);
    if (revision) {
        *revision = stored.revision;
    }
    return &stored.doc;
}

} // namespace

const toml::table* prefab_detail::FindPrefabDocument(const std::string& diskPath)
{
    return CachedPrefabDoc(diskPath);
}

void prefab_detail::WarmPrefabResources(renderer::ResourceManager& resources, const std::string& reference)
{
    const auto diskPath = asset::AssetManager::ResolveAssetPath(reference);
    const auto* document = CachedPrefabDoc(diskPath);
    const auto* objects = document ? (*document)["gameobjects"].as_array() : nullptr;
    if (!objects) {
        FBZZ_LOG_WARN("Could not prepare prefab %s", reference.c_str());
        return;
    }

    // 読み込みのコールバックが文書を更新しても走査中の参照を失わないように、先にパスを取り出す。
    std::vector<std::pair<std::string, std::string>> dependencies;
    dependencies.reserve(objects->size());
    for (const auto& object : *objects) {
        const auto* table = object.as_table();
        if (!table) {
            continue;
        }
        dependencies.emplace_back((*table)["MeshRenderer"]["mesh"].value_or(std::string{}),
            (*table)["MaterialComponent"]["material"].value_or(std::string{}));
    }

    (void)asset::AssetDatabase::TryGetGuidFromPath(diskPath);
    for (const auto& [mesh, material] : dependencies) {
        if (!mesh.empty()) {
            (void)ResolveMeshPath(mesh, resources);
        }
        if (!material.empty()) {
            (void)asset::AssetManager::Load<asset::MaterialAsset>(asset::DecodeGuidRef(material));
        }
    }
}

PrefabInstantiationBatch::PrefabInstantiationBatch(Scene& scene)
    : m_context(std::make_unique<PrefabInstantiationContext>(scene))
{
    m_context->previous = s_prefabBatch;
    s_prefabBatch = m_context.get();
}

PrefabInstantiationBatch::~PrefabInstantiationBatch()
{
    s_prefabBatch = m_context->previous;
}

void PrefabInstantiationBatch::DisableSceneCache()
{
    m_context->sceneReuseAllowed = false;
    m_context->scenePrepared = false;
    m_context->existingEntities.clear();
    m_context->usedNames.clear();
    m_context->nextSuffixes.clear();
}

bool PrefabInstantiationBatch::CanReuseSceneCache() const
{
    return m_context->sceneReuseAllowed;
}

std::string ResolvePrefabAssetPath(const std::string& reference, const std::string& projectRoot)
{
    if (reference.empty()) {
        return {};
    }
    if (asset::AssetDatabase::IsGuidRef(reference)) {
        return asset::AssetManager::ResolveAssetPath(reference);
    }
    std::string path = util::path_util::NormalizePathSeparators(reference);
    if (util::path_util::GetExtension(path).empty()) {
        path += ".prefab";
    }
    const std::string root = projectRoot.empty() ? asset::AssetDatabase::ProjectRoot() : projectRoot;
    if (!root.empty() && !util::path_util::FromUtf8(path).is_absolute()) {
        path = root + "/" + path;
    }
    return asset::AssetManager::ResolveAssetPath(path);
}

std::string CanonicalPrefabAssetRef(const std::string& reference)
{
    if (reference.empty() || asset::AssetDatabase::IsGuidRef(reference)) {
        return reference;
    }
    const std::string diskPath = ResolvePrefabAssetPath(reference);
    const std::string assetsRoot = asset::AssetDatabase::AssetsRoot();
    if (!diskPath.empty() && !assetsRoot.empty() && util::path_util::IsChildPathText(diskPath, assetsRoot) &&
        util::file_io::Exists(diskPath)) {
        (void)asset::AssetDatabase::GuidFromPath(diskPath);
    }
    return diskPath.empty() ? reference : asset::EncodeGuidRef(diskPath);
}

std::string PrefabAssetKey(const std::string& reference)
{
    const std::string canonical = CanonicalPrefabAssetRef(reference);
    if (asset::AssetDatabase::IsGuidRef(canonical)) {
        return std::string(asset::AssetDatabase::kGuidPrefix) + asset::AssetDatabase::GuidFromRef(canonical);
    }
    return util::path_util::NormalizePathSeparators(canonical);
}

const toml::node* FindNodeAtPath(const toml::table& table, const std::string& path)
{
    const toml::table* current = &table;
    std::size_t start = 0;

    while (true) {
        const std::size_t dot = path.find('.', start);
        const std::string key = path.substr(start, dot == std::string::npos
                                                       ? std::string::npos
                                                       : dot - start);
        const toml::node* node = current->get(key);
        if (!node) {
            return nullptr;
        }
        if (dot == std::string::npos) {
            return node;
        }

        current = node->as_table();
        if (!current) {
            return nullptr;
        }
        start = dot + 1;
    }
}

bool SetNodeAtPath(toml::table& table, const std::string& path, const toml::node& value)
{
    toml::table* current = &table;
    std::size_t start = 0;

    while (true) {
        const std::size_t dot = path.find('.', start);
        if (dot == std::string::npos) {
            const std::string key = path.substr(start);
            current->erase(key);
            // toml++ の node は多態なので、visit で具体型へ落としてから複製する。
            value.visit([&](const auto& concrete) {
                current->insert(key, concrete);
            });
            return true;
        }

        const std::string key = path.substr(start, dot - start);
        toml::node* node = current->get(key);
        // 途中のテーブルが無い場合は作らない (想定外の形)
        if (!node) {
            return false;
        }
        current = node->as_table();
        if (!current) {
            return false;
        }
        start = dot + 1;
    }
}

bool RemoveNodeAtPath(toml::table& table, const std::string& path)
{
    toml::table* current = &table;
    std::size_t start = 0;
    while (true) {
        const auto dot = path.find('.', start);
        const std::string key = path.substr(start, dot == std::string::npos ? dot : dot - start);
        if (dot == std::string::npos) {
            return current->erase(key) > 0;
        }
        auto* node = current->get(key);
        current = node ? node->as_table() : nullptr;
        if (!current) {
            return false;
        }
        start = dot + 1;
    }
}

namespace {

/// @note node 配下の文字列を辿り、guidMap の鍵と «完全一致» するものを新しい guid へ差し替える。
void RemapGuidsInNode(toml::node& node,
                      const std::unordered_map<std::string, std::string>& guidMap)
{
    const auto remapScalar = [&guidMap](toml::node& target) {
        auto* text = target.as_string();
        if (!text) {
            return;
        }
        const auto found = guidMap.find(text->get());
        if (found != guidMap.end()) {
            text->get() = found->second;
        }
    };

    if (auto* table = node.as_table()) {
        for (auto&& [key, value] : *table) {
            (void)key;
            if (value.is_table() || value.is_array()) {
                RemapGuidsInNode(value, guidMap);
            }
            else {
                remapScalar(value);
            }
        }
        return;
    }
    if (auto* array = node.as_array()) {
        for (auto& element : *array) {
            if (element.is_table() || element.is_array()) {
                RemapGuidsInNode(element, guidMap);
            }
            else {
                remapScalar(element);
            }
        }
    }
}

} // namespace

void RemapPrefabObjectReferences(toml::table& object,
                                  const std::unordered_map<std::string, std::string>& guidMap)
{
    for (auto&& [key, value] : object) {
        (void)key;
        if (value.is_table() || value.is_array()) {
            RemapGuidsInNode(value, guidMap);
        }
    }
}

namespace {

struct SavedPrefabIdentity {
    EntityID entity;
    std::string guid;
    std::string name;
};

void CollectReplacementIdentity(GameObject& root, std::vector<SavedPrefabIdentity>& identities)
{
    identities.push_back({root.GetID(), root.instanceId, root.name});
    for (int i = 0; i < root.GetChildCount(); ++i)
        if (auto* child = root.GetChild(i)) {
            CollectReplacementIdentity(*child, identities);
        }
}

bool PreparePrefabObjects(toml::array& objects)
{
    if (objects.empty() || objects.size() > Scene::MAX_ENTITIES) {
        return false;
    }
    std::unordered_set<std::string> ids;
    for (const auto& item : objects) {
        const auto* object = item.as_table();
        if (!object) {
            return false;
        }
        const std::string id = (*object)["instanceId"].value_or(std::string{});
        if (!id.empty() && !ids.insert(id).second) {
            return false;
        }
    }
    // 永続 ID と親の ID 参照は必須。持たない旧形式のプレハブは MigrateSceneDocument (asset.migrate.apply) が補う。
    std::unordered_map<std::string, std::string> parents;
    bool hasRoot = false;
    for (auto& item : objects) {
        auto& object = *item.as_table();
        const std::string id = object["instanceId"].value_or(std::string{});
        const std::string parent = object["parentInstanceId"].value_or(std::string{});
        if (id.empty() || (parent.empty() && !object["parent"].value_or(std::string{}).empty())) {
            FBZZ_LOG_ERROR("Prefab: legacy-format prefab (instanceId or parentInstanceId is missing). "
                           "Migrate the project with asset.migrate.apply in the Editor.");
            return false;
        }
        parents.emplace(id, parent);
        if (parent.empty()) {
            hasRoot = true;
        }
    }
    if (!hasRoot) {
        return false;
    }
    for (const auto& [id, parent] : parents) {
        (void)parent;
        std::unordered_set<std::string> visited;
        std::string cursor = id;
        while (!cursor.empty()) {
            if (!visited.insert(cursor).second) {
                return false;
            }
            const auto found = parents.find(cursor);
            if (found == parents.end()) {
                return false;
            }
            cursor = found->second;
        }
    }
    return true;
}

/// @brief 生成の入力をまとめた要求。
struct PrefabInstantiateRequest {
    Scene& scene; ///< 生成先のシーン。
    const std::string& path; ///< プレハブのパスまたは参照。
    std::vector<EntityID>& outRootEntities; ///< 生成したルートの出力先。
    const PrefabOverrideSet* overrides = nullptr; ///< インスタンス側の上書き。無ければ null。
    const std::unordered_map<std::string, std::string>* preserveGuids = nullptr; ///< 作り直しで引き継ぐ GUID の表。
    EntityID replacingRoot{}; ///< 置き換える旧階層のルート。無効なら新規生成。
    const ReviewedPrefabDocument* reviewed = nullptr; ///< レビュー済みの文書。無ければ null。
};

/// @brief 1 回の生成で共有する、旧名・旧 GUID から新名・新 GUID への対応表。
/// @note 名前でなく instanceId をキーにするのは、骨の "Bone" 等の同名オブジェクトが複数あると
///       名前ベースの表が全員を同じ新名へ潰し、親子と参照の解決が壊れるため。
struct PrefabRemapTables {
    std::unordered_map<std::string, std::string> guidMap; ///< instanceId (旧) → 新規 UUID (新)。
    std::unordered_map<std::string, std::string> guidToNewName; ///< instanceId (旧) → 一意化した新名。
    std::unordered_map<std::string, std::string> nameMap; ///< 旧名 → 新名。名前ベース参照のフォールバックで、重複名では最後の 1 件のみ。
};

/// @brief 1 回の生成の作業状態。文書、バッチ、置き換え対象、名前の集合、対応表を持つ。
/// @note 内部のポインターが自身のメンバーを指すため、コピーも移動もしない。
struct PrefabInstantiation {
    explicit PrefabInstantiation(const PrefabInstantiateRequest& value) : request(value), scene(value.scene) {}
    PrefabInstantiation(const PrefabInstantiation&) = delete;
    PrefabInstantiation& operator=(const PrefabInstantiation&) = delete;

    const PrefabInstantiateRequest& request; ///< 生成の要求。
    Scene& scene; ///< 生成先のシーン。
    std::string diskPath; ///< プレハブのディスク上のパス。
    PrefabInstantiationContext* batch = nullptr; ///< 同じシーンへのバッチ。使わなければ null。
    toml::table localPrepared; ///< バッチを使わないときの準備済み文書。
    std::string localSnapshot; ///< バッチを使わないときの元の文書のスナップショット。
    const toml::table* preparedDoc = nullptr; ///< 準備済みの文書。
    std::shared_ptr<const PreparedPrefabDefinition> retainedDefinition; ///< 再入生成でも生かすバッチの定義。
    const toml::array* prefabObjects = nullptr; ///< 準備済み文書のオブジェクトの配列。
    std::vector<SavedPrefabIdentity> replacedIdentities; ///< 置き換える旧階層の識別子。
    std::vector<uint8_t> localExistingEntities; ///< バッチを使わないときの既存スロットの占有状況。
    std::unordered_set<std::string> localUsedNames; ///< バッチを使わないときの使用済みの名前。
    std::unordered_set<std::string> replacedGuids; ///< 置き換える旧階層の GUID。
    std::vector<uint8_t>* existingEntities = nullptr; ///< 失敗時の巻き戻しで使う占有状況。
    std::unordered_set<std::string>* usedNames = nullptr; ///< 使う使用済みの名前の集合。
    bool reuseScene = false; ///< バッチの既存の集合を使い回すか。
    PrefabRemapTables remap; ///< 旧名・旧 GUID から新名・新 GUID への対応表。

    /// @brief 元の文書のスナップショットを返す。バッチの定義があればそれを使う。
    [[nodiscard]] const std::string& SourceSnapshot() const
    {
        return retainedDefinition ? retainedDefinition->sourceSnapshot : localSnapshot;
    }
};

/// @brief 文書を複製して階層を整え、元の文書のスナップショットを作る。
/// @param[in,out] st 作業状態。localPrepared と localSnapshot を更新する。
/// @return 階層が不正なら false。
bool PrepareLocalDocument(PrefabInstantiation& st, const toml::table& prefabDoc)
{
    st.localPrepared = prefabDoc;
    auto* objects = st.localPrepared["gameobjects"].as_array();
    if (!objects || !PreparePrefabObjects(*objects)) {
        FBZZ_LOG_ERROR("Prefab has an invalid hierarchy: %s", st.diskPath.c_str());
        return false;
    }
    std::ostringstream baselineStream;
    baselineStream << st.localPrepared;
    st.localSnapshot = baselineStream.str();
    if (st.request.reviewed) {
        st.localSnapshot = st.request.reviewed->sourceSnapshot;
    }
    return true;
}

/// @brief 準備した定義をバッチへ保存して、次回以降の生成で使えるようにする。
/// @param[in] revision プレハブ文書の版。
void StorePreparedDefinition(PrefabInstantiation& st, uint64_t revision)
{
    auto& batch = *st.batch;
    batch.scenePrepared = false;
    batch.nextSuffixes.clear();
    auto definition = std::make_shared<PreparedPrefabDefinition>();
    for (const auto& item : *st.localPrepared["gameobjects"].as_array()) {
        const auto* scripts = (*item.as_table())["ScriptComponents"].as_array();
        definition->hasScripts = definition->hasScripts || (scripts && !scripts->empty());
    }
    if (definition->hasScripts) {
        batch.sceneReuseAllowed = false;
    }
    definition->document = std::move(st.localPrepared);
    definition->sourceSnapshot = std::move(st.localSnapshot);
    batch.prepared = std::move(definition);
    batch.diskPath = st.diskPath;
    batch.revision = revision;
}

/// @brief プレハブの文書を取り出し、バッチの使い回しか複製かで準備済みの文書を決める。
/// @return 文書の読み込みか階層の検査に失敗したら false。
bool LoadPreparedDocument(PrefabInstantiation& st)
{
    FBZZ_PROFILE_SCOPE("Prefab::LoadDocument");
    const auto& request = st.request;
    st.diskPath = ResolvePrefabAssetPath(request.path);

    // 取り置きは «読むだけ»。振り直しはすべて下の copied 側で行うので共有して問題ない。
    uint64_t revision = 0;
    const toml::table* prefabDoc = request.reviewed ? &request.reviewed->document : CachedPrefabDoc(st.diskPath, &revision);
    if (!prefabDoc) {
        FBZZ_LOG_ERROR("Prefab load failed: %s", st.diskPath.c_str());
        return false;
    }

    // 同じシーンへのバッチ生成なら、前に準備した文書を使い回す。
    st.batch = s_prefabBatch && s_prefabBatch->scene == &st.scene && !request.overrides && !request.preserveGuids
        && !request.reviewed && !request.replacingRoot.IsValid() ? s_prefabBatch : nullptr;
    if (st.batch && st.batch->diskPath == st.diskPath && st.batch->revision == revision) {
        st.preparedDoc = &st.batch->prepared->document;
    } else {
        if (!PrepareLocalDocument(st, *prefabDoc)) {
            return false;
        }
        if (st.batch) {
            StorePreparedDefinition(st, revision);
            st.preparedDoc = &st.batch->prepared->document;
        } else {
            st.preparedDoc = &st.localPrepared;
        }
    }
    // 復元 callback が別の Prefab を再入生成しても、この呼び出しの定義を生かす。
    st.retainedDefinition = st.batch ? st.batch->prepared : nullptr;
    st.prefabObjects = (*st.preparedDoc)["gameobjects"].as_array();
    return true;
}

/// @brief 置き換えの前提 (アセットのルートが 1 つ、空きエンティティ、旧階層の取得) を確かめ、旧階層の識別子を集める。
/// @return 前提を満たさなければ false。
bool CollectReplacementTarget(PrefabInstantiation& st)
{
    const EntityID replacingRoot = st.request.replacingRoot;
    // 置き換えでは、アセットのルートが 1 つだけであることを確かめる。
    if (replacingRoot.IsValid()) {
        std::size_t rootCount = 0;
        for (const auto& item : *st.prefabObjects)
            if ((*item.as_table())["parentInstanceId"].value_or(std::string{}).empty()) {
                ++rootCount;
            }
        if (rootCount != 1) {
            FBZZ_LOG_WARN("Prefab replacement needs a single-root asset: %s", st.diskPath.c_str());
            return false;
        }
    }
    // 生成するオブジェクトの分だけ、空きエンティティがあることを確かめる。
    if (!st.scene.CanCreateGameObjects(st.prefabObjects->size())) {
        FBZZ_LOG_ERROR("Prefab needs %zu free entities before replacing the old hierarchy: %s",
                       st.prefabObjects->size(), st.diskPath.c_str());
        return false;
    }
    // 置き換える旧階層の識別子を集める。
    if (replacingRoot.IsValid()) {
        auto* oldRoot = st.scene.GetGameObject(replacingRoot);
        if (!oldRoot) {
            return false;
        }
        CollectReplacementIdentity(*oldRoot, st.replacedIdentities);
    }
    for (const auto& identity : st.replacedIdentities) {
        st.replacedGuids.insert(identity.guid);
    }
    return true;
}

/// @brief UniqueName が付ける " (1)" の形の連番を外した名前を返す。無ければ、そのまま返す。
std::string_view WithoutNumber(std::string_view name)
{
    const std::size_t open = name.ends_with(')') ? name.rfind(" (") : std::string_view::npos;
    return name.substr(0, open);
}

/// @brief 既存のエンティティと名前の集合を用意する。バッチなら、前の結果を使い回す。
void PrepareSceneNames(PrefabInstantiation& st)
{
    FBZZ_PROFILE_SCOPE("Prefab::PrepareSceneNames");
    auto* batch = st.batch;
    st.reuseScene = batch && batch->sceneReuseAllowed && !st.retainedDefinition->hasScripts;
    st.existingEntities = st.reuseScene ? &batch->existingEntities : &st.localExistingEntities;
    st.usedNames = st.reuseScene ? &batch->usedNames : &st.localUsedNames;
    if (st.reuseScene && batch->scenePrepared) {
        return;
    }
    // UniqueName が調べるのは、プレハブの中の名前と、それに連番を付けた名前だけ。生成のたびに数千個の名前を写さず、関係する名前だけを集める。
    // バッチの索引は次のプレハブでも使うので、全部の名前を保持する。
    std::unordered_set<std::string> prefabNames;
    for (const auto& item : *st.prefabObjects) {
        if (const auto* source = item.as_table()) {
            prefabNames.insert((*source)["name"].value_or(std::string{"GameObject"}));
        }
    }
    const auto isRelevant = [&](const std::string& name) {
        return st.reuseScene || prefabNames.contains(name) || prefabNames.contains(std::string(WithoutNumber(name)));
    };
    st.existingEntities->assign(st.scene.EntitySlotCount(), 0);
    st.usedNames->clear();
    for (auto& gameObject : st.scene.GameObjects()) {
        (*st.existingEntities)[gameObject.GetID().index] = 1;
        if (isRelevant(gameObject.name) && !st.replacedGuids.contains(gameObject.instanceId)) {
            st.usedNames->insert(gameObject.name);
        }
    }
    if (st.reuseScene) {
        batch->scenePrepared = true;
    }
}

/// @brief 旧 GUID ごとの新 GUID と、旧名ごとの一意化した新名の対応表を作る。
void BuildRemapTables(PrefabInstantiation& st)
{
    const auto* preserveGuids = st.request.preserveGuids;
    auto& remap = st.remap;
    for (const auto& item : *st.prefabObjects) {
        const auto* source = item.as_table();
        if (!source) {
            continue;
        }
        const std::string oldName = (*source)["name"].value_or(std::string{"GameObject"});
        const std::string newName = UniqueName(oldName, *st.usedNames,
            st.reuseScene ? &st.batch->nextSuffixes : nullptr);
        remap.nameMap[oldName] = newName;

        const std::string oldGuid = (*source)["instanceId"].value_or(std::string{});
        if (oldGuid.empty()) {
            continue;
        }
        // 作り直しでは «元の実体と同じ guid» を名乗らせる。表に無い分だけ新規採番する。
        std::string newGuid;
        if (preserveGuids != nullptr) {
            const auto preserved = preserveGuids->find(oldGuid);
            if (preserved != preserveGuids->end()) {
                newGuid = preserved->second;
            }
        }
        if (newGuid.empty()) {
            newGuid = util::GenerateUUID();
        }
        remap.guidMap[oldGuid] = newGuid;
        remap.guidToNewName[oldGuid] = newName;
    }
}

/// @brief インスタンス側の override を、GUID / 名前のリマップより前に複製へ流し込む。
/// @note override のパスは transform や各コンポーネントのプロパティで、リマップ対象 (name/parent/*Guid) とは
///       重ならないため、先に当てておけば通常のインスタンス化経路をそのまま通せる。
void ApplyInstanceOverrides(toml::table& copied, const PrefabOverrideSet* overrides, const std::string& oldGuid)
{
    if (overrides == nullptr || oldGuid.empty()) {
        return;
    }
    const auto snapshot = overrides->instanceTables.find(oldGuid);
    if (snapshot == overrides->instanceTables.end()) {
        return;
    }
    for (const PrefabOverride& entry : overrides->entries) {
        if (entry.prefabSourceId != oldGuid) {
            continue;
        }
        if (const toml::node* value = FindNodeAtPath(snapshot->second, entry.path)) {
            SetNodeAtPath(copied, entry.path, *value);
        }
        else {
            RemoveNodeAtPath(copied, entry.path);
        }
    }
}

/// @brief 複製の name / parent / parentInstanceId / instanceId を、新しい実体の値へ振り直す。
/// @note 自身の新名は instanceId から引く (同名オブジェクトでも一意)。guid が無い旧アセットは名前フォールバックに退避する。
/// @note parent 名前フィールドは表示・root 判定用で、実際の親子付けは AppendObjects が parentInstanceId(guid) で行う。
void RemapObjectIdentity(toml::table& copied, const PrefabRemapTables& remap, const std::string& oldName,
    const std::string& oldGuidForName)
{
    const std::string oldParent = copied["parent"].value_or(std::string{});
    const std::string oldParentGuid = copied["parentInstanceId"].value_or(std::string{});

    const std::string newName =
        (!oldGuidForName.empty() && remap.guidToNewName.contains(oldGuidForName))
            ? remap.guidToNewName.at(oldGuidForName)
            : (remap.nameMap.contains(oldName) ? remap.nameMap.at(oldName) : oldName);
    copied.erase("name");
    copied.insert("name", newName);

    copied.erase("parent");
    std::string newParentName;
    if (!oldParentGuid.empty() && remap.guidToNewName.contains(oldParentGuid)) {
        newParentName = remap.guidToNewName.at(oldParentGuid);
    }
    else if (!oldParent.empty() && remap.nameMap.contains(oldParent))
        newParentName = remap.nameMap.at(oldParent);
    copied.insert("parent", newParentName);

    copied.erase("parentInstanceId");
    if (!oldParentGuid.empty() && remap.guidMap.contains(oldParentGuid)) {
        copied.insert("parentInstanceId", remap.guidMap.at(oldParentGuid));
    }
    else {
        copied.insert("parentInstanceId", std::string{});
    }

    // instanceId はインスタンスごとに新規 UUID を割り当てる。重複すると FindByGuid が誤った GO を返す。
    const std::string oldGuid = copied["instanceId"].value_or(std::string{});
    const std::string newGuid = remap.guidMap.contains(oldGuid) ? remap.guidMap.at(oldGuid) : util::GenerateUUID();
    copied.erase("instanceId");
    copied.insert("instanceId", newGuid);
}

/// @brief 表にある文字列キーの値を、対応表の新しい値へ置き換える。無ければ何もしない。
void RemapStringField(toml::table& table, const char* key, const std::unordered_map<std::string, std::string>& mapping)
{
    const std::string old = table[key].value_or(std::string{});
    if (old.empty() || !mapping.contains(old)) {
        return;
    }
    table.erase(key);
    table.insert(key, mapping.at(old));
}

/// @brief IKSolverComponent の targetName / poleName をリマップする。
/// @note 複数インスタンス化で名前が変わる (KneePole_L → (1)) 際に chains の参照を更新しないと別インスタンスの Pole を
///       解決し膝が逆に折れる。プレファブ内部の参照だけ更新し外部参照はそのまま残す。
void RemapIKChainNames(toml::table& copied, const PrefabRemapTables& remap)
{
    auto* ikTable = copied["IKSolverComponent"].as_table();
    auto* chains = ikTable ? (*ikTable)["chains"].as_array() : nullptr;
    if (!chains) {
        return;
    }
    for (auto& chainElement : *chains) {
        auto* chain = chainElement.as_table();
        if (!chain) {
            continue;
        }
        RemapStringField(*chain, "targetName", remap.nameMap);
        RemapStringField(*chain, "poleName", remap.nameMap);
    }
}

/// @brief BoneComponent の skinnedMeshOwner / skinnedMeshOwnerGuid をリマップする。
/// @note 指す SkinnedMeshRenderer の識別子もインスタンス化で変わるため、別インスタンスの SMR を指さないよう更新する。
void RemapBoneOwner(toml::table& copied, const PrefabRemapTables& remap)
{
    auto* boneTable = copied["BoneComponent"].as_table();
    if (!boneTable) {
        return;
    }
    RemapStringField(*boneTable, "skinnedMeshOwner", remap.nameMap);
    RemapStringField(*boneTable, "skinnedMeshOwnerGuid", remap.guidMap);
}

/// @brief 準備済みのオブジェクト 1 つを複製し、override と参照・識別子の振り直しを適用する。
toml::table BuildInstanceObject(const PrefabInstantiation& st, const toml::table& source)
{
    toml::table copied = source;
    const std::string oldName = copied["name"].value_or(std::string{"GameObject"});
    const std::string oldGuidForName = copied["instanceId"].value_or(std::string{});
    ApplyInstanceOverrides(copied, st.request.overrides, oldGuidForName);

    // コンポーネント側の «プレファブ内部を指す guid» を新しい実体へ振り替える。参照キー
    // (targetGuid/poleGuid/skinnedMeshOwnerGuid/skeletonRootGuid や RefField のフィールド名)
    // は際限がないため列挙せず、instanceId と文字列完全一致したものだけを機械的に振り替える。
    // 順序依存: instanceId / parentInstanceId / name / parent の 4 つは直後の識別子処理が
    // 旧値を読んで振り直すため、ここで先に書き換えると «知らない guid» を見て新しい UUID を
    // 作り直し親子が切れる。
    RemapPrefabObjectReferences(copied, st.remap.guidMap);
    RemapObjectIdentity(copied, st.remap, oldName, oldGuidForName);
    RemapIKChainNames(copied, st.remap);
    RemapBoneOwner(copied, st.remap);
    return copied;
}

/// @brief 準備済みの全オブジェクトを振り直した、gameobjects だけを持つ文書を作る。
toml::table BuildInstanceDocument(const PrefabInstantiation& st)
{
    toml::array newObjects;
    for (const auto& item : *st.prefabObjects) {
        const auto* source = item.as_table();
        if (!source) {
            continue;
        }
        newObjects.push_back(BuildInstanceObject(st, *source));
    }
    toml::table doc;
    doc.insert("gameobjects", std::move(newObjects));
    return doc;
}

/// @brief 追加に失敗したとき、追加済みのエンティティを破棄し、旧階層の識別子を戻す。
void RollBackFailedAppend(PrefabInstantiation& st)
{
    std::vector<EntityID> addedEntities;
    for (auto& object : st.scene.GameObjects())
        if (object.GetID().index >= st.existingEntities->size() || !(*st.existingEntities)[object.GetID().index]) {
            addedEntities.push_back(object.GetID());
        }
    st.scene.DestroyGameObjects(addedEntities);
    for (const auto& identity : st.replacedIdentities)
        if (auto* object = st.scene.GetGameObject(identity.entity)) {
            object->instanceId = identity.guid;
            object->name = identity.name;
        }
    st.request.outRootEntities.clear();
    if (st.batch) {
        st.batch->scenePrepared = false;
        st.batch->nextSuffixes.clear();
    }
}

/// @brief 旧階層の識別子を退避し、新しい階層をシーンへ追加する。旧階層は追加が成功するまで生かす。
/// @return 追加に失敗したら、巻き戻して false。
bool AppendInstanceHierarchy(PrefabInstantiation& st, const toml::table& doc)
{
    FBZZ_PROFILE_SCOPE("Prefab::AppendHierarchy");
    for (const auto& identity : st.replacedIdentities) {
        if (auto* object = st.scene.GetGameObject(identity.entity)) {
            object->instanceId = util::GenerateUUID();
            object->name = "__PrefabReplacement_" + object->instanceId;
        }
    }
    if (scene_codec::AppendDecodedObjects(st.scene, doc, st.scene.GetResourceManager(), st.request.outRootEntities)) {
        return true;
    }
    RollBackFailedAppend(st);
    return false;
}

/// @brief この生成で作った GameObject を、instanceId から引く索引。
/// @note Scene::FindByGuid は全オブジェクトを先頭から比べる。数千個の場面で、作った個数だけ繰り返すと数 ms かかり、走行中の生成で画面が止まる。
class CreatedObjects {
public:
    /// @param[in] scene 生成先のシーン。
    /// @param[in] roots この生成で作ったルート。子孫まで索引に入れる。
    CreatedObjects(Scene& scene, std::span<const EntityID> roots) : m_scene(scene)
    {
        std::vector<GameObject*> pending;
        for (const EntityID root : roots) {
            pending.push_back(scene.GetGameObject(root));
        }
        while (!pending.empty()) {
            GameObject* object = pending.back();
            pending.pop_back();
            if (!object) {
                continue;
            }
            m_objects.emplace(object->instanceId, object);
            for (int child = 0; child < object->GetChildCount(); ++child) {
                pending.push_back(object->GetChild(child));
            }
        }
    }

    /// @brief instanceId の GameObject を返す。この生成で作った物でなければ、シーン全体から探す。
    [[nodiscard]] GameObject* Find(const std::string& guid) const
    {
        const auto it = m_objects.find(guid);
        return it != m_objects.end() ? it->second : m_scene.FindByGuid(guid);
    }

private:
    Scene& m_scene; ///< 生成先のシーン。
    std::unordered_map<std::string, GameObject*> m_objects; ///< この生成で作った GameObject。
};

/// @brief SkinnedMeshRenderer の共有スケルトンを、本 Scene の識別子で解決し直す。
/// @note 一時 Scene に存在しない共有スケルトンは、本 Scene の GUID か名前から引く。
void ResolveSkinnedMeshReferences(Scene& scene, const CreatedObjects& created, const toml::table& objectTable, const toml::table& skinTable)
{
    const std::string ownerGuid = objectTable["instanceId"].value_or(std::string{});
    auto* owner = created.Find(ownerGuid);
    auto* skin = owner ? owner->GetComponent<SkinnedMeshRenderer>() : nullptr;
    if (!skin) {
        return;
    }
    const std::string rootGuid = skinTable["skeletonRootGuid"].value_or(std::string{});
    const std::string rootName = skinTable["skeletonRootName"].value_or(std::string{});
    auto* skeletonRoot = rootGuid.empty() ? nullptr : created.Find(rootGuid);
    if (!skeletonRoot && !rootName.empty()) {
        skeletonRoot = scene.Find(rootName);
    }
    skin->skeletonRootEntity = skeletonRoot ? skeletonRoot->GetID() : EntityID::INVALID;
    // nodeEntities は SyncBoneHierarchy が nodeIndex から再構築する。
    skin->nodeEntities.clear();
}

/// @brief ボーンのスキンメッシュの持ち主を、GUID か名前から探して結び付ける。
void ResolveBoneOwnerReference(Scene& scene, const CreatedObjects& created, const toml::table& objectTable, const toml::table& boneTable)
{
    // ボーンのオブジェクトを、GUID か名前から探す。
    const std::string boneGuid = objectTable["instanceId"].value_or(std::string{});
    const std::string boneName = objectTable["name"].value_or(std::string{});
    GameObject* boneObject = !boneGuid.empty() ? created.Find(boneGuid) : nullptr;
    if (!boneObject && !boneName.empty()) {
        boneObject = scene.Find(boneName);
    }
    if (!boneObject) {
        return;
    }
    auto* bone = boneObject->GetComponent<BoneComponent>();
    if (!bone) {
        return;
    }

    // スキンメッシュの持ち主を、GUID か名前から探して、ボーンへ結び付ける。
    const std::string ownerGuid = boneTable["skinnedMeshOwnerGuid"].value_or(std::string{});
    const std::string ownerName = boneTable["skinnedMeshOwner"].value_or(std::string{});
    GameObject* owner = !ownerGuid.empty() ? created.Find(ownerGuid) : nullptr;
    if (!owner && !ownerName.empty()) {
        owner = scene.Find(ownerName);
    }
    if (owner) {
        bone->skinnedMeshEntity = owner->GetID();
    }
}

/// @brief 生成した文書のスキンメッシュとボーンの参照を、本 Scene のエンティティへ張り直す。
void ResolveSkinAndBoneReferences(Scene& scene, const CreatedObjects& created, const toml::table& doc)
{
    const auto* objects = doc["gameobjects"].as_array();
    if (!objects) {
        return;
    }
    for (const auto& item : *objects) {
        const auto* objectTable = item.as_table();
        if (!objectTable) {
            continue;
        }
        if (const auto* skinTable = (*objectTable)["SkinnedMeshRenderer"].as_table()) {
            ResolveSkinnedMeshReferences(scene, created, *objectTable, *skinTable);
        }
        if (const auto* boneTable = (*objectTable)["BoneComponent"].as_table()) {
            ResolveBoneOwnerReference(scene, created, *objectTable, *boneTable);
        }
    }
}

/// @brief 補完コピーしたコンポーネント内の EntityID 参照を、現在の Scene の EntityID へ張り直す。
/// @note 一時 Scene からコピーした EntityID は一時 Scene の値を指すため、GUID / 名前を正として再解決する。
void ResolveInstanceReferences(PrefabInstantiation& st, const CreatedObjects& created, Scene& prefabScene, const toml::table& doc)
{
    Scene& scene = st.scene;
    std::vector<std::pair<EntityID, EntityID>> preparedEntities;
    for (auto& sourceObject : prefabScene.GameObjects()) {
        if (auto* target = created.Find(sourceObject.instanceId)) {
            preparedEntities.emplace_back(sourceObject.GetID(), target->GetID());
        }
    }
    if (st.reuseScene)
        for (const auto& [source, live] : preparedEntities) {
            (void)source;
            if (live.index >= st.existingEntities->size()) {
                st.existingEntities->resize(static_cast<size_t>(live.index) + 1);
            }
            (*st.existingEntities)[live.index] = 1;
        }
    CopyPreparedPrefabComponents(prefabScene, scene, preparedEntities);

    for (const auto& [prepared, live] : preparedEntities) {
        (void)prepared;
        auto& target = *scene.GetGameObject(live);
        if (auto* grid = target.GetComponent<TerrainGridComponent>()) {
            grid->ResolveFromScene(scene);
        }

        auto* ik = target.GetComponent<IKSolverComponent>();
        if (ik == nullptr) {
            continue;
        }
        ResolveIKTargetReferences(scene, *ik);
    }
    ResolveSkinAndBoneReferences(scene, created, doc);
}

/// @brief 生成したルートへ元のプレハブの出どころを記録し、置き換えでは旧エンティティへの参照を付け替える。
void FinishInstantiation(PrefabInstantiation& st, const CreatedObjects& created)
{
    Scene& scene = st.scene;
    const auto& outRoots = st.request.outRootEntities;
    // 生成したルートへ、元のプレハブのパスとスナップショットを記録する。
    const std::string sourceReference = CanonicalPrefabAssetRef(st.diskPath);
    for (const EntityID id : outRoots) {
        if (auto* gameObject = scene.GetGameObject(id)) {
            gameObject->prefabAssetPath = sourceReference;
            gameObject->prefabSourceSnapshot = st.SourceSnapshot();
        }
    }

    // プロパティ単位の差分を後から計算できるよう、階層内の全 GO へ
    // 「プレファブ側のどのオブジェクト由来か」を刻む。instanceId は毎回振り直されるため、
    // これが無いとインスタンスとアセットを対応付ける手段が無い。
    for (const auto& [sourceGuid, newGuid] : st.remap.guidMap) {
        if (auto* gameObject = created.Find(newGuid)) {
            gameObject->prefabSourceId = sourceGuid;
        }
    }

    // 置き換えでは、旧エンティティへの参照を、新しいエンティティへ付け替える。
    if (st.request.replacingRoot.IsValid()) {
        std::vector<std::pair<EntityID, EntityID>> remappedEntities;
        for (const auto& identity : st.replacedIdentities)
            if (auto* replacement = scene.FindByGuid(identity.guid)) {
                remappedEntities.emplace_back(identity.entity, replacement->GetID());
            }
            else {
                remappedEntities.emplace_back(identity.entity, EntityID::INVALID);
            }
        RemapScenePrefabEntityReferences(scene, remappedEntities);
        scene.DestroyGameObject(st.request.replacingRoot);
    }

    for (const auto id : outRoots)
        if (auto* root = scene.GetGameObject(id)) {
            FlushWorldTransforms(*root);
        }
}

/// @brief プレハブの文書を振り直してシーンへ展開する。置き換えでは旧階層を、追加が成功してから破棄する。
/// @return 生成したルートが 1 つ以上あれば true。
bool InstantiatePrefabAssetImpl(const PrefabInstantiateRequest& request)
{
    FBZZ_PROFILE_SCOPE("Prefab::Instantiate");
    request.outRootEntities.clear();
    if (request.overrides && request.overrides->hasStructuralOverrides) {
        FBZZ_LOG_WARN("Prefab preserve refresh refused local hierarchy changes");
        return false;
    }
    PrefabInstantiation st(request);
    if (!LoadPreparedDocument(st) || !CollectReplacementTarget(st)) {
        return false;
    }
    PrepareSceneNames(st);
    BuildRemapTables(st);

    toml::table doc = BuildInstanceDocument(st);
    scene_codec::DecodeSceneAssetRefs(doc);

    // 全コンポーネントの復元まで済ませ、旧階層は追加が成功するまで生かす。
    auto prefabScene = [&] {
        FBZZ_PROFILE_SCOPE("Prefab::LoadTemporaryScene");
        return scene_codec::RestoreDecodedScene(doc, st.scene.GetResourceManager(), st.diskPath);
    }();
    if (!prefabScene || prefabScene->GameObjectCount() != st.prefabObjects->size()) {
        return false;
    }
    if (!AppendInstanceHierarchy(st, doc)) {
        return false;
    }
    const CreatedObjects created(st.scene, request.outRootEntities);
    ResolveInstanceReferences(st, created, *prefabScene, doc);
    FinishInstantiation(st, created);
    FBZZ_LOG_INFO("Instantiated prefab: %s", st.diskPath.c_str());
    return !request.outRootEntities.empty();
}

} // namespace

bool InstantiatePrefabAsset(Scene& scene, const std::string& path,
                            std::vector<EntityID>& outRootEntities,
                            const PrefabOverrideSet* overrides,
                            const std::unordered_map<std::string, std::string>* preserveGuids)
{
    return InstantiatePrefabAssetImpl({scene, path, outRootEntities, overrides, preserveGuids});
}

bool ReplacePrefabInstanceAsset(Scene& scene, EntityID rootEntity,
                                 const std::string& reference,
                                 std::vector<EntityID>& outRootEntities,
                                 const PrefabOverrideSet* overrides)
{
    outRootEntities.clear();
    auto* root = scene.GetGameObject(rootEntity);
    if (!root) {
        return false;
    }
    std::vector<SavedPrefabIdentity> identities;
    CollectReplacementIdentity(*root, identities);
    std::unordered_map<std::string, std::string> preserveGuids;
    for (const auto& identity : identities)
        if (auto* object = scene.GetGameObject(identity.entity); object && !object->prefabSourceId.empty()) {
            preserveGuids.emplace(object->prefabSourceId, identity.guid);
        }
    return InstantiatePrefabAssetImpl({scene, reference, outRootEntities, overrides, &preserveGuids, rootEntity});
}

bool ReplacePrefabInstanceDocument(Scene& scene, EntityID rootEntity,
                                    const std::string& reference,
                                    const ReviewedPrefabDocument& reviewed,
                                    const std::unordered_map<std::string, std::string>& preserveGuids,
                                    std::vector<EntityID>& outRootEntities)
{
    outRootEntities.clear();
    auto* root = scene.GetGameObject(rootEntity);
    if (!root || reference.empty() || reviewed.sourceSnapshot.empty()) {
        return false;
    }
    const auto parsedBaseline = toml::parse(reviewed.sourceSnapshot);
    if (!parsedBaseline || !parsedBaseline.table()["gameobjects"].as_array()) {
        return false;
    }
    std::vector<SavedPrefabIdentity> identities;
    CollectReplacementIdentity(*root, identities);
    std::unordered_set<std::string> ownedGuids;
    for (const auto& identity : identities) {
        ownedGuids.insert(identity.guid);
    }
    std::unordered_set<std::string> usedGuids;
    for (const auto& [sourceId, guid] : preserveGuids) {
        if (sourceId.empty() || guid.empty() || !usedGuids.insert(guid).second) {
            return false;
        }
        if (scene.FindByGuid(guid) && !ownedGuids.contains(guid)) {
            return false;
        }
    }
    return InstantiatePrefabAssetImpl({scene, reference, outRootEntities, nullptr, &preserveGuids, rootEntity, &reviewed});
}

} // namespace fbzz::scene
