/// @file    WorldPartition.cpp
/// @brief   検証済みセル階層を上限付きの CPU ジョブで読み込み、メインスレッドで常駐状態を切り替える。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#include <Engine/Scene/World/WorldPartition.hpp>
#include <Engine/Scene/Components/World/WorldPartitionComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/SceneForest.hpp>
#include <Engine/Scene/Serialization/SceneAssetReferences.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Streaming/AssetLeaseSet.hpp>
#include <Engine/Asset/Streaming/CellAssetStreaming.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::scene {
namespace {

/// @note 地形ベイクの出力は静的な葉だけ。スクリプトを持つ所有オブジェクトはセル切り替え後も稼働させる。
bool CanRetireAuthoredSource(GameObject& object)
{
    return !object.GetComponent<CameraComponent>() && !object.GetComponent<WorldPartitionComponent>()
        && !object.GetComponent<ScriptComponent>()
        && (!object.GetComponent<TerrainComponent>() || object.GetChildCount() == 0);
}

std::string FoldPath(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool Inside(const std::filesystem::path& root, const std::filesystem::path& path)
{
    auto r = root.begin(), p = path.begin();
    for (; r != root.end(); ++r, ++p)
        if (p == path.end() || FoldPath(util::path_util::ToUtf8(*r)) != FoldPath(util::path_util::ToUtf8(*p))) {
            return false;
        }
    return true;
}

bool ResolvePayload(const std::string& projectRoot, const std::string& relative, std::string& out, std::string& diagnostic)
{
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(projectRoot)), error);
    if (error) {
        diagnostic = "Cannot resolve project Assets root";
        return false;
    }
    const auto path = std::filesystem::weakly_canonical(util::path_util::FromUtf8(projectRoot) / util::path_util::FromUtf8(relative), error);
    if (error || !Inside(root, path) || root == path) {
        diagnostic = "Cell payload escapes project Assets: " + relative;
        return false;
    }
    out = util::path_util::ToUtf8(path);
    return true;
}

bool ReadBounded(const std::string& path, uint64_t limit, const std::atomic<bool>& canceled, std::string& out, std::string& diagnostic)
{
    // セルのファイルを上限バイト数つきで読む。
    // 呼ばれるスレッド: TaskSystem などのワーカー (SubmitCell / SubmitSourcePreflight / 地形の読み込みジョブの中)。メインスレッドを止めずにディスク読み込みをするためのもの。
    // 他のスレッドと共有するのは canceled フラグだけ (メインスレッドが立て、ここで読む)。読んだ結果は out / diagnostic (ワーカーのローカルな Completion の中身) に書くので、ロックは要らない。
    // 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、少なくとも 1 つが書き込みであること。C++ では未定義動作になる。
    // 読み始める前の中止確認。メインスレッドの Cancel が立てる。
    // フラグは「もう要らない」という合図だけを運び、前後で他のデータを受け渡さないので memory_order_relaxed (原子性だけ必要) で足りる。
    // 気付くのが少し遅れても、無駄に 1 回読むだけで害は無い。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    if (canceled.load(std::memory_order_relaxed)) {
        return false;
    }
    std::ifstream file(util::path_util::FromUtf8(path), std::ios::binary | std::ios::ate);
    if (!file) {
        diagnostic = "Cannot open cell payload: " + path;
        return false;
    }
    const auto size = file.tellg();
    if (size <= 0 || static_cast<uint64_t>(size) > limit || static_cast<uint64_t>(size) > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)())) {
        diagnostic = "Cell payload is empty or exceeds maxCellBytes: " + path;
        return false;
    }
    std::string text(static_cast<size_t>(size), '\0');
    file.seekg(0);
    file.read(text.data(), static_cast<std::streamsize>(size));
    if (!file || file.peek() != std::char_traits<char>::eof()) {
        diagnostic = "Cell payload changed or could not be read completely: " + path;
        return false;
    }
    // 読み終えた後の確認。読んでいる間に中止されていたら、結果を out に入れずに捨てる。ここで out を書かないので、中止後に完了キューへ積まれる結果が、重い中身を持たずに済む。
    if (canceled.load(std::memory_order_relaxed)) {
        return false;
    }
    out = std::move(text);
    return true;
}

/// @note 検証は値だけの文書を対象に行う。コンポーネントの構築とアセットや GUID の解決はメインスレッドで行う。
bool ValidateDocument(const std::string& text, std::vector<std::string>& ids, std::string& diagnostic)
{
    // 文書の検証。ワーカーから呼ばれる。text は値として渡された文字列だけを読み、Scene やアセットデータベースなど、メインスレッドが持つ状態には触れない。だからロック無しでワーカーに置ける。
    return ValidateSceneForestDocument(text, ids, diagnostic);
}

std::string ChannelName(const std::string& name)
{
    if (name == "Texture" || name == "TextureAsset") {
        return std::string(asset::AssetStreamTypeName<asset::TextureAsset>());
    }
    if (name == "Model") {
        return std::string(asset::AssetStreamTypeName<asset::Model>());
    }
    if (name == "ModelAsset") {
        return std::string(asset::AssetStreamTypeName<asset::ModelAsset>());
    }
    if (name == "Material" || name == "MaterialAsset") {
        return std::string(asset::AssetStreamTypeName<asset::MaterialAsset>());
    }
    if (name == "MeshInstances" || name == "MeshInstancesAsset") {
        return std::string(asset::AssetStreamTypeName<asset::MeshInstancesAsset>());
    }
    return name;
}

std::string StripMeshIndex(const std::string& path, size_t& index)
{
    index = 0;
    const auto colon = path.find_last_of(':');
    const auto dot = path.find_last_of('.');
    if (colon == std::string::npos || dot == std::string::npos || colon < dot || colon + 1 == path.size()) {
        return path;
    }
    size_t value = 0;
    for (size_t i = colon + 1; i < path.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(path[i]))) {
            return path;
        }
        const auto digit = static_cast<size_t>(path[i] - '0');
        if (value > (static_cast<size_t>((std::numeric_limits<int>::max)()) - digit) / 10) {
            return {};
        }
        value = value * 10 + digit;
    }
    index = value;
    return path.substr(0, colon);
}

void BindResidentMeshes(Scene& scene, const std::vector<EntityID>& owners, asset::AssetStreamer& streamer, renderer::ResourceManager* resources)
{
    for (const auto id : owners) {
        auto* mesh = scene.GetComponent<MeshRenderer>(id);
        if (!mesh || mesh->meshPath.empty()) {
            continue;
        }
        if (mesh->meshPath.starts_with("primitive:")) {
            if (resources) {
                mesh->mesh = ResolveMeshPath(mesh->meshPath, *resources);
            }
            continue;
        }
        size_t index = 0;
        const auto reference = StripMeshIndex(mesh->meshPath, index);
        if (reference.empty()) {
            continue;
        }
        const auto key = asset::AssetManager::CanonicalKey(reference);
        const auto& cache = asset::AssetStore<asset::Model>::Get().cache;
        const auto found = cache.find(key);
        auto* model = found == cache.end() ? nullptr : streamer.TryGet(found->second);
        mesh->mesh = model && index < model->meshes.size() ? model->meshes[index].get() : nullptr;
    }
}

using ServiceMap = std::unordered_map<const Scene*, std::shared_ptr<WorldPartitionRuntime>>;
ServiceMap& Services()
{
    static ServiceMap services;
    return services;
}
std::unordered_map<const Scene*, WorldPartitionRuntime*>& Owners()
{
    static std::unordered_map<const Scene*, WorldPartitionRuntime*> owners;
    return owners;
}
std::shared_ptr<WorldPartitionRuntime> RetainService(const WorldPartitionRuntime* runtime)
{
    for (const auto& [scene, service] : Services()) {
        (void)scene;
        if (service.get() == runtime) {
            return service;
        }
    }
    return {};
}
}

bool ValidateWorldPartitionSettings(const WorldPartitionSettings& settings, std::string& diagnostic)
{
    if (!std::isfinite(settings.nearDistance) || !std::isfinite(settings.hlodDistance) || !std::isfinite(settings.hysteresis)
        || settings.nearDistance < 0 || settings.hlodDistance < settings.nearDistance || settings.hysteresis < 0
        || settings.hysteresis > settings.nearDistance || settings.hysteresis * 2 > settings.hlodDistance - settings.nearDistance) {
        diagnostic = "Streaming distances must be finite, ordered and leave room for hysteresis";
        return false;
    }
    // ストリーミングで同時に処理するジョブと、一度に公開する件数を制限する。
    constexpr char INVALID_BUDGET[] = "Invalid world streaming job, publication or memory budget";
    if (settings.maxConcurrentLoads == 0 || settings.maxConcurrentLoads > 32
        || settings.maxPublishesPerFrame == 0 || settings.maxPublishesPerFrame > 64) {
        diagnostic = INVALID_BUDGET;
        return false;
    }

    // 常駐セル数に加え、セル単位と全体にメモリ予算が必要。
    if (settings.maxResidentCells == 0 || settings.maxResidentCells > 65536
        || settings.maxCellBytes == 0 || settings.maxCellBytes > 1024ull * 1024ull * 1024ull
        || settings.maxResidentBytes == 0) {
        diagnostic = INVALID_BUDGET;
        return false;
    }

    diagnostic.clear();
    return true;
}

const char* WorldCellRepresentationName(WorldCellRepresentation representation)
{
    switch (representation) {
    case WorldCellRepresentation::NEAR:
        return "near";
    case WorldCellRepresentation::HLOD:
        return "hlod";
    default:
        return "unloaded";
    }
}
const char* WorldCellLoadStateName(WorldCellLoadState state)
{
    switch (state) {
    case WorldCellLoadState::QUEUED:
        return "queued";
    case WorldCellLoadState::READING:
        return "reading";
    case WorldCellLoadState::WAITING_ASSETS:
        return "waiting_assets";
    case WorldCellLoadState::RESIDENT:
        return "resident";
    case WorldCellLoadState::FAILED:
        return "failed";
    default:
        return "unloaded";
    }
}

