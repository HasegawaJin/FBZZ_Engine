/// @file    AssetUsage.cpp
/// @brief   ファイルごとに参照を読んで辺を作り、起点から幅優先でたどる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "AssetUsage.hpp"
#include "AuditInventory.hpp"
#include "ReferenceResolver.hpp"
#include "Asset/References/StoredDocument.hpp"
#include "Asset/References/StoredReferences.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterSettings.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace fbzz::editor::assetaudit {
namespace {

/// @brief ファイルに書かれた参照の読み方。
enum class OwnerFormat {
    NONE,  ///< 参照を持たない。
    ASSET, ///< 参照の書き方が決まっているアセットファイル。
    TEXT,  ///< スクリプトやデータファイル。
};

OwnerFormat OwnerFormatOf(const AuditFile& file)
{
    if (assetrefs::StoredOwnerKind(util::path_util::GetExtension(file.key))) {
        return OwnerFormat::ASSET;
    }
    switch (file.kind) {
    case asset::AssetKind::Script:
    case asset::AssetKind::DataFile:
    case asset::AssetKind::TextFile:
    case asset::AssetKind::Unknown:
        return OwnerFormat::TEXT;
    default:
        return OwnerFormat::NONE;
    }
}

/// @brief ほかから参照されていなくても使われるファイルか。
bool IsUsageRoot(const AuditFile& file)
{
    // C# は配布しないフォルダーにあっても、コンパイルした結果が動く。共有のエディター設定は、アプリのアイコンやビルドに含めるシーンを指す。
    if (file.key.ends_with(".cs") || file.key == "assets/editorconfig/editor_settings.toml") {
        return true;
    }
    if (!file.packaged) {
        return false;
    }
    switch (file.kind) {
    case asset::AssetKind::Scene:
    case asset::AssetKind::Script:
    case asset::AssetKind::DataFile:
    case asset::AssetKind::TextFile:
    case asset::AssetKind::Unknown:
        return true;
    default:
        return false;
    }
}

/// @brief 参照されていなければ «使っていない» と言える種別か。
bool IsReportedKind(asset::AssetKind kind)
{
    switch (kind) {
    // シーンは起点。コードとデータは、読み方がファイルごとに違うので判定しない。
    case asset::AssetKind::Unknown:
    case asset::AssetKind::Scene:
    case asset::AssetKind::Shader:
    case asset::AssetKind::CppSource:
    case asset::AssetKind::Script:
    case asset::AssetKind::DataFile:
    case asset::AssetKind::TextFile:
    case asset::AssetKind::Meta:
    // 原本から作り直せる生成物。
    case asset::AssetKind::BakedModel:
    case asset::AssetKind::Skeleton:
    // ブラシや生成規則は編集のときに使うもので、シーンからは参照されない。
    case asset::AssetKind::TerrainPaint:
    case asset::AssetKind::TerrainMix:
    case asset::AssetKind::Pcg:
    case asset::AssetKind::AvatarMaskPreset:
        return false;
    default:
        return true;
    }
}

/// @brief 参照を読みながら、ファイルどうしの辺を作る。
class UsageGraph {
public:
    /// @param[in] fileCount 一覧にあるファイルの数。
    /// @param[in] resolver 文字列をファイルへ引き当てる。このオブジェクトより長く生きていること。
    UsageGraph(std::size_t fileCount, ReferenceResolver& resolver)
        : m_resolver(resolver), m_targets(fileCount), m_used(fileCount, false)
    {
    }

    /// @brief ファイルに書かれた文字列を、そのファイルから出る辺にする。
    void Connect(std::size_t owner, const std::vector<assetrefs::StoredString>& strings, ReferenceSource source)
    {
        for (const auto& text : strings) {
            const auto& targets = m_resolver.Resolve(text.value, source);
            m_targets[owner].insert(m_targets[owner].end(), targets.begin(), targets.end());
        }
        // 同じ素材を何度も指すシーンで辺が増え続けないよう、ファイルごとに重複を落とす。
        auto& edges = m_targets[owner];
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    }

    /// @brief ファイルを起点に加える。
    void AddRoot(std::size_t index)
    {
        if (!m_used[index]) {
            m_used[index] = true;
            m_queue.push_back(index);
        }
    }

    /// @brief プロジェクトの設定に書かれた文字列が指すファイルを起点に加える。
    void AddRoots(const std::vector<assetrefs::StoredString>& strings)
    {
        for (const auto& text : strings) {
            for (const std::size_t target : m_resolver.Resolve(text.value, ReferenceSource::TEXT)) {
                AddRoot(target);
            }
        }
    }

