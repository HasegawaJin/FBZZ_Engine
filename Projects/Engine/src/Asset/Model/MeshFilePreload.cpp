/// @file    MeshFilePreload.cpp
/// @brief   .mesh の先読み。共有ワーカーが読み、同期ロードが受け取る。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#include "MeshFilePreload.hpp"

#include "../AssetManagerState.hpp"
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::asset::detail {
namespace {

constexpr std::string_view ASSETS_PREFIX = "Assets/"; ///< プロジェクト相対の参照の先頭。
constexpr std::string_view MESH_EXTENSION = ".mesh"; ///< 先に読むメッシュの拡張子。
constexpr std::string_view INSTANCES_EXTENSION = ".meshinstances"; ///< 先に開いておく配置データの拡張子。
constexpr size_t MAX_READERS = 8; ///< 並べて読むワーカーの上限。これ以上並べても、検査とディスクの側が詰まる。

/// @note 同期ロードはメインスレッドだけが使う。別のスレッドの読み込みへ結果が混ざらないように、スレッドごとに持つ。
thread_local MeshFilePreload* s_innermost = nullptr;

/// @brief ストアが既に知っている (読み込み済み、または失敗と分かっている) アセットか。
/// @param[in] relative `Assets/` より後ろのパス。
/// @note 参照の解決はディスクを何度も調べるので、ここでは通さない。キーは AssetManager::CanonicalKey と同じ «Assets/ + 小文字» になる。
template<typename T>
bool IsKnownAsset(const std::string& relative)
{
    return AssetStore<T>::Get().cache.contains(std::string(ASSETS_PREFIX) + util::StringUtils::ToLowerCopy(relative));
}

/// @brief まだ読んでいないファイルのパスを、使う順に重複なく並べる。
/// @tparam T 参照が指すアセットの型。
/// @param[in] references アセットの参照。
/// @param[in] extension 対象にする拡張子。
template<typename T>
std::vector<std::string> SelectNewFiles(const std::vector<std::string>& references, std::string_view extension)
{
    std::vector<std::string> files;
    std::unordered_set<std::string_view> seen;
    for (const std::string& reference : references) {
        if (!reference.starts_with(ASSETS_PREFIX) || !reference.ends_with(extension) || !seen.insert(reference).second) {
            continue;
        }
        const std::string relative = reference.substr(ASSETS_PREFIX.size());
        if (!IsKnownAsset<T>(relative)) {
            files.push_back(GetAssetManagerState().basePath + relative);
        }
    }
    return files;
}

/// @brief ファイルを一度開いて読み、中身は捨てる。無いファイルでは何も起きない。
void WarmFile(const std::string& path)
{
    std::vector<uint8_t> unused;
    (void)util::file_io::ReadBinary(util::path_util::FromUtf8(path), unused);
}

} // namespace

/// @brief ワーカーと受け取り側が共有する仕事の表。
/// @note 先読みの破棄後に順番が回ってきたワーカーも触るので、shared_ptr で持つ。
class MeshFilePreload::Batch {
public:
    /// @param[in] warmFiles 開いて読むだけのファイル。メッシュより先に回す。
    /// @param[in] meshFiles 読むメッシュ。
    Batch(std::vector<std::string> warmFiles, std::vector<std::string> meshFiles)
        : m_warmFiles(std::move(warmFiles))
        , m_meshes(meshFiles.size())
    {
        for (size_t index = 0; index < m_meshes.size(); ++index) {
            m_indices.emplace(util::StringUtils::ToLowerCopy(meshFiles[index]), index);
            m_meshes[index].path = std::move(meshFiles[index]);
        }
    }

    [[nodiscard]] size_t Count() const { return m_warmFiles.size() + m_meshes.size(); }

    /// @brief ワーカー: 残りが無くなるまで、1 本ずつ引き受けて読む。
    void Run();
    /// @brief これから始まる分をやめ、読んでいる最中の分が終わるまで待つ。
    void Stop();
    /// @brief メッシュを受け取る。まだ始まっていなければ、ワーカーの分から外す。
    /// @param[in] key 小文字にしたパス。
    std::optional<DecodedMeshFile> Take(const std::string& key);

private:
    enum class Stage : uint8_t { WAITING, READING, READY, TAKEN };
    struct MeshEntry {
        std::string path; ///< 読むファイルのパス。
        Stage stage = Stage::WAITING; ///< 進み具合。m_mutex で守る。
        DecodedMeshFile result; ///< 読んだ結果。READING の間はワーカー、それ以外は m_mutex で守る。
    };
    /// @brief 引き受けた 1 本。壊れるときに終わりを知らせるので、途中で例外が出ても待つ側は進む。
    class Job {
    public:
        explicit Job(Batch& batch) : m_batch(batch) { m_batch.Begin(*this); }
        ~Job() { m_batch.Finish(*this); }
        Job(const Job&) = delete;
        Job& operator=(const Job&) = delete;

        const std::string* warmFile = nullptr; ///< 開いて読むだけのファイル。メッシュの番なら null。
        MeshEntry* mesh = nullptr; ///< 読むメッシュ。両方 null なら、もう残っていない。
    private:
        Batch& m_batch; ///< 引き受けた仕事の表。
    };

    void Begin(Job& job);
    void Finish(const Job& job);

    std::vector<std::string> m_warmFiles; ///< 開いて読むだけのファイル。作った後は変えない。
    std::vector<MeshEntry> m_meshes; ///< 読むメッシュ。要素の数は変えない。
    std::unordered_map<std::string, size_t> m_indices; ///< 小文字のパスから m_meshes の番号を引く表。作った後は変えない。
    std::mutex m_mutex; ///< 以下と MeshEntry::stage を守る。
    std::condition_variable m_finished; ///< 1 本終わるたびに知らせる。
    size_t m_nextWarmFile = 0; ///< 次に引き受けるファイル。
    size_t m_nextMesh = 0; ///< 次に引き受けるメッシュ。
    size_t m_reading = 0; ///< 読んでいる最中の数。
};

void MeshFilePreload::Batch::Begin(Job& job)
{
    const std::lock_guard lock(m_mutex);
    if (m_nextWarmFile < m_warmFiles.size()) {
        job.warmFile = &m_warmFiles[m_nextWarmFile++];
        ++m_reading;
        return;
    }
    while (m_nextMesh < m_meshes.size()) {
        MeshEntry& entry = m_meshes[m_nextMesh++];
        if (entry.stage == Stage::WAITING) {
            entry.stage = Stage::READING;
            job.mesh = &entry;
            ++m_reading;
            return;
        }
    }
}

void MeshFilePreload::Batch::Finish(const Job& job)
{
    if (!job.warmFile && !job.mesh) {
        return;
    }
    {
        const std::lock_guard lock(m_mutex);
        if (job.mesh) {
            job.mesh->stage = Stage::READY;
        }
        --m_reading;
    }
    m_finished.notify_all();
}

void MeshFilePreload::Batch::Run()
{
    while (true) {
        const Job job(*this);
        if (job.warmFile) {
            WarmFile(*job.warmFile);
        } else if (job.mesh) {
            // 参照の解決は .meta の GUID を読む。同じ検査待ちなので、こちらで済ませておく。
            WarmFile(MetaSidecarPath(job.mesh->path));
            job.mesh->result = DecodeMeshFile(job.mesh->path);
        } else {
            return;
        }
    }
}

void MeshFilePreload::Batch::Stop()
{
    std::unique_lock lock(m_mutex);
    m_nextWarmFile = m_warmFiles.size();
    m_nextMesh = m_meshes.size();
    m_finished.wait(lock, [this] { return m_reading == 0; });
}

std::optional<DecodedMeshFile> MeshFilePreload::Batch::Take(const std::string& key)
{
    const auto found = m_indices.find(key);
    if (found == m_indices.end()) {
        return std::nullopt;
    }
    MeshEntry& entry = m_meshes[found->second];
    std::unique_lock lock(m_mutex);
    m_finished.wait(lock, [&entry] { return entry.stage != Stage::READING; });
    const bool ready = entry.stage == Stage::READY;
    entry.stage = Stage::TAKEN;
    // メモリ不足などで中断した分は、理由も中身も無い。呼んだ側が読み直して、いつもの経路で失敗を扱う。
    if (!ready || (!entry.result.mesh && entry.result.error.empty())) {
        return std::nullopt;
    }
    return std::move(entry.result);
}

MeshFilePreload::MeshFilePreload(const MeshPreloadRequest& request)
    : m_outer(std::exchange(s_innermost, this))
{
    const size_t workers = static_cast<size_t>((std::max)(TaskSystem::WorkerCount(), 0));
    if (workers == 0) {
        return;
    }
    std::vector<std::string> warmFiles = SelectNewFiles<MeshInstancesAsset>(request.instanceSets, INSTANCES_EXTENSION);
    std::vector<std::string> meshFiles = SelectNewFiles<Model>(request.meshes, MESH_EXTENSION);
    // 先頭の 1 本は、呼んだ側がすぐに読み始める。ワーカーへ渡すと、起きるのを待つ分だけ遅くなる。
    if (!meshFiles.empty()) {
        meshFiles.erase(meshFiles.begin());
    }
    if (warmFiles.empty() && meshFiles.empty()) {
        return;
    }
    m_batch = std::make_shared<Batch>(std::move(warmFiles), std::move(meshFiles));
    const size_t readers = (std::min)({ MAX_READERS, workers, m_batch->Count() });
    for (size_t reader = 0; reader < readers; ++reader) {
        (void)TaskSystem::Submit([batch = m_batch] { batch->Run(); });
    }
}

MeshFilePreload::~MeshFilePreload()
{
    s_innermost = m_outer;
    if (m_batch) {
        m_batch->Stop();
    }
}

std::optional<DecodedMeshFile> MeshFilePreload::Take(const std::string& absPath)
{
    if (!s_innermost) {
        return std::nullopt;
    }
    const std::string key = util::StringUtils::ToLowerCopy(absPath);
    for (const MeshFilePreload* preload = s_innermost; preload; preload = preload->m_outer) {
        if (!preload->m_batch) {
            continue;
        }
        if (auto result = preload->m_batch->Take(key)) {
            return result;
        }
    }
    return std::nullopt;
}

} // namespace fbzz::asset::detail