struct WorldPartitionRuntime::Impl {
    /// ジョブごとの取り消し券。メインスレッドが保持し、ジョブ (ワーカー) のラムダも shared_ptr で持つ。
    /// canceled はメインスレッドが true にし、ワーカーが読む。どちらが先に手放しても、券が生きている間は参照先が消えない (shared_ptr の寿命管理)。
    struct Ticket {
        std::atomic<bool> canceled{false};
    };
    /// ワーカーからメインスレッドへ返す 1 件の結果。投入時の世代 (epoch) と試行番号 (attempt) を持ち帰り、メインスレッドが「古い結果か」を照合する。
    /// ワーカーが作り終えた後は、メインスレッドだけが持つ (Completions を経由して受け渡される)。
    struct Completion {
        uint64_t epoch = 0, attempt = 0;
        size_t cell = 0;
        bool sourcePreflight = false;
        std::string text, diagnostic;
        std::vector<std::string> objectIds;
        std::vector<std::pair<size_t, std::string>> terrainReferences;
        std::vector<std::string> instanceReferences;
    };
    /// ワーカーとメインスレッドの共有物。mutex が pending を守る。
    /// ワーカーは push (PushCompletion)、メインスレッドは swap で丸ごと取り出す (Drain)。どちらも短いロックで済む。
    struct Completions {
        std::mutex mutex;
        std::vector<Completion> pending;
    };
    struct Cell {
        WorldPartitionCell spec;
        WorldCellRepresentation desired = WorldCellRepresentation::UNLOADED, resident = WorldCellRepresentation::UNLOADED;
        WorldCellLoadState state = WorldCellLoadState::UNLOADED;
        std::optional<WorldCellRepresentation> overrideRepresentation;
        uint64_t attempt = 0, bytes = 0;
        std::shared_ptr<Ticket> ticket;
        std::vector<EntityID> roots, entities;
        asset::AssetLeaseSet leases, pendingLeases;
        std::string pendingText, pendingPath, diagnostic;
        std::vector<std::string> instanceReferences, pendingInstanceReferences;
        WorldCellRepresentation pendingRepresentation = WorldCellRepresentation::UNLOADED;
        bool quarantined = false;
    };
    JobExecutor executor; ///< ジョブ (読み込み・検証) を別スレッドで走らせる関数。メインスレッドが呼び、渡した関数は TaskSystem のワーカーで実行される。
    asset::AssetStreamer* streamer;
    std::shared_ptr<Completions> completions = std::make_shared<Completions>(); ///< ワーカーからの完了結果のキュー。shared_ptr にして各ジョブも持たせ、WorldPartitionRuntime が先に破棄されても、走っているジョブが解放済みのキューへ積まないようにする。
    Scene* scene = nullptr;
    uint64_t generation = 0, epoch = 1, stale = 0;
    uint32_t jobs = 0; ///< ワーカーで実行中のジョブ数。メインスレッドだけが触る (投入で増やし、Drain で減らす) ので atomic ではない。maxConcurrentLoads で同時数を抑える。
    WorldPartitionManifest manifest;
    WorldPartitionSettings settings;
    std::string projectRoot, manifestPath, diagnostic;
    math::Vector3 source{};
    std::vector<Cell> cells;
    std::map<WorldCellId, size_t> index;
    std::shared_ptr<Ticket> sourceTicket; ///< ソース事前確認ジョブの取り消し券。メインスレッドが持ち、ジョブも shared_ptr で共有する。
    bool sourcePending = false, sourcesReady = true, hostDiagnostic = false;
    bool inUpdate = false, inReset = false, resetRequested = false;
    std::unordered_set<std::string> retiredSources;
    const Scene* retiredScene = nullptr;
    uint64_t retiredGeneration = 0;
    std::unordered_map<std::string, EntityID> sourcesToRetire;