    /// @brief 起点からたどれるファイル全てに印を付け、結果へ移す。
    void Trace(AssetUsage& usage)
    {
        for (std::size_t cursor = 0; cursor < m_queue.size(); ++cursor) {
            for (const std::size_t target : m_targets[m_queue[cursor]]) {
                AddRoot(target);
            }
        }
        usage.referrers.assign(m_targets.size(), std::nullopt);
        for (std::size_t owner = 0; owner < m_targets.size(); ++owner) {
            for (const std::size_t target : m_targets[owner]) {
                if (target != owner && !usage.referrers[target]) {
                    usage.referrers[target] = owner;
                }
            }
        }
        usage.used = std::move(m_used);
    }

private:
    ReferenceResolver& m_resolver; ///< 文字列をファイルへ引き当てる。
    std::vector<std::vector<std::size_t>> m_targets; ///< ファイルごとの参照先。
    std::vector<bool> m_used; ///< たどり着いたファイルの印。
    std::vector<std::size_t> m_queue; ///< たどり着いた順に並べた、これから参照先を見るファイル。
};

/// @brief 参照を持つ形式なのに読めなかったファイルを記録する。
/// @param[in] state 読んだ結果。
/// @param[in] path 表示用のパス。
/// @param[in,out] coverage 記録する先。
/// @return 中の文字列を使えるなら true。
bool RecordOwner(assetrefs::StoredReadState state, const std::string& path, AuditCoverage& coverage)
{
    if (state != assetrefs::StoredReadState::OK) {
        coverage.unreadable.push_back(path);
        return false;
    }
    ++coverage.references;
    return true;
}

/// @brief 参照の書き方が決まっているアセットファイルを読む。
void ReadAssetOwner(const AuditInventory& inventory, std::size_t index, UsageGraph& graph, AssetUsage& usage, AuditCoverage& coverage)
{
    const AuditFile& file = inventory.Files()[index];
    if (!HoldsMeshPlacements(file.kind)) {
        const auto stored = assetrefs::ReadStoredFile(inventory.AbsolutePath(index));
        if (RecordOwner(stored.state, file.path, coverage)) {
            graph.Connect(index, stored.strings, ReferenceSource::ASSET);
        }
        return;
    }
    // メッシュを置くファイルは、参照と LOD を 1 回の解析で取り出す。
    const auto document = assetrefs::ReadStoredDocument(inventory.AbsolutePath(index));
    if (!RecordOwner(document.state, file.path, coverage)) {
        return;
    }
    std::vector<assetrefs::StoredString> strings;
    // 上限で飛ばした項目があっても、読めた分の参照は使う。
    static_cast<void>(assetrefs::CollectStoredStrings(document.table, strings));
    graph.Connect(index, strings, ReferenceSource::ASSET);
    CollectMeshPlacements(document, file.kind, index, usage.placements);
}

/// @brief .meta に書かれた参照を、素材本体の参照として加える。モデルの .meta は、差し替えたマテリアルを指す。
void ReadSidecar(const AuditInventory& inventory, std::size_t index, UsageGraph& graph)
{
    const auto document = assetrefs::ReadStoredDocument(asset::MetaSidecarPath(inventory.AbsolutePath(index)));
    std::vector<assetrefs::StoredString> strings;
    static_cast<void>(assetrefs::CollectStoredStrings(document.table, strings));
    graph.Connect(index, strings, ReferenceSource::ASSET);
}

/// @brief 取り込みで作られたマテリアルなどの参照を、原本のモデルの参照として加える。
/// @param[in] directory `Library/Baked/<原本の GUID>/`。
void ReadBakedOutputs(const std::filesystem::path& directory, const ReferenceResolver& resolver, UsageGraph& graph)
{
    const std::string guid = util::path_util::ToUtf8(directory.filename());
    const std::string sourcePath = asset::AssetDatabase::PathFromGuid(guid);
    const auto source = sourcePath.empty() ? std::nullopt : resolver.FromAbsolutePath(sourcePath);
    if (!source) {
        return;
    }
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(directory, error);
    for (const std::filesystem::recursive_directory_iterator end; !error && iterator != end; iterator.increment(error)) {
        const std::string path = util::path_util::ToUtf8(iterator->path());
        std::error_code entryError;
        if (iterator->is_regular_file(entryError) && assetrefs::StoredOwnerKind(util::path_util::GetExtension(path))) {
            graph.Connect(*source, assetrefs::ReadStoredFile(path).strings, ReferenceSource::ASSET);
        }
    }
}

std::vector<std::filesystem::path> ListEntries(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> entries;
    std::error_code error;
    std::filesystem::directory_iterator iterator(directory, error);
    for (const std::filesystem::directory_iterator end; !error && iterator != end; iterator.increment(error)) {
        entries.push_back(iterator->path());
    }
    return entries;
}

/// @brief マテリアルを割り当てていないエフェクトやメッシュを描くために、エンジンが名前で読む素材を並べる。
/// @note 使っていることがどの保存ファイルにも書かれないので、起点に加えないと «使っていない» と判定してしまう。
std::vector<assetrefs::StoredString> EngineFallbackMaterials()
{
    // VFX のメッシュと手続きメッシュの既定マテリアルは、どちらもこのフォルダーにある。
    constexpr const char* FALLBACK_FOLDER = "Assets/Materials/Fallback";
    return {{FALLBACK_FOLDER, {}, 0}, {scene::PARTICLE_FALLBACK_MATERIAL, {}, 0}};
}

} // namespace

AssetUsage TraceAssetUsage(const AuditInventory& inventory, ReferenceResolver& resolver, AuditProgress& progress,
    const std::stop_token& stop, AuditCoverage& coverage)
{
    const auto& files = inventory.Files();
    const auto baked = ListEntries(util::path_util::FromUtf8(inventory.AbsolutePath("Library/Baked")));
    AssetUsage usage;
    UsageGraph graph(files.size(), resolver);
    progress.Begin(AuditStage::REFERENCES, files.size() + baked.size());

    for (std::size_t index = 0; index < files.size() && !stop.stop_requested(); ++index, progress.Step()) {
        const AuditFile& file = files[index];
        switch (OwnerFormatOf(file)) {
        case OwnerFormat::ASSET:
            ReadAssetOwner(inventory, index, graph, usage, coverage);
            break;
        case OwnerFormat::TEXT: {
            const auto stored = assetrefs::ReadStoredFile(inventory.AbsolutePath(index));
            // 拡張子の分からないファイルは、読めなくても参照を見落としたとは言えないので数えない。
            if (file.kind == asset::AssetKind::Unknown || RecordOwner(stored.state, file.path, coverage)) {
                graph.Connect(index, stored.strings, ReferenceSource::TEXT);
            }
            break;
        }
        case OwnerFormat::NONE:
            break;
        }
        if (file.hasMeta) {
            ReadSidecar(inventory, index, graph);
        }
        if (IsUsageRoot(file)) {
            graph.AddRoot(index);
        }
    }
    for (std::size_t index = 0; index < baked.size() && !stop.stop_requested(); ++index, progress.Step()) {
        ReadBakedOutputs(baked[index], resolver, graph);
    }

    // 起動するシーンや既定のフォントは、プロジェクト設定だけが指すことがある。
    for (const auto& settings : ListEntries(util::path_util::FromUtf8(inventory.AbsolutePath("ProjectSettings")))) {
        const std::string path = util::path_util::ToUtf8(settings);
        if (asset::ClassifyAssetPath(path) == asset::AssetKind::DataFile) {
            const auto stored = assetrefs::ReadStoredFile(path);
            if (RecordOwner(stored.state, "ProjectSettings/" + util::path_util::ToUtf8(settings.filename()), coverage)) {
                graph.AddRoots(stored.strings);
            }
        }
    }
    graph.AddRoots(EngineFallbackMaterials());
    graph.Trace(usage);
    return usage;
}

std::vector<UnusedAsset> ListUnusedAssets(const AuditInventory& inventory, const AssetUsage& usage)
{
    const auto& files = inventory.Files();
    std::vector<UnusedAsset> unused;
    for (std::size_t index = 0; index < files.size(); ++index) {
        const AuditFile& file = files[index];
        if (usage.used[index] || !file.packaged || !IsReportedKind(file.kind)) {
            continue;
        }
        const auto referrer = usage.referrers[index];
        unused.push_back({file.path, file.kind, file.bytes, referrer ? files[*referrer].path : std::string{}});
    }
    std::stable_sort(unused.begin(), unused.end(),
        [](const UnusedAsset& left, const UnusedAsset& right) { return left.bytes > right.bytes; });
    return unused;
}

} // namespace fbzz::editor::assetaudit