    Impl(JobExecutor jobsExecutor, asset::AssetStreamer* assets) : executor(std::move(jobsExecutor)), streamer(assets ? assets : &asset::AssetStreamer::Engine())
    {
        if (!executor) executor = [](std::function<void()> job) {
            if (TaskSystem::WorkerCount() > 0) {
                (void)TaskSystem::Submit(std::move(job));
            }
            else {
                job();
            }
        };
    }
    bool Live() const { return scene && !resetRequested && scene->GetRenderSceneGeneration() == generation; }
    uint64_t ResidentBytes() const
    {
        uint64_t bytes = 0;
        for (const auto& cell : cells) {
            bytes += cell.bytes;
        }
        return bytes;
    }
    void EvictPlacements(const std::string& reference)
    {
        (void)streamer->EvictUnusedRaw(asset::AssetStreamTypeName<asset::MeshInstancesAsset>(), reference);
    }
    void Cancel(Cell& cell)
    {
        // セルの読み込みを取り消す。呼ばれるスレッド: メインスレッドのみ (セルの状態はメインスレッドしか触らない)。
        // 走っているワーカーは止められない。そこで (1) 券の canceled を立て、ワーカーが読み込みの途中で気付いて早く終わるようにし、(2) attempt を進めて、遅れて戻る結果を CompleteCellRead が「古い試行」として捨てるようにする。
        // ワーカーは自分の券 (shared_ptr) を持つので、ここで cell.ticket を reset しても、ワーカーが解放済みの券を読むことは無い。
        if (cell.ticket) {
            // 取り消しの合図を立てる。ワーカー側は ReadBounded などで relaxed に読む。合図だけを運ぶので relaxed で足りる (他のデータの受け渡しは完了キューの mutex が担う)。
            cell.ticket->canceled.store(true, std::memory_order_relaxed);
        }
        cell.ticket.reset();
        ++cell.attempt;
        std::string{}.swap(cell.pendingText);
        cell.pendingPath.clear();
        if (!cell.quarantined) {
            cell.pendingLeases.Release();
            for (const auto& reference : cell.pendingInstanceReferences) {
                EvictPlacements(reference);
            }
            cell.pendingInstanceReferences.clear();
        }
        cell.pendingRepresentation = WorldCellRepresentation::UNLOADED;
    }
    bool Unload(Cell& cell)
    {
        Cancel(cell);
        if (Live() && !scene->DestroyOwnedGameObjects(cell.entities)) {
            cell.state = WorldCellLoadState::FAILED;
            cell.diagnostic = "Cell unload refused: a nonowned descendant is attached; detach it before unloading";
            return false;
        }
        std::vector<EntityID>{}.swap(cell.roots);
        std::vector<EntityID>{}.swap(cell.entities);
        cell.bytes = 0;
        cell.resident = WorldCellRepresentation::UNLOADED;
        cell.state = WorldCellLoadState::UNLOADED;
        cell.diagnostic.clear();
        cell.leases.Release();
        for (const auto& reference : cell.instanceReferences) {
            EvictPlacements(reference);
        }
        cell.instanceReferences.clear();
        cell.quarantined = false;
        cell.pendingLeases.Release();
        for (const auto& reference : cell.pendingInstanceReferences) {
            EvictPlacements(reference);
        }
        cell.pendingInstanceReferences.clear();
        return true;
    }
    bool SourceClosure(std::string& error)
    {
        if (!Live()) {
            error = "Source Scene generation changed";
            return false;
        }
        for (const auto& [guid, identity] : sourcesToRetire) {
            auto* owner = scene->GetGameObject(identity);
            if (!owner || owner->instanceId != guid) {
                error = "Authored source changed during streaming preflight: " + guid;
                return false;
            }
            if (!CanRetireAuthoredSource(*owner)) {
                error = "Authored streaming sources cannot include a camera, partition manager, script or non-leaf terrain";
                return false;
            }
            for (int i = 0; i < owner->GetChildCount(); ++i) {
                const auto* object = owner->GetChild(i);
                if (object && !sourcesToRetire.contains(object->instanceId)) {
                    error = "Authored source forest contains an unbaked child";
                    return false;
                }
            }
        }
        return true;
    }
    void SubmitSourcePreflight()
    {
        // ソースの事前確認 (すべての near ペイロードを読み、全オブジェクト ID の重複や不足を調べる) をワーカーへ投げる。
        // 呼ばれるスレッド: メインスレッドのみ。ワーカーへ渡す物はすべてここで値にコピーし (paths・expected・各上限)、ワーカーは Impl のメンバーに触らない。
        // 結果は完了キューへ積まれ、メインスレッドの Drain が CompleteSourcePreflight へ渡す。同時に走るジョブの数は jobs で数える。
        auto ticket = std::make_shared<Ticket>();
        sourceTicket = ticket;
        sourcePending = true;
        ++jobs;
        auto queue = completions;
        const auto revision = epoch;
        const auto maximum = settings.maxCellBytes, identityBudget = settings.maxResidentBytes;
        std::vector<std::string> paths;
        for (const auto& cell : cells) {
            std::string path, error;
            if (ResolvePayload(projectRoot, cell.spec.nearPath, path, error)) {
                paths.push_back(std::move(path));
            } else {
                diagnostic = error;
                sourcesReady = false;
                sourcePending = false;
                --jobs;
                return;
            }
        }
        const auto expected = manifest.sourceInstanceIds;
        // ここから先のラムダがワーカーで走る。持つのは値と shared_ptr (ticket・queue) だけで、this を捕まえない。
        // this を持たないのが要点。ジョブが走る間にメインスレッドが WorldPartitionRuntime を破棄・Reset しても、ワーカーが解放済みのメモリを読むことは無い (ticket と queue は shared_ptr が生かす)。
        // paths と expected は move / コピー済みで、メインスレッドはこれらをもう触らない。
        executor([ticket, queue, revision, maximum, identityBudget, paths = std::move(paths), expected] {
            Completion result;
            result.epoch = revision;
            result.sourcePreflight = true;
            std::unordered_set<std::string> all;
            uint64_t identityBytes = 0;
            for (const auto& path : paths) {
                std::string text;
                std::vector<std::string> ids;
                if (!ReadBounded(path, maximum, ticket->canceled, text, result.diagnostic) || !ValidateDocument(text, ids, result.diagnostic)) {
                    break;
                }
                for (auto& id : ids) {
                    const auto bytes = static_cast<uint64_t>(id.size()) * 2 + 192;
                    if (bytes > identityBudget || identityBytes > identityBudget - bytes) {
                        result.diagnostic = "Source identity preflight exceeds world resident byte budget";
                        break;
                    }
                    if (!all.insert(id).second) {
                        result.diagnostic = "Near payloads contain duplicate global instanceId: " + id;
                        break;
                    }
                    identityBytes += bytes;
                }
                if (!result.diagnostic.empty()) {
                    break;
                }
            }
            if (result.diagnostic.empty() && !ticket->canceled.load(std::memory_order_relaxed)) {
                for (const auto& id : expected) {
                    if (!all.contains(id)) {
                        result.diagnostic = "Baked source is missing from near payloads: " + id;
                        break;
                    }
                }
                if (result.diagnostic.empty()) {
                    result.objectIds.assign(all.begin(), all.end());
                }
            }
            // 結果を完了キューへ積んで、ワーカーの仕事は終わり。積んだ後、result はメインスレッドの持ち物 (ワーカーはもう触らない)。
            PushCompletion(*queue, *ticket, std::move(result));
        });
    }
    /// @note 参照はワーカーで取り出す。パスの解決は所有スレッドが現在のアセットデータベースに対して行う。
    static void CollectCellInputs(Completion& result)
    {
        // セルの文書から、地形・配置アセットの参照を取り出す。ワーカーで走る。result はこのワーカーのローカルな物で、ほかのスレッドと共有しない。
        const auto document = toml::parse(result.text);
        const auto* objects = document ? document.table()["gameobjects"].as_array() : nullptr;
        if (!objects) {
            return;
        }
        for (size_t index = 0; index < objects->size(); ++index) {
            const auto* object = (*objects)[index].as_table();
            if (!object) {
                continue;
            }
            if (const auto* terrain = (*object)["TerrainComponent"].as_table(); terrain && !terrain->contains("inlineData")) {
                auto reference = (*terrain)["terrainAssetPath"].value_or(std::string{});
                if (!reference.empty()) {
                    result.terrainReferences.emplace_back(index, std::move(reference));
                }
            }
            if (const auto* instances = (*object)["InstancedMeshComponent"].as_table()) {
                auto reference = (*instances)["instanceSetRef"].value_or(std::string{});
                if (!reference.empty()) {
                    result.instanceReferences.push_back(std::move(reference));
                }
            }
        }
    }
    void SubmitCell(size_t cellIndex)
    {
        // 1 つのセルのペイロードを読むジョブをワーカーへ投げる。
        // 呼ばれるスレッド: メインスレッドのみ (Update の中)。セルの状態 (cell.state / attempt / ticket) はメインスレッドだけが書く。
        // attempt を進めてからジョブへ渡す。ジョブが戻ったとき、attempt が今のセルの値と違えば、その間に取り消された古い結果として捨てられる。
        auto& cell = cells[cellIndex];
        const auto& path = cell.desired == WorldCellRepresentation::NEAR ? cell.spec.nearPath : cell.spec.hlodPath;
        std::string resolved;
        if (!ResolvePayload(projectRoot, path, resolved, cell.diagnostic)) {
            cell.state = WorldCellLoadState::FAILED;
            return;
        }
        cell.pendingRepresentation = cell.desired;
        cell.pendingPath = resolved;
        cell.state = WorldCellLoadState::READING;
        auto ticket = std::make_shared<Ticket>();
        cell.ticket = ticket;
        const auto attempt = ++cell.attempt, revision = epoch, maximum = settings.maxCellBytes;
        auto queue = completions;
        ++jobs;
        // ワーカーで走るラムダ。this を持たず、値と shared_ptr (ticket・queue) だけを持つ (理由は SubmitSourcePreflight を参照)。
        // 読み込み (ReadBounded)・検証・参照の抽出という重い処理をここで済ませ、メインスレッドが行うのは、結果の受け取り以降 (コンポーネントの生成など) にする。
        executor([ticket, queue, revision, attempt, cellIndex, maximum, resolved] {
            Completion result;
            result.epoch = revision;
            result.attempt = attempt;
            result.cell = cellIndex;
            if (ReadBounded(resolved, maximum, ticket->canceled, result.text, result.diagnostic)
                && ValidateDocument(result.text, result.objectIds, result.diagnostic)) {
                CollectCellInputs(result);
            }
            PushCompletion(*queue, *ticket, std::move(result));
        });
    }
    void Fail(Cell& cell, std::string error)
    {
        Cancel(cell);
        cell.state = WorldCellLoadState::FAILED;
        cell.diagnostic = std::move(error);
    }
    /// 地形読み込みジョブ 1 件の入力。ワーカーへ値で渡す。
    struct TerrainJob {
        std::shared_ptr<Ticket> ticket; ///< 取り消しの券。
        std::shared_ptr<Completions> queue; ///< 結果を積む完了キュー。
        uint64_t attempt = 0; ///< セルの試行番号。
        uint64_t epoch = 0; ///< 構成の世代。
        uint64_t maximum = 0; ///< セル 1 つの最大バイト数。
        size_t cell = 0; ///< セルの番号。
        std::vector<std::pair<size_t, std::string>> paths; ///< GameObject の番号と地形ファイルのパス。
        std::string text; ///< セルの文書。
        std::vector<std::string> instances; ///< 配置アセットの参照。
    };
    /// ワーカーが作った結果を完了キューへ積む。取り消し済みなら重い中身を捨てる。
    static void PushCompletion(Completions& queue, const Ticket& ticket, Completion&& result)
    {
        // ワーカーが作った結果を完了キューへ積む。呼ばれるスレッド: ワーカー (メインスレッドでジョブがその場実行されたときは、メインスレッド)。
        // pending を守るロック。メインスレッドの Drain / Reset も同じミューテックスを取る。取らないと、vector の拡張中に別スレッドが swap / clear して壊れる。
        // 範囲は「取り消しの確認と push_back」だけの短い区間。scoped_lock は 1 つのロックでも使え、スコープを抜けると自動で解放される。
        // このロックは他のロックと同時には取らないので、取る順序の問題は無い。
        std::scoped_lock lock(queue.mutex);
        // 取り消し済みなら、結果そのものは捨てずに軽くして積む。結果が戻ること自体が、Drain での jobs の減算 (実行中ジョブ数の後始末) に必要なため。
        // 取り消されたセルの文書や ID の一覧は大きいので、メインスレッドが取り出すまで保持しないよう、ここで手放す。
        if (ticket.canceled.load(std::memory_order_relaxed)) {
            std::string{}.swap(result.text);
            std::vector<std::string>{}.swap(result.objectIds);
        }
        queue.pending.push_back(std::move(result));
    }
    /// 地形の参照 1 件を実在のパスへ解決する。GUID・Assets からの相対・セルからの相対を受け付け、失敗したらセルを失敗にして false を返す。
    bool ResolveTerrainReference(Cell& cell, const std::string& reference, std::string& path)
    {
        if (asset::AssetDatabase::IsGuidRef(reference)) {
            path = asset::AssetManager::ResolveAssetPath(reference);
        }
        else if (reference.starts_with("Assets/")) {
            if (!ResolvePayload(projectRoot, reference, path, cell.diagnostic)) {
                Fail(cell, cell.diagnostic);
                return false;
            }
        } else {
            std::error_code error;
            const auto assets = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(projectRoot)), error);
            const auto cellDirectory = util::path_util::FromUtf8(cell.pendingPath).parent_path();
            const auto resolved = std::filesystem::weakly_canonical(cellDirectory / util::path_util::FromUtf8(reference), error);
            if (error || !Inside(assets, resolved)) {
                Fail(cell, "Terrain reference escapes project Assets");
                return false;
            }
            path = util::path_util::ToUtf8(resolved);
        }
        if (path.empty()) {
            Fail(cell, "Terrain reference cannot be resolved: " + reference);
            return false;
        }
        return true;
    }
    /// セルが持つ地形の参照をすべてパスへ解決する。Assets の外へ出る参照や解決できない参照があれば、セルを失敗にして false を返す。
    bool ResolveTerrainPaths(Cell& cell, const Completion& input, std::vector<std::pair<size_t, std::string>>& paths)
    {
        paths.reserve(input.terrainReferences.size());
        for (const auto& [objectIndex, reference] : input.terrainReferences) {
            std::string path;
            if (!ResolveTerrainReference(cell, reference, path)) {
                return false;
            }
            paths.emplace_back(objectIndex, std::move(path));
        }
        return true;
    }
    /// ワーカー側で、参照先の地形ファイルを読み、総バイト数の上限を確かめて、セルの文書へ inlineData として埋め込む。
    static void InlineTerrainFiles(const TerrainJob& job, toml::array* objects, uint64_t total, Completion& result)
    {
        // 地形ファイルを読み込んで文書に埋め込む。ワーカーで走る。job は move でワーカーへ渡った物、result はワーカーのローカル。共有するのは取り消し券だけで、ファイルを 1 つ読むごとに確認する。
        for (const auto& [index, path] : job.paths) {
            if (!result.diagnostic.empty() || job.ticket->canceled.load(std::memory_order_relaxed)) {
                break;
            }
            std::string terrainText;
            if (total >= job.maximum) {
                result.diagnostic = "Combined terrain cell exceeds maxCellBytes";
                break;
            }
            if (!ReadBounded(path, job.maximum - total, job.ticket->canceled, terrainText, result.diagnostic)) {
                break;
            }
            total += terrainText.size();
            auto terrainDocument = toml::parse(terrainText);
            if (!terrainDocument || !terrainDocument.table()["terrain"].is_table()) {
                result.diagnostic = "Referenced terrain is not a complete terrain document: " + path;
                break;
            }
            auto* owner = (*objects)[index].as_table();
            auto* terrain = owner ? (*owner)["TerrainComponent"].as_table() : nullptr;
            if (!terrain) {
                result.diagnostic = "Terrain owner changed during preparation";
                break;
            }
            terrain->insert_or_assign("inlineData", std::move(terrainDocument.table()));
        }
    }
    /// 地形を埋め込んだ文書を文字列へ直し、上限と文書の整合を確かめて結果へ入れる。
    static void SerializePreparedCell(toml::parse_result& document, uint64_t maximum, Completion& result)
    {
        std::ostringstream serialized;
        serialized << document.table();
        result.text = serialized.str();
        if (result.text.size() > maximum) {
            result.diagnostic = "Prepared terrain cell exceeds maxCellBytes";
        }
        else {
            (void)ValidateDocument(result.text, result.objectIds, result.diagnostic);
        }
    }
    /// ワーカー側の本体。セルの文書を解析し、地形を埋め込み、取り消されていなければ文書を直して結果を作る。
    static Completion BuildTerrainCompletion(TerrainJob& job)
    {
        // 地形読み込みジョブの本体。ワーカーで走る。入力は job (所有権がワーカーへ移った物) だけを使い、Impl のメンバーに触らない。戻り値の Completion は PushCompletion で完了キューへ積まれる。
        Completion result;
        result.cell = job.cell;
        result.attempt = job.attempt;
        result.epoch = job.epoch;
        result.instanceReferences = std::move(job.instances);
        auto document = toml::parse(job.text);
        auto* objects = document ? document.table()["gameobjects"].as_array() : nullptr;
        if (!objects) {
            result.diagnostic = "Cell document changed during terrain preparation";
        }
        InlineTerrainFiles(job, objects, job.text.size(), result);
        if (result.diagnostic.empty() && !job.ticket->canceled.load(std::memory_order_relaxed)) {
            SerializePreparedCell(document, job.maximum, result);
        }
        return result;
    }
    bool SubmitTerrainReads(Completion& input)
    {
        // 地形の参照を持つセルについて、地形の読み込みをワーカーへ投げる。呼ばれるスレッド: メインスレッドのみ (CompleteCellRead から)。
        // ワーカーに渡す物は TerrainJob にすべて値で詰める。input.text は move で渡し、以降メインスレッドはこの文字列を使わない (所有権の移動)。
        // 地形の参照を持たないセルは、ここでは何も読まない。
        if (input.terrainReferences.empty()) {
            return false;
        }
        const size_t cellIndex = input.cell;
        auto& cell = cells[cellIndex];
        // 地形の参照を実在のパスへ解決する。失敗したらセルは失敗になっており、このセルの処理は済んでいる。
        TerrainJob job;
        if (!ResolveTerrainPaths(cell, input, job.paths)) {
            return true;
        }
        // 読み込みジョブの券を作り、セルを READING へ移して、読み込みを非同期のジョブへ投げる。
        job.ticket = std::make_shared<Ticket>();
        cell.ticket = job.ticket;
        cell.state = WorldCellLoadState::READING;
        job.attempt = cell.attempt;
        job.epoch = epoch;
        job.maximum = settings.maxCellBytes;
        job.queue = completions;
        job.cell = cellIndex;
        job.text = std::move(input.text);
        job.instances = std::move(input.instanceReferences);
        ++jobs;
        // job を丸ごとワーカーへ move する。メインスレッドはこの後 job に触れない。mutable なのは、ラムダ内で job を非 const の参照として使うため。
        executor([job = std::move(job)]() mutable {
            PushCompletion(*job.queue, *job.ticket, BuildTerrainCompletion(job));
        });
        return true;
    }
    bool Acquire(Cell& cell, const std::vector<std::string>& instanceReferences)
    {
        cell.pendingLeases = asset::AssetLeaseSet(*streamer);
        std::set<std::pair<std::string, std::string>> dependencies;
        for (const auto& item : cell.spec.dependencies) {
            const auto type = ChannelName(item.typeName);
            dependencies.emplace(type, item.reference);
            if (type == ChannelName("MeshInstancesAsset")) {
                cell.pendingInstanceReferences.push_back(item.reference);
            }
        }
        for (const auto& reference : instanceReferences) {
            const auto path = asset::AssetManager::ResolveAssetPath(reference);
            const auto extension = FoldPath(util::path_util::ToUtf8(util::path_util::FromUtf8(path).extension()));
            if (asset::ClassifyAssetExtension(extension) == asset::AssetKind::MeshInstances) {
                dependencies.emplace(ChannelName("MeshInstancesAsset"), reference);
                cell.pendingInstanceReferences.push_back(reference);
            }
        }
        std::sort(cell.pendingInstanceReferences.begin(), cell.pendingInstanceReferences.end());
        cell.pendingInstanceReferences.erase(std::unique(cell.pendingInstanceReferences.begin(), cell.pendingInstanceReferences.end()), cell.pendingInstanceReferences.end());
        for (const auto& reference : cell.pendingInstanceReferences) {
            const auto path = asset::AssetManager::ResolveAssetPath(reference);
            std::error_code error;
            const auto bytes = path.empty() ? uintmax_t{0} : std::filesystem::file_size(util::path_util::FromUtf8(path), error);
            if (path.empty() || error || bytes == 0 || bytes > settings.maxCellBytes) {
                Fail(cell, "Placement asset is missing or exceeds maxCellBytes: " + reference);
                return false;
            }
        }
        for (const auto& item : CollectSceneAssetReferences(cell.pendingText, [](std::string_view reference) {
            return asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(reference));
        })) {
            dependencies.emplace(std::string(StreamTypeNameOf(item.kind)), item.reference);
        }
        asset::AssetRequestOptions options;
        options.priority = cell.pendingRepresentation == WorldCellRepresentation::NEAR ? asset::AssetPriority::Visible : asset::AssetPriority::Prefetch;
        for (const auto& [type, reference] : dependencies) {
            if (type == asset::AssetStreamTypeName<asset::TextureAsset>()) {
                options.quality.reset();
            }
            else {
                options.quality = asset::AssetQuality{0};
            }
            const auto error = cell.pendingLeases.Add(type, reference, options);
            if (error != asset::AssetLoadError::None) {
                Fail(cell, "Asset dependency request refused: " + type + " " + reference);
                return false;
            }
        }
        cell.state = WorldCellLoadState::WAITING_ASSETS;
        return true;
    }
    /// ソースの事前確認が通ったあと、退役させるソース以外の永続オブジェクトとセルの ID が衝突するかを確かめる。衝突したら診断を残して true を返す。
    bool HasPersistentIdCollision(const std::vector<std::string>& objectIds)
    {
        std::unordered_set<std::string> allowed(manifest.sourceInstanceIds.begin(), manifest.sourceInstanceIds.end());
        std::unordered_set<std::string_view> persistentIds;
        for (const auto& object : scene->GameObjects()) {
            if (!allowed.contains(object.instanceId)) {
                persistentIds.insert(object.instanceId);
            }
        }
        for (const auto& id : objectIds) {
            if (persistentIds.contains(id)) {
                diagnostic = "Cell ID collides with a persistent object: " + id;
                return true;
            }
        }
        return false;
    }
    /// 退役させるソースのうち、親が退役対象でないものをルートとして集めて破棄し、ソースの準備完了を記録する。
    void RetireAuthoredSources()
    {
        std::vector<EntityID> roots;
        for (const auto& [id, entity] : sourcesToRetire) {
            auto* object = scene->GetGameObject(entity);
            const auto* parent = object ? object->GetParent() : nullptr;
            if (!parent || !sourcesToRetire.contains(parent->instanceId)) {
                roots.push_back(entity);
            }
            retiredSources.insert(id);
        }
        scene->DestroyGameObjects(roots);
        if (!Live()) {
            ++stale;
            return;
        }
        sourcesToRetire.clear();
        sourcesReady = true;
        diagnostic.clear();
    }
    /// ソースの事前確認が終わったときの処理。古い結果は捨て、閉包と ID の衝突を確かめて、問題が無ければソースを破棄する。
    void CompleteSourcePreflight(Completion& result)
    {
        // ソース事前確認の結果をメインスレッドで受け取る。呼ばれるスレッド: メインスレッド (Drain から)。
        // 事前確認のジョブが走っている間にソースの確認が取り消された (Reset や再開始) 場合は、券 (sourceTicket) が無くなっているか canceled が立っているので、結果を古いものとして捨てる。
        sourcePending = false;
        // 古い、または取り消された事前確認の結果は捨てる。
        if (!sourceTicket || sourceTicket->canceled.load(std::memory_order_relaxed)) {
            ++stale;
            return;
        }
        sourceTicket.reset();
        // 診断があれば記録して止まる。なければ、ソースの閉包を確かめる。
        if (!result.diagnostic.empty()) {
            diagnostic = std::move(result.diagnostic);
            return;
        }
        if (!SourceClosure(diagnostic)) {
            return;
        }
        if (HasPersistentIdCollision(result.objectIds)) {
            return;
        }
        RetireAuthoredSources();
    }
    /// セルの読み込みが終わったときの処理。試行番号が古い結果を捨て、失敗を記録し、地形の読み込みか依存アセットの取得へ進む。
    void CompleteCellRead(Completion& result)
    {
        // セルの読み込み結果をメインスレッドで受け取る。呼ばれるスレッド: メインスレッド (Drain から)。
        // ワーカーの結果の照合: attempt が今のセルと違う、または券が取り消されていれば、読み込み中に取り消された古い結果として捨てる (ワーカーは止められないので、結果の側で弾く)。
        if (result.cell >= cells.size()) {
            ++stale;
            return;
        }
        auto& cell = cells[result.cell];
        if (result.attempt != cell.attempt || !cell.ticket || cell.ticket->canceled.load(std::memory_order_relaxed)) {
            ++stale;
            return;
        }
        cell.ticket.reset();
        if (!result.diagnostic.empty() || result.text.empty()) {
            Fail(cell, result.diagnostic.empty() ? "Cell read was canceled" : std::move(result.diagnostic));
            return;
        }
        if (SubmitTerrainReads(result)) {
            return;
        }
        // 常駐バイト数の予算を確かめてから、テキストを保持して依存アセットの取得へ進む。
        const auto resident = ResidentBytes();
        if (result.text.size() > settings.maxResidentBytes || resident - cell.bytes > settings.maxResidentBytes - result.text.size()) {
            Fail(cell, "Cell payload exceeds resident byte budget");
            return;
        }
        cell.pendingText = std::move(result.text);
        (void)Acquire(cell, result.instanceReferences);
    }
    void Drain()
    {
        // ワーカーが積んだ完了結果をメインスレッドで取り込む。呼ばれるスレッド: メインスレッドのみ (Update の先頭)。
        // 完了キューの mutex を取るのは取り出し (swap) の間だけで、結果の処理 (コンポーネントの生成を伴う重い処理) はロックの外で行う。ロックを持ったまま処理するとワーカーが push で待たされる。
        // ロックの内側で完了通知だけを取り出し、処理はロックの外で 1 件ずつ行う。
        std::vector<Completion> finished;
        {
            // pending を丸ごと finished へ取り出す。この瞬間から finished はメインスレッドだけが持ち、ワーカーは空になった pending へ積み続ける。
            // ワーカーの PushCompletion と同じミューテックスで守る。
            std::scoped_lock lock(completions->mutex);
            finished.swap(completions->pending);
        }
        // 完了したジョブを、世代が古いものを除いて、ソースの退役とセルの読み込みへ振り分ける。
        for (auto& result : finished) {
            // 結果が 1 件戻ったので、実行中のジョブ数を 1 減らす。古い結果でも、ジョブ自体は走り終わっているので数は減らす。jobs はメインスレッドしか触らないので atomic ではない。
            if (jobs > 0) {
                --jobs;
            }
            // 世代 (epoch) の照合。Reset や Scene の付け替えで epoch が進んでいれば、その前に投げたジョブの結果は古いので、使わずに数だけ数える (stale)。
            if (!Live() || result.epoch != epoch) {
                ++stale;
                continue;
            }
            if (result.sourcePreflight) {
                CompleteSourcePreflight(result);
            }
            else {
                CompleteCellRead(result);
            }
        }
    }
    /// 公開の可否を確かめる。対象が生きていて、依存アセットの取得が成功し、常駐バイト数の予算に収まるなら true を返し、公開するバイト数を bytes へ入れる。
    bool CheckPublishable(Cell& cell, uint64_t& bytes)
    {
        if (!Live()) {
            return false;
        }
        if (cell.quarantined || !scene->CanDestroyOwnedGameObjects(cell.entities)) {
            Fail(cell, "Cell replacement refused: detach nonowned descendants before changing representation");
            return false;
        }
        const auto progress = cell.pendingLeases.GetProgress();
        if (!progress.IsSettled()) {
            return false;
        }
        if (progress.failed != 0) {
            Fail(cell, "A required cell dependency failed to load");
            return false;
        }
        bytes = cell.pendingText.size();
        for (const auto& reference : cell.pendingInstanceReferences) {
            const auto placements = asset::MeshInstancesResidentBytes(reference);
            if (placements > settings.maxResidentBytes || bytes > settings.maxResidentBytes - placements) {
                Fail(cell, "Cell placements exceed resident byte budget");
                return false;
            }
            bytes += placements;
        }
        const auto residentBytes = ResidentBytes();
        if (bytes > settings.maxResidentBytes || residentBytes - cell.bytes > settings.maxResidentBytes - bytes) {
            Fail(cell, "Cell publication exceeds resident byte budget");
            return false;
        }
        return true;
    }
    /// 置き換える旧セルのオブジェクトを、仮の ID へ退避して、新しい内容の ID と衝突しないようにする。退避前の ID を返す。
    std::vector<std::pair<EntityID, std::string>> HideCellInstanceIds(const Cell& cell)
    {
        std::vector<std::pair<EntityID, std::string>> hidden;
        for (const auto id : cell.entities) {
            if (auto* object = scene->GetGameObject(id)) {
                hidden.emplace_back(id, object->instanceId);
                object->instanceId = "__world_partition_retiring_" + std::to_string(epoch) + "_" + std::to_string(cell.attempt) + "_" + std::to_string(id.index);
            }
        }
        return hidden;
    }
    /// 退避したオブジェクトの ID を元へ戻す。
    void RestoreInstanceIds(const std::vector<std::pair<EntityID, std::string>>& hidden)
    {
        for (const auto& [id, guid] : hidden) {
            if (auto* object = scene->GetGameObject(id)) {
                object->instanceId = guid;
            }
        }
    }
    /// 旧セルの破棄に失敗したときの巻き戻し。新しい内容を取り消せれば元へ戻し、取り消せなければ新しい内容を隔離して失敗にする。
    void RollbackReplacement(Cell& cell, SceneForestResult& forest, const std::vector<std::pair<EntityID, std::string>>& hidden)
    {
        if (!Live()) {
            Fail(cell, "Scene retired during cell replacement");
            return;
        }
        if (scene->DestroyOwnedGameObjects(forest.entities)) {
            RestoreInstanceIds(hidden);
            Fail(cell, "Cell replacement refused because a callback attached a nonowned descendant");
            return;
        }
        for (const auto id : forest.entities) {
            if (auto* object = scene->GetGameObject(id)) {
                object->instanceId = "__world_partition_quarantine_" + std::to_string(id.index) + "_" + std::to_string(id.generation);
                object->SetActive(false);
            }
        }
        RestoreInstanceIds(hidden);
        cell.entities.insert(cell.entities.end(), forest.entities.begin(), forest.entities.end());
        cell.roots.insert(cell.roots.end(), forest.roots.begin(), forest.roots.end());
        cell.quarantined = true;
        cell.state = WorldCellLoadState::FAILED;
        cell.diagnostic = "Publication rollback retained an edited forest; detach foreign descendants before retrying";
        std::string{}.swap(cell.pendingText);
    }
    /// 公開に成功したセルの状態を新しい内容へ切り替え、古い取得と配置を解放する。
    void CommitPublishedCell(Cell& cell, SceneForestResult& forest, uint64_t bytes)
    {
        auto oldLeases = std::move(cell.leases);
        auto oldInstances = std::move(cell.instanceReferences);
        cell.roots = std::move(forest.roots);
        cell.entities = std::move(forest.entities);
        cell.bytes = bytes;
        cell.resident = cell.pendingRepresentation;
        cell.state = WorldCellLoadState::RESIDENT;
        cell.leases = std::move(cell.pendingLeases);
        std::string{}.swap(cell.pendingText);
        cell.pendingPath.clear();
        cell.diagnostic.clear();
        cell.instanceReferences = std::move(cell.pendingInstanceReferences);
        cell.pendingRepresentation = WorldCellRepresentation::UNLOADED;
        oldLeases.Release();
        for (const auto& reference : oldInstances) {
            EvictPlacements(reference);
        }
        if (Live()) {
            FlushWorldTransforms(*scene);
        }
    }
    bool Publish(Cell& cell, renderer::ResourceManager* resources)
    {
        uint64_t bytes = 0;
        if (!CheckPublishable(cell, bytes)) {
            return false;
        }
        // 置換先の検証と追加が完了するまで元の表現を保持する。再利用する保存済み ID を隠すのはこの処理中だけ。
        const auto hidden = HideCellInstanceIds(cell);
        // 新しい内容を読み込んで追加する。失敗したら、退避した ID を戻して終わる。
        SceneForestResult forest;
        std::string error;
        const bool appended = AppendSceneForest(*scene, cell.pendingText, cell.pendingPath, nullptr, forest, error);
        if (!appended || !Live()) {
            if (Live()) {
                RestoreInstanceIds(hidden);
            }
            Fail(cell, error.empty() ? "Scene changed while publishing a cell" : std::move(error));
            return false;
        }
        // 旧セルのオブジェクトを破棄する。失敗したら、新しい内容を取り消して元へ戻す。
        if (!scene->DestroyOwnedGameObjects(cell.entities)) {
            RollbackReplacement(cell, forest, hidden);
            return false;
        }
        // シーンが退役済みなら、何もせず終わる。
        if (!Live()) {
            return false;
        }
        BindResidentMeshes(*scene, forest.entities, *streamer, resources);
        CommitPublishedCell(cell, forest, bytes);
        return true;
    }
    /// Configure が状態を壊す前にまとめる、検査済みの入力。
    struct ConfigurePlan {
        WorldPartitionManifest manifest; ///< 採用するマニフェスト。
        WorldPartitionSettings settings; ///< 採用する設定。
        std::string projectRoot; ///< 正規化した絶対のプロジェクトルート。
        std::unordered_map<std::string, EntityID> sources; ///< 退役させるソースオブジェクト。
        bool sameRetiredScene = false; ///< 同じ Scene 世代で退役済みのソースを引き継ぐか。
    };
    /// 1 フレームに公開できる数と、同時に準備できる数の消費状況。
    struct StreamingBudget {
        uint32_t published = 0; ///< このフレームで公開したセルの数。
        uint32_t preparing = 0; ///< 読み込み中または取得待ちのセルの数。
    };
    /// 更新中・リセット中の再入、別の所有者による Scene の使用、マニフェストと設定の不正を拒否する。
    bool CheckConfigurable(const WorldPartitionRuntime* self, const Scene& target, const WorldPartitionManifest& manifestIn,
        const WorldPartitionSettings& settingsIn, std::string& error) const
    {
        if (inUpdate || inReset) {
            error = "A partition cannot be reconfigured during its publication or retirement callbacks";
            return false;
        }
        if (const auto found = Owners().find(&target); found != Owners().end() && found->second != self) {
            error = "Another runtime already owns this Scene partition";
            return false;
        }
        if (!ValidateWorldPartitionManifest(manifestIn, error) || !ValidateWorldPartitionSettings(settingsIn, error)) {
            return false;
        }
        if (!manifestIn.sourceInstanceIds.empty() && !settingsIn.retireSourceObjects) {
            error = "Authored source retirement is allowed only in an isolated Play scene";
            return false;
        }
        return true;
    }
    /// プロジェクトルートを絶対パスへ正規化し、各セルのファイルがその配下に収まることを確かめる。
    static bool ResolveProjectRoot(const std::string& projectRoot, const WorldPartitionManifest& manifestIn, std::string& rootText, std::string& error)
    {
        std::error_code code;
        const auto suppliedRoot = util::path_util::FromUtf8(projectRoot);
        if (!suppliedRoot.is_absolute()) {
            error = "World partition requires an absolute projectRoot";
            return false;
        }
        const auto root = std::filesystem::weakly_canonical(suppliedRoot, code);
        if (code || root.empty() || !root.is_absolute()) {
            error = "World partition requires an absolute projectRoot";
            return false;
        }
        rootText = util::path_util::ToUtf8(root);
        for (const auto& cell : manifestIn.cells) {
            std::string resolved;
            if (!ResolvePayload(rootText, cell.nearPath, resolved, error) || (!cell.hlodPath.empty() && !ResolvePayload(rootText, cell.hlodPath, resolved, error))) {
                return false;
            }
        }
        return true;
    }
    /// 退役させるソースが、退役してよい物で、子孫まで閉じた森になっているかを確かめる。
    static bool ValidateSourceForest(Scene& target, const std::unordered_map<std::string, EntityID>& sources, std::string& error)
    {
        for (const auto& [id, entity] : sources) {
            auto* object = target.GetGameObject(entity);
            if (!object) {
                error = "Missing authored source object: " + id;
                return false;
            }
            if (!CanRetireAuthoredSource(*object)) {
                error = "Source whitelist includes an always-loaded or scripted object";
                return false;
            }
            for (int i = 0; i < object->GetChildCount(); ++i) {
                const auto* value = object->GetChild(i);
                if (value && !sources.contains(value->instanceId)) {
                    error = "Source whitelist is not a closed descendant forest";
                    return false;
                }
            }
        }
        return true;
    }
    /// 退役させるソースオブジェクトを、シーン内から探して控え、検査する。
    bool CollectSources(Scene& target, const WorldPartitionManifest& manifestIn, bool sameRetiredScene,
        std::unordered_map<std::string, EntityID>& sources, std::string& error) const
    {
        for (const auto& id : manifestIn.sourceInstanceIds) {
            if (sameRetiredScene && retiredSources.contains(id)) {
                continue;
            }
            sources.emplace(id, EntityID::INVALID);
        }
        if (!sources.empty()) {
            for (const auto& object : target.GameObjects()) {
                if (const auto found = sources.find(object.instanceId); found != sources.end() && !found->second.IsValid()) {
                    found->second = object.GetID();
                }
            }
        }
        return ValidateSourceForest(target, sources, error);
    }
    /// 検査済みの内容で新しい状態を組み立て、必要ならソースの事前確認を依頼する。
    void Install(WorldPartitionRuntime* owner, Scene& target, ConfigurePlan&& plan)
    {
        if (!plan.sameRetiredScene) {
            retiredSources.clear();
        }
        scene = &target;
        generation = target.GetRenderSceneGeneration();
        retiredScene = &target;
        retiredGeneration = generation;
        Owners()[&target] = owner;
        manifest = std::move(plan.manifest);
        settings = plan.settings;
        projectRoot = plan.projectRoot;
        diagnostic.clear();
        hostDiagnostic = false;
        sourcesToRetire = std::move(plan.sources);
        sourcesReady = manifest.sourceInstanceIds.empty() || sourcesToRetire.empty();
        // セルごとの状態を作る。
        for (const auto& spec : manifest.cells) {
            index.emplace(spec.id, cells.size());
            cells.emplace_back();
            cells.back().spec = spec;
        }
        if (!sourcesReady && jobs < settings.maxConcurrentLoads) {
            SubmitSourcePreflight();
        }
    }
    /// セルの基準位置からの距離。グリッド上の距離と、セルの境界までの水平距離の小さいほうを使う。
    float CellDistance(const Cell& cell, const math::Vector3& position) const
    {
        const float dx = (std::max)({cell.spec.bounds.min.x - position.x, position.x - cell.spec.bounds.max.x, 0.0f});
        const float dz = (std::max)({cell.spec.bounds.min.z - position.z, position.z - cell.spec.bounds.max.z, 0.0f});
        return (std::min)(WorldCellDistanceXZ(manifest.grid, cell.spec.id, position), std::hypot(dx, dz));
    }
    /// 距離から目標の表現 (NEAR / HLOD / UNLOADED) を決める。現在の状態に応じてヒステリシスを足し引きし、境界付近で読み込みと破棄が繰り返されるのを防ぐ。
    WorldCellRepresentation ChooseTarget(const Cell& cell, float distance) const
    {
        if (cell.overrideRepresentation) {
            return *cell.overrideRepresentation;
        }
        float nearBias = 0.0f;
        if (cell.resident == WorldCellRepresentation::NEAR) {
            nearBias = settings.hysteresis;
        }
        else if (cell.resident == WorldCellRepresentation::HLOD) {
            nearBias = -settings.hysteresis;
        }
        const float nearThreshold = settings.nearDistance + nearBias;
        const float farThreshold = settings.hlodDistance + (cell.resident != WorldCellRepresentation::UNLOADED ? settings.hysteresis : 0.0f);
        if (distance <= nearThreshold) {
            return WorldCellRepresentation::NEAR;
        }
        if (distance <= farThreshold && !cell.spec.hlodPath.empty()) {
            return WorldCellRepresentation::HLOD;
        }
        return WorldCellRepresentation::UNLOADED;
    }
    /// 全セルの目標の表現を更新し、読み込みたいセルを (距離, セル番号) の組で返す。
    /// 目標が変わったセルは、進行中の読み込みを取り消して状態を戻す。隔離中のセルは失敗扱いにする。
    std::vector<std::pair<float, size_t>> UpdateCellTargets(const math::Vector3& position)
    {
        std::vector<std::pair<float, size_t>> wanted;
        for (size_t i = 0; i < cells.size(); ++i) {
            auto& cell = cells[i];
            const float distance = CellDistance(cell, position);
            const auto target = ChooseTarget(cell, distance);
            if (target != cell.desired) {
                Cancel(cell);
                cell.desired = target;
                cell.diagnostic.clear();
                cell.state = cell.resident == WorldCellRepresentation::UNLOADED ? WorldCellLoadState::UNLOADED : WorldCellLoadState::RESIDENT;
            }
            if (cell.quarantined) {
                cell.state = WorldCellLoadState::FAILED;
                cell.diagnostic = "Detach foreign descendants from the retained forest before retrying";
            }
            if (target != WorldCellRepresentation::UNLOADED) {
                wanted.emplace_back(distance, i);
            }
        }
        return wanted;
    }
    /// 常駐できるセル数の上限内で、近いセルから採用する。上限を超えたセルは目標を UNLOADED にする。
    void AdmitNearestCells(std::vector<std::pair<float, size_t>>& wanted)
    {
        const size_t admitted = (std::min)(wanted.size(), static_cast<size_t>(settings.maxResidentCells));
        // 距離が同じときはマニフェスト順のセルインデックスで比較し、従来の安定順序を保つ。
        std::partial_sort(wanted.begin(), wanted.begin() + admitted, wanted.end());
        for (size_t i = admitted; i < wanted.size(); ++i) {
            cells[wanted[i].second].desired = WorldCellRepresentation::UNLOADED;
        }
        wanted.resize(admitted);
    }
    /// 不要になったセルを破棄する。Scene が退役したら false を返す。
    bool UnloadUnwantedCells()
    {
        for (auto& cell : cells) {
            if (cell.desired == WorldCellRepresentation::UNLOADED && (cell.resident != WorldCellRepresentation::UNLOADED || cell.ticket || !cell.pendingText.empty())) {
                Unload(cell);
            }
            if (!Live()) {
                return false;
            }
        }
        return true;
    }
    /// 採用したセル 1 つを、公開 (Publish) と読み込みの依頼 (SubmitCell) へ進める。Scene が退役したら false を返す。
    bool AdvanceCell(Cell& cell, size_t cellIndex, StreamingBudget& budget, renderer::ResourceManager* resources)
    {
        if (cell.desired == WorldCellRepresentation::UNLOADED) {
            return true;
        }
        if (cell.state == WorldCellLoadState::WAITING_ASSETS && budget.published < settings.maxPublishesPerFrame) {
            if (Publish(cell, resources)) {
                ++budget.published;
            }
            if (!Live()) {
                return false;
            }
            if (cell.state != WorldCellLoadState::WAITING_ASSETS && budget.preparing > 0) {
                --budget.preparing;
            }
        }
        if (cell.resident != cell.desired && cell.state != WorldCellLoadState::FAILED && cell.state != WorldCellLoadState::READING && cell.state != WorldCellLoadState::WAITING_ASSETS) {
            cell.state = WorldCellLoadState::QUEUED;
            if (jobs < settings.maxConcurrentLoads && budget.preparing < settings.maxConcurrentLoads) {
                SubmitCell(cellIndex);
                if (cell.state == WorldCellLoadState::READING) {
                    ++budget.preparing;
                }
            }
        }
        if (cell.resident != WorldCellRepresentation::UNLOADED) {
            BindResidentMeshes(*scene, cell.entities, *streamer, resources);
        }
        return true;
    }
    /// 採用したセルを近い順に進める。1 フレームに公開する数と、同時に準備する数には上限を設ける。
    void AdvanceWantedCells(const std::vector<std::pair<float, size_t>>& wanted, renderer::ResourceManager* resources)
    {
        StreamingBudget budget;
        budget.preparing = static_cast<uint32_t>(std::count_if(cells.begin(), cells.end(), [](const auto& entry) {
            return entry.state == WorldCellLoadState::READING || entry.state == WorldCellLoadState::WAITING_ASSETS;
        }));
        for (const auto& [distance, cellIndex] : wanted) {
            (void)distance;
            if (!AdvanceCell(cells[cellIndex], cellIndex, budget, resources)) {
                return;
            }
        }
    }
    /// ホスト (コンポーネントの設定) 由来の診断を残す。次に設定が正しくなれば自動で消える。
    void ReportHostDiagnostic(std::string text)
    {
        diagnostic = std::move(text);
        hostDiagnostic = true;
    }
    /// 有効な制御コンポーネントを探す。複数あると制御元が決まらないため false を返す。無ければ component は null のまま true を返す。
    static bool FindController(Scene& target, WorldPartitionComponent*& component)
    {
        for (const auto id : target.GetEntities<WorldPartitionComponent>()) {
            auto* owner = target.GetGameObject(id);
            auto* candidate = target.GetComponent<WorldPartitionComponent>(id);
            if (!owner || !owner->activeInHierarchy() || !candidate || !candidate->enabled) {
                continue;
            }
            if (component) {
                return false;
            }
            component = candidate;
        }
        return true;
    }
    /// コンポーネントの設定をランタイムの設定へ写す。メガバイトの指定はバイトへ換算し、0 以下は無制限にする。
    static WorldPartitionSettings SettingsFromComponent(const WorldPartitionComponent& component, bool playing)
    {
        WorldPartitionSettings result;
        result.nearDistance = component.nearDistance;
        result.hlodDistance = component.hlodDistance;
        result.hysteresis = component.hysteresis;
        result.maxConcurrentLoads = static_cast<uint32_t>(component.maxConcurrentLoads);
        result.maxPublishesPerFrame = static_cast<uint32_t>(component.maxPublishesPerFrame);
        result.maxResidentCells = static_cast<uint32_t>(component.maxResidentCells);
        result.maxCellBytes = component.maxCellMegabytes > 0 ? static_cast<uint64_t>(component.maxCellMegabytes) * 1024ull * 1024ull : 0;
        result.maxResidentBytes = component.maxResidentMegabytes > 0 ? static_cast<uint64_t>(component.maxResidentMegabytes) * 1024ull * 1024ull : 0;
        result.retireSourceObjects = playing;
        return result;
    }
    /// マニフェストのグリッドが、コンポーネントのオーサリング用グリッドと一致するか。
    static bool MatchesAuthoringGrid(const WorldCellGrid& grid, const WorldPartitionComponent& component)
    {
        return grid.cellSize == component.cellSize && grid.origin.x == component.gridOrigin.x
            && grid.origin.y == component.gridOrigin.y && grid.origin.z == component.gridOrigin.z;
    }
    /// 実行中のマニフェスト・設定・グリッドが変わったときだけ、マニフェストを読み直して構成し直す。失敗したら診断を残して false を返す。
    static bool ReconfigureIfChanged(WorldPartitionRuntime& runtime, Scene& target, const WorldPartitionComponent& component, const WorldPartitionSettings& wantedSettings)
    {
        const auto& current = *runtime.m_impl;
        if (current.Live() && current.manifestPath == component.manifestPath && current.settings == wantedSettings && MatchesAuthoringGrid(current.manifest.grid, component)) {
            return true;
        }
        std::string error;
        const auto path = asset::AssetManager::ResolveAssetPath(component.manifestPath);
        WorldPartitionManifest loaded;
        if (path.empty() || !LoadWorldPartitionManifest(path, loaded, error)) {
            runtime.m_impl->ReportHostDiagnostic(error.empty() ? "Cannot resolve world partition manifest" : error);
            return false;
        }
        if (!MatchesAuthoringGrid(loaded.grid, component)) {
            runtime.m_impl->ReportHostDiagnostic("World manifest grid differs from the authoring grid; rebake world cells before streaming");
            return false;
        }
        if (!runtime.Configure(target, loaded, asset::AssetDatabase::ProjectRoot(), wantedSettings, error)) {
            runtime.m_impl->ReportHostDiagnostic(error);
            return false;
        }
        runtime.m_impl->manifestPath = component.manifestPath;
        return true;
    }
    /// 有効な isMain のカメラを持つ GameObject を探す。
    static GameObject* FindMainCameraObject(Scene& target)
    {
        for (const auto id : target.GetEntities<CameraComponent>()) {
            auto* owner = target.GetGameObject(id);
            const auto* camera = target.GetComponent<CameraComponent>(id);
            if (owner && owner->activeInHierarchy() && camera && camera->enabled && camera->isMain) {
                return owner;
            }
        }
        return nullptr;
    }
    /// ストリーミングの基準位置を決める。カメラ使用時は指定カメラ、未指定なら isMain のカメラの位置を使う。指定したカメラが無効なら診断を残して false を返す。
    bool ResolveStreamingSource(Scene& target, const WorldPartitionComponent& component, math::Vector3& position)
    {
        position = component.sourcePosition;
        if (!component.useMainCamera) {
            return true;
        }
        GameObject* sourceObject = component.sourceCamera.guid.empty() ? nullptr : target.FindByGuid(component.sourceCamera.guid);
        if (!component.sourceCamera.guid.empty()) {
            const auto* camera = sourceObject ? sourceObject->GetComponent<CameraComponent>() : nullptr;
            if (!sourceObject || !sourceObject->activeInHierarchy() || !camera || !camera->enabled) {
                ReportHostDiagnostic("Configured streaming source must be an active CameraComponent");
                return false;
            }
        }
        if (!sourceObject) {
            sourceObject = FindMainCameraObject(target);
        }
        if (sourceObject) {
            position = sourceObject->transform.worldPosition;
        }
        return true;
    }
};

WorldPartitionRuntime::WorldPartitionRuntime(JobExecutor executor, asset::AssetStreamer* streamer) : m_impl(std::make_unique<Impl>(std::move(executor), streamer)) {}
WorldPartitionRuntime::~WorldPartitionRuntime()
{
    // 破棄。呼ばれるスレッド: メインスレッド。
    // Reset でジョブを取り消すが、ワーカーが走りきるのを待ちはしない。ワーカーは値と shared_ptr (券・完了キュー) だけを持つので、this が消えた後に走りきっても安全。結果は誰にも読まれずに、キューの寿命とともに消える。
    Reset();
    if (m_impl->Live() && !m_impl->cells.empty()) {
        auto* scene = m_impl->scene;
        auto keeper = std::make_shared<WorldPartitionRuntime>();
        keeper->m_impl = std::move(m_impl);
        Owners()[scene] = keeper.get();
        Services()[scene] = std::move(keeper);
    }
}

bool WorldPartitionRuntime::Configure(Scene& scene, const WorldPartitionManifest& manifest, const std::string& projectRoot,
    const WorldPartitionSettings& settings, std::string& diagnostic)
{
    const auto retained = RetainService(this);
    (void)retained;
    // 更新中・リセット中の再入と、別の所有者によるシーンの使用を拒否し、マニフェストと設定を検査する。
    if (!m_impl->CheckConfigurable(this, scene, manifest, settings, diagnostic)) {
        return false;
    }
    // プロジェクトルートを正規化し、退役させるソースオブジェクトをシーン内から探して控える。
    Impl::ConfigurePlan plan;
    if (!Impl::ResolveProjectRoot(projectRoot, manifest, plan.projectRoot, diagnostic)) {
        return false;
    }
    plan.sameRetiredScene = m_impl->retiredScene == &scene && m_impl->retiredGeneration == scene.GetRenderSceneGeneration();
    if (!m_impl->CollectSources(scene, manifest, plan.sameRetiredScene, plan.sources, diagnostic)) {
        return false;
    }
    // 前の状態をリセットしてから、検査済みの内容で新しい状態を組み立てる。
    plan.manifest = manifest;
    plan.settings = settings;
    const auto expectedGeneration = scene.GetRenderSceneGeneration();
    Reset();
    if (m_impl->scene || !m_impl->cells.empty()) {
        diagnostic = "Previous cell ownership is unsafe; detach foreign descendants before reconfiguring";
        return false;
    }
    if (scene.GetRenderSceneGeneration() != expectedGeneration) {
        diagnostic = "Scene changed while retiring the previous partition";
        return false;
    }
    m_impl->Install(this, scene, std::move(plan));
    diagnostic.clear();
    return true;
}

bool WorldPartitionRuntime::Open(Scene& scene, const std::string& reference, const WorldPartitionSettings& settings, std::string& diagnostic)
{
    const auto retained = RetainService(this);
    (void)retained;
    const auto fail = [&] { m_impl->diagnostic = diagnostic; return false; };
    const std::string manifestReference = reference;
    const auto path = asset::AssetManager::ResolveAssetPath(manifestReference);
    if (path.empty()) {
        diagnostic = "Cannot resolve world manifest reference";
        return fail();
    }
    WorldPartitionManifest manifest;
    if (!LoadWorldPartitionManifest(path, manifest, diagnostic)) {
        return fail();
    }
    const auto root = asset::AssetDatabase::ProjectRoot();
    if (root.empty()) {
        diagnostic = "AssetDatabase project is not initialized";
        return fail();
    }
    if (!Configure(scene, manifest, root, settings, diagnostic)) {
        return fail();
    }
    m_impl->manifestPath = manifestReference;
    return true;
}

void WorldPartitionRuntime::Update(const math::Vector3& source, renderer::ResourceManager* resources)
{
    // 毎フレーム 1 回、セルの読み込み・解放を進める。呼ばれるスレッド: メインスレッドのみ。
    // ワーカーとのやり取りは「SubmitCell などで投げる」と「Drain で結果を受け取る」の 2 点だけ。それ以外の状態はメインスレッドだけが触るので、ロックは要らない。
    const auto retained = RetainService(this);
    (void)retained;
    auto& state = *m_impl;
    // 更新の再入を防ぐ。更新中に Reset が要求されたら、更新の終わりにまとめて実行する (UpdateScope)。
    if (state.inUpdate || state.inReset) {
        return;
    }
    state.inUpdate = true;
    struct UpdateScope {
        WorldPartitionRuntime& owner;
        Impl& state;
        ~UpdateScope()
        {
            state.inUpdate = false;
            if (state.resetRequested) {
                state.resetRequested = false;
                owner.Reset();
            }
        }
    } scope{*this, state};
    if (resources && state.Live()) {
        state.scene->SetResourceManager(resources);
    }
    // 完了した読み込みを取り込み、Scene が生きているか・基準位置が有限かを確かめる。
    state.Drain();
    if (!state.Live()) {
        DetachRetiredScene();
        return;
    }
    if (!math::IsFinite(source)) {
        state.diagnostic = "Streaming source position must be finite";
        return;
    }
    state.source = source;
    // ソースの事前検査 (SubmitSourcePreflight) が終わるまではセルを読まない。未発行で診断が無ければ検査を依頼する。
    if (!state.sourcesReady) {
        if (!state.sourcePending && state.diagnostic.empty() && state.jobs < state.settings.maxConcurrentLoads) {
            state.SubmitSourcePreflight();
        }
        return;
    }
    // 基準位置からの距離で目標の表現を決め、上限内で近いセルを採用して、不要なセルを破棄し、採用したセルを進める。
    auto wanted = state.UpdateCellTargets(source);
    state.AdmitNearestCells(wanted);
    if (!state.UnloadUnwantedCells()) {
        return;
    }
    state.AdvanceWantedCells(wanted, resources);
}

bool WorldPartitionRuntime::RequestCell(WorldCellId id, WorldCellRepresentation representation, std::string& diagnostic)
{
    const auto retained = RetainService(this);
    (void)retained;
    if (m_impl->inReset) {
        diagnostic = "Cell controls are unavailable during retirement callbacks";
        return false;
    }
    const auto found = m_impl->index.find(id);
    if (found == m_impl->index.end()) {
        diagnostic = "Cell is not present in the manifest";
        return false;
    }
    auto& cell = m_impl->cells[found->second];
    if (representation != WorldCellRepresentation::UNLOADED && representation != WorldCellRepresentation::NEAR && representation != WorldCellRepresentation::HLOD) {
        diagnostic = "Unknown cell representation";
        return false;
    }
    if (representation == WorldCellRepresentation::HLOD && cell.spec.hlodPath.empty()) {
        diagnostic = "Cell has no HLOD payload";
        return false;
    }
    cell.overrideRepresentation = representation;
    if (representation == WorldCellRepresentation::UNLOADED) {
        cell.desired = representation;
        if (!m_impl->inUpdate) {
            m_impl->inUpdate = true;
            m_impl->Unload(cell);
            m_impl->inUpdate = false;
            if (m_impl->resetRequested) {
                m_impl->resetRequested = false;
                Reset();
            }
        }
    }
    diagnostic.clear();
    return true;
}
bool WorldPartitionRuntime::ClearCellOverride(WorldCellId id)
{
    const auto found = m_impl->index.find(id);
    if (found == m_impl->index.end()) {
        return false;
    }
    m_impl->cells[found->second].overrideRepresentation.reset();
    return true;
}
void WorldPartitionRuntime::RetryFailed()
{
    auto& state = *m_impl;
    if (state.inUpdate || state.inReset) {
        return;
    }
    for (auto& cell : state.cells) if (cell.state == WorldCellLoadState::FAILED) {
        if (cell.quarantined && !state.Unload(cell)) {
            continue;
        }
        cell.state = WorldCellLoadState::QUEUED;
        cell.diagnostic.clear();
    }
    if (!state.sourcesReady && !state.sourcePending && state.Live()) {
        state.diagnostic.clear();
        if (state.jobs < state.settings.maxConcurrentLoads) {
            state.SubmitSourcePreflight();
        }
    }
}
void WorldPartitionRuntime::Reset()
{
    // 状態を初期化して、走っているジョブをすべて取り消す。呼ばれるスレッド: メインスレッド。
    // ワーカーは止められないので、(1) epoch を進めて古い結果を無効にし、(2) 全ての券に取り消しを立て、(3) すでに戻っている結果は捨てる、の 3 段で取り残しを防ぐ。まだ走っているジョブが後から積む結果は、次の Drain が epoch の不一致で捨てる。
    auto& state = *m_impl;
    if (state.inUpdate) {
        state.resetRequested = true;
        return;
    }
    if (state.inReset) {
        return;
    }
    const auto retained = RetainService(this);
    (void)retained;
    state.inReset = true;
    auto* previousScene = state.scene;
    ++state.epoch;
    if (state.sourceTicket) {
        state.sourceTicket->canceled.store(true, std::memory_order_relaxed);
    }
    state.sourceTicket.reset();
    state.sourcePending = false;
    for (auto& cell : state.cells) {
        state.Cancel(cell);
    }
    bool safe = true;
    if (state.Live()) for (auto& cell : state.cells) {
        if (!state.scene->CanDestroyOwnedGameObjects(cell.entities)) {
            cell.state = WorldCellLoadState::FAILED;
            cell.diagnostic = "Cell retirement refused: detach nonowned descendants first";
            state.diagnostic = cell.diagnostic;
            safe = false;
        }
    }
    if (safe && state.Live()) for (auto& cell : state.cells) {
            if (!state.Unload(cell)) {
                state.diagnostic = cell.diagnostic;
                safe = false;
                break;
            }
        if (!state.Live()) {
            break;
        }
    }
    if (safe || !state.Live()) {
        if (const auto found = Owners().find(previousScene); found != Owners().end() && found->second == this) {
            Owners().erase(found);
        }
        state.scene = nullptr;
        for (auto& cell : state.cells) {
            cell.leases.Release();
            cell.pendingLeases.Release();
            for (const auto& reference : cell.instanceReferences) {
                state.EvictPlacements(reference);
            }
            for (const auto& reference : cell.pendingInstanceReferences) {
                state.EvictPlacements(reference);
            }
        }
        state.cells.clear();
        state.index.clear();
        state.sourcesToRetire.clear();
        state.sourcesReady = true;
        state.manifest = {};
        state.manifestPath.clear();
        state.diagnostic.clear();
    }
    {
        // すでに積まれている結果を捨てる。ワーカーの push と同じロックで守る。jobs も同じ数だけ戻すのは、この結果が後で Drain に届かないため (Drain は jobs を減らすのがこの結果の分)。
        // まだ走っていて、これから積むジョブの分は、次の Drain が減らすので、ここでは数えない。
        std::scoped_lock lock(state.completions->mutex);
        for (const auto& completion : state.completions->pending) {
            (void)completion;
            if (state.jobs > 0) {
                --state.jobs;
            }
            ++state.stale;
        }
        state.completions->pending.clear();
    }
    state.inReset = false;
}

void WorldPartitionRuntime::DetachRetiredScene()
{
    auto& state = *m_impl;
    if (const auto found = Owners().find(state.scene); found != Owners().end() && found->second == this) {
        Owners().erase(found);
    }
    state.scene = nullptr;
    Reset();
    state.retiredSources.clear();
    state.retiredScene = nullptr;
    state.retiredGeneration = 0;
}
WorldPartitionStatus WorldPartitionRuntime::Status() const
{
    const auto& state = *m_impl;
    WorldPartitionStatus out;
    out.configured = state.scene != nullptr;
    out.manifestPath = state.manifestPath;
    out.diagnostic = state.diagnostic;
    out.grid = state.manifest.grid;
    out.settings = state.settings;
    out.revision = state.manifest.revision;
    out.source = state.source;
    out.loadsInFlight = state.jobs;
    out.staleCompletionsDropped = state.stale;
    for (const auto& cell : state.cells) {
        WorldPartitionCellStatus value;
        value.id = cell.spec.id;
        value.desired = cell.desired;
        value.resident = cell.resident;
        value.state = cell.state;
        value.revision = cell.spec.revision;
        value.residentBytes = cell.bytes;
        value.objectCount = static_cast<uint32_t>(cell.entities.size());
        value.diagnostic = cell.diagnostic;
        out.cells.push_back(std::move(value));
        out.residentBytes += cell.bytes;
        if (cell.resident == WorldCellRepresentation::NEAR) {
            ++out.residentNear;
        }
        if (cell.resident == WorldCellRepresentation::HLOD) {
            ++out.residentHlod;
        }
    }
    return out;
}
const WorldPartitionManifest& WorldPartitionRuntime::Manifest() const
{
    return m_impl->manifest;
}

WorldPartitionRuntime& GetWorldPartitionRuntime(Scene& scene)
{
    if (const auto found = Owners().find(&scene); found != Owners().end()) {
        return *found->second;
    }
    auto& service = Services()[&scene];
    if (!service) {
        service = std::make_shared<WorldPartitionRuntime>();
    }
    return *service;
}
const WorldPartitionRuntime* FindWorldPartitionRuntime(const Scene& scene)
{
    if (const auto found = Owners().find(&scene); found != Owners().end()) {
        return found->second;
    }
    const auto found = Services().find(&scene);
    return found == Services().end() ? nullptr : found->second.get();
}
void ForgetWorldPartitionRuntime(Scene& scene)
{
    WorldPartitionRuntime* owner = nullptr;
    if (const auto found = Owners().find(&scene); found != Owners().end()) {
        owner = found->second;
        Owners().erase(found);
    }
    std::shared_ptr<WorldPartitionRuntime> retained;
    if (const auto found = Services().find(&scene); found != Services().end()) {
        retained = std::move(found->second);
        Services().erase(found);
    }
    if (owner) {
        owner->DetachRetiredScene();
    } else if (retained) {
        retained->DetachRetiredScene();
    }
}
void TransferWorldPartitionRuntime(Scene& source, Scene& destination)
{
    const auto found = Owners().find(&source);
    if (found == Owners().end()) {
        return;
    }
    auto* runtime = found->second;
    Owners().erase(found);
    Owners()[&destination] = runtime;
    if (const auto service = Services().find(&source); service != Services().end()) {
        auto retained = std::move(service->second);
        Services().erase(service);
        Services()[&destination] = std::move(retained);
    }
    auto& state = *runtime->m_impl;
    state.scene = &destination;
    state.generation = destination.GetRenderSceneGeneration();
    ++state.epoch;
    state.retiredScene = &destination;
    state.retiredGeneration = state.generation;
    if (state.sourceTicket) {
        state.sourceTicket->canceled.store(true, std::memory_order_relaxed);
    }
    state.sourceTicket.reset();
    state.sourcePending = false;
    for (auto& cell : state.cells) {
        state.Cancel(cell);
        cell.state = cell.resident == WorldCellRepresentation::UNLOADED ? WorldCellLoadState::UNLOADED : WorldCellLoadState::RESIDENT;
    }
}
void UpdateWorldPartitionRuntime(Scene& scene, renderer::ResourceManager* resources, bool playing)
{
    // 有効な制御コンポーネントを 1 つだけ探す。複数あると制御元が決まらないため、診断を残して何もしない。
    WorldPartitionComponent* component = nullptr;
    if (!WorldPartitionRuntime::Impl::FindController(scene, component)) {
        GetWorldPartitionRuntime(scene).m_impl->ReportHostDiagnostic("Only one active WorldPartitionComponent may control a Scene");
        return;
    }
    // 制御コンポーネントが無い、マニフェスト未指定、またはエディターでストリーミングしない設定なら、実行状態を初期化して終える。
    if (!component || component->manifestPath.empty() || (!playing && !component->streamInEditor)) {
        const auto found = Services().find(&scene);
        if (found != Services().end()) {
            found->second->Reset();
        }
        return;
    }
    // 以降で Scene が変わってもコンポーネントの値が変わらないよう、コピーを使う。
    const auto componentSnapshot = *component;
    auto& runtime = GetWorldPartitionRuntime(scene);
    const auto retained = RetainService(&runtime);
    (void)retained;
    if (runtime.m_impl->hostDiagnostic) {
        runtime.m_impl->diagnostic.clear();
        runtime.m_impl->hostDiagnostic = false;
    }
    const auto settings = WorldPartitionRuntime::Impl::SettingsFromComponent(componentSnapshot, playing);
    if (!WorldPartitionRuntime::Impl::ReconfigureIfChanged(runtime, scene, componentSnapshot, settings)) {
        return;
    }
    FlushWorldTransforms(scene);
    math::Vector3 source{};
    if (!runtime.m_impl->ResolveStreamingSource(scene, componentSnapshot, source)) {
        return;
    }
    runtime.Update(source, resources);
}
}
