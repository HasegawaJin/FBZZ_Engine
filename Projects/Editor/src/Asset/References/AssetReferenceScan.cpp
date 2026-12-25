/// @file    AssetReferenceScan.cpp
/// @brief   保存済みファイルの文字列を対象と照合し、参照の根拠を段階的に集める。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include "AssetReferenceScan.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

namespace fbzz::editor::assetrefs {
namespace {

constexpr size_t MAX_CANDIDATES = 8192;
constexpr size_t MAX_EVIDENCE = 4096;
constexpr size_t MAX_METADATA_BYTES = 64 * 1024;
/// @brief 待って調べるときに、まとめて読む件数。
constexpr size_t FINISH_BATCH_FILES = 64;

std::string PathKey(std::string value, const std::string& root)
{
    std::replace(value.begin(), value.end(), '\\', '/');
    auto path = util::path_util::FromUtf8(value);
    if (!path.is_absolute()) {
        path = util::path_util::FromUtf8(root) / path;
    }
    return util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(path.lexically_normal()));
}

bool IsImage(std::string_view path)
{
    const asset::AssetKind kind = asset::ClassifyAssetPath(path);
    return asset::IsImageSourceKind(kind) || kind == asset::AssetKind::Icon;
}

/// @note TexDescSerializer が定義する画像 .meta の別名だけを元画像へ揃える。
std::string SourceBase(std::string base)
{
    if (asset::ClassifyAssetPath(base) != asset::AssetKind::Meta) {
        return base;
    }
    std::string source;
    if (asset::TexDescSerializer::ResolveSourcePath(base, source) && IsImage(source)) {
        return source;
    }
    return base;
}

/// @brief 候補の種別の表示名を返す。調べない形式なら nullptr。
/// @param[in] extension ドット付きの拡張子。
/// @param[in] includeText スクリプトとデータファイルも調べるなら true。
const char* CandidateKind(std::string_view extension, bool includeText)
{
    if (const char* kind = StoredOwnerKind(extension); kind || !includeText) {
        return kind;
    }
    switch (asset::ClassifyAssetExtension(extension)) {
    case asset::AssetKind::Script:
        return "Script";
    case asset::AssetKind::DataFile:
        return "Data file";
    default:
        return nullptr;
    }
}

ImportMetadata ReadMetadata(const std::string& base)
{
    ImportMetadata metadata;
    const std::string path = asset::MetaSidecarPath(base);
    std::error_code error;
    if (!std::filesystem::exists(util::path_util::FromUtf8(path), error) && !error) {
        return metadata;
    }
    std::string text;
    if (ReadStoredText(path, MAX_METADATA_BYTES, text) != StoredReadState::OK) {
        metadata.unreadable = true;
        return metadata;
    }
    const auto parsed = toml::parse(text);
    if (!parsed) {
        metadata.unreadable = true;
        return metadata;
    }
    metadata.sourceDcc = parsed.table()["model"]["source_dcc"].value_or(std::string{});
    metadata.importer = parsed.table()["model"]["importer"].value_or(std::string{});
    metadata.importerVersion = parsed.table()["model"]["importer_version"].value_or(int64_t{-1});
    return metadata;
}

/// @brief ファイルを読んだ結果を、調べた範囲へ数える。
/// @param[in] file 読んだ結果。
/// @param[in,out] coverage 数える先。
/// @return 中の文字列を使えるなら true。
bool CountRead(const StoredFile& file, ScanCoverage& coverage)
{
    coverage.bytesRead += file.bytesRead;
    switch (file.state) {
    case StoredReadState::OVERSIZED:
        ++coverage.oversized;
        coverage.limited = true;
        return false;
    case StoredReadState::UNREADABLE:
        ++coverage.unreadable;
        return false;
    case StoredReadState::MALFORMED:
        ++coverage.malformed;
        return false;
    case StoredReadState::OK:
        break;
    }
    ++coverage.parsed;
    coverage.limited = coverage.limited || file.limited;
    return true;
}

std::vector<std::string> CandidatePaths(const std::vector<AssetSearchEntry>& candidates)
{
    std::vector<std::string> paths;
    paths.reserve(candidates.size());
    for (const AssetSearchEntry& entry : candidates) {
        paths.push_back(entry.absolutePath);
    }
    return paths;
}

} // namespace

void StoredFileReader::Begin(std::vector<std::string> paths, size_t maxFileBytes)
{
    // 前の読み込みは、終わりを待たずに手放す。ワーカーが持つのはパスの写しだけなので、結果が捨てられても壊れない。
    m_batch = {};
    m_paths = std::move(paths);
    m_next = 0;
    m_maxFileBytes = maxFileBytes;
}

std::vector<StoredFile> StoredFileReader::Take(size_t maxFiles)
{
    // 呼ぶのは結果を使うスレッド (画面ならメインスレッド) だけ。ファイルを読むのは TaskSystem のワーカーで、
    // 受け渡しは future 1 つで行う。future は、ワーカーが書いた結果をこちらが読んでよくなる時点を保証する。
    const auto start = [&] {
        const size_t count = (std::min)(maxFiles, m_paths.size() - m_next);
        if (count == 0) {
            return;
        }
        const auto first = m_paths.begin() + static_cast<std::ptrdiff_t>(m_next);
        std::vector<std::string> paths(first, first + static_cast<std::ptrdiff_t>(count));
        m_next += count;
        // ワーカーにはパスの写しだけを渡す。このオブジェクトを触らせないので、読んでいる途中で破棄されてもよい。
        m_batch = TaskSystem::Submit([paths = std::move(paths), maxFileBytes = m_maxFileBytes] {
            std::vector<StoredFile> files;
            files.reserve(paths.size());
            for (const std::string& path : paths) {
                files.push_back(ReadStoredFile(path, maxFileBytes));
            }
            return files;
        });
    };
    if (!m_batch.valid()) {
        start();
    }
    // wait_for(0 秒) は、終わったかを調べるだけで待たない。終わっていなければ、画面を止めずに次の呼び出しへ回す。
    if (!m_batch.valid() || m_batch.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return {};
    }
    auto files = m_batch.get();
    // 受け取った分を調べている間に、次の分を読ませておく。
    start();
    return files;
}

void StoredFileReader::Wait() const
{
    if (m_batch.valid()) {
        m_batch.wait();
    }
}

void Scan::Begin(Request request)
{
    const uint64_t generation = m_report.generation + 1;
    m_report = {};
    m_report.generation = generation;
    m_report.projectRoot = std::move(request.projectRoot);
    m_report.targetPath = std::move(request.targetPath);
    m_report.searchRevision = request.searchRevision;
    m_report.databaseRevision = request.databaseRevision;
    m_candidates.clear();
    m_evidenceCount = 0;
    const SubAssetPath target = SplitSubAssetPath(m_report.targetPath);
    const std::string source = SourceBase(target.base);
    m_targetBase = PathKey(source, m_report.projectRoot);
    m_targetSuffix = target.suffix;
    m_report.metadata = ReadMetadata(source);
    m_targetGuid = m_report.metadata.unreadable ? std::string{}
        : util::StringUtils::ToLowerCopy(asset::AssetDatabase::TryGetGuidFromPath(source));
    const std::string assetsKey = PathKey(asset::ASSETS_DIRECTORY_NAME, m_report.projectRoot) + "/";
    for (auto& entry : request.entries) {
        const std::string key = PathKey(entry.absolutePath, m_report.projectRoot);
        if (!key.starts_with(assetsKey) || key == m_targetBase) {
            continue;
        }
        if (!CandidateKind(entry.extension, request.includeText)) {
            ++m_report.unsupported;
            continue;
        }
        if (m_candidates.size() == MAX_CANDIDATES) {
            m_report.limited = true;
            continue;
        }
        m_candidates.push_back(std::move(entry));
    }
    std::sort(m_candidates.begin(), m_candidates.end(), [](const auto& left, const auto& right) {
        return left.absolutePath < right.absolutePath;
    });
    m_report.candidates = m_candidates.size();
    m_report.finished = m_candidates.empty();
    m_reader.Begin(CandidatePaths(m_candidates), request.maxFileBytes);
}

bool Scan::MatchesSnapshot(const std::string& projectRoot,
                            uint64_t searchRevision, uint64_t databaseRevision) const
{
    return util::path_util::SamePathText(projectRoot, m_report.projectRoot)
        && m_report.searchRevision == searchRevision && m_report.databaseRevision == databaseRevision;
}

const char* Scan::Match(const std::string& value) const
{
    if (asset::AssetDatabase::IsGuidRef(value)) {
        const auto reference = ParseGuidReference(value);
        if (!reference || (!m_targetSuffix.empty() && m_targetSuffix != reference->suffix)) {
            return nullptr;
        }
        if (!m_targetGuid.empty() && reference->guid == m_targetGuid) {
            return "GUID value";
        }
        // 別 GUID の古いパスヒントを、現在の参照先だと誤認させない。
        if (!asset::AssetDatabase::PathFromGuid(reference->guid).empty() || reference->hint.empty()) {
            return nullptr;
        }
        const SubAssetPath hint = SplitSubAssetPath(reference->hint);
        if (PathKey(SourceBase(hint.base), m_report.projectRoot) == m_targetBase) {
            return "Unresolved GUID hint (unverified)";
        }
        return nullptr;
    }
    const SubAssetPath path = SplitSubAssetPath(value);
    const std::string normalized = util::path_util::NormalizePathSeparators(path.base);
    const std::string lower = util::StringUtils::ToLowerCopy(normalized);
    if (!lower.starts_with("assets/") && !lower.starts_with("library/")
        && !util::path_util::FromUtf8(normalized).is_absolute()) {
        return nullptr;
    }
    if (!m_targetSuffix.empty() && m_targetSuffix != path.suffix) {
        return nullptr;
    }
    return PathKey(SourceBase(normalized), m_report.projectRoot) == m_targetBase ? "Path value" : nullptr;
}

void Scan::Collect(const AssetSearchEntry& entry, const StoredFile& file)
{
    Owner owner{entry.absolutePath, CandidateKind(entry.extension, true), {}, {}};
    for (const StoredString& text : file.strings) {
        const char* kind = Match(text.value);
        if (!kind) {
            continue;
        }
        if (m_evidenceCount >= MAX_EVIDENCE) {
            m_report.limited = true;
            break;
        }
        owner.evidence.push_back({text.field, kind, text.line});
        ++m_evidenceCount;
        if (std::string_view(kind).starts_with("Unresolved")) {
            ++m_report.unresolvedHints;
        }
    }
    if (!owner.evidence.empty()) {
        owner.metadata = ReadMetadata(entry.absolutePath);
        m_report.owners.push_back(std::move(owner));
    }
}

void Scan::Advance(size_t maxFiles)
{
    if (m_report.finished) {
        return;
    }
    for (const StoredFile& file : m_reader.Take(maxFiles)) {
        const AssetSearchEntry& entry = m_candidates[m_report.processed++];
        if (CountRead(file, m_report)) {
            Collect(entry, file);
        }
        if (m_evidenceCount >= MAX_EVIDENCE) {
            m_report.limited = true;
            m_report.finished = true;
            return;
        }
    }
    m_report.finished = m_report.processed == m_candidates.size();
}

void Scan::Finish()
{
    while (!m_report.finished) {
        Advance(FINISH_BATCH_FILES);
        m_reader.Wait();
    }
}

namespace {

std::string CanonicalPath(const std::string& path)
{
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    const auto canonical = std::filesystem::weakly_canonical(util::path_util::FromUtf8(path), error);
    return error ? "" : util::path_util::ToUtf8(canonical);
}

std::string DisplayPath(const std::string& path, const std::string& project)
{
    const auto relative = util::path_util::FromUtf8(path).lexically_relative(util::path_util::FromUtf8(project));
    if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..") {
        return util::path_util::ToUtf8(relative);
    }
    return path;
}

const char* GraphKind(const std::string& path)
{
    if (path.empty()) {
        return "Unknown";
    }
    if (const auto* kind = StoredOwnerKind(util::path_util::GetExtension(path))) {
        return kind;
    }
    return "Asset";
}

GraphNodeState FileState(const std::string& path)
{
    if (path.empty()) {
        return GraphNodeState::MISSING_PATH;
    }
    std::error_code error;
    const auto status = std::filesystem::status(util::path_util::FromUtf8(path), error);
    if (status.type() == std::filesystem::file_type::not_found) {
        return GraphNodeState::MISSING_PATH;
    }
    if (!error && (std::filesystem::is_regular_file(status) || std::filesystem::is_directory(status))) {
        return GraphNodeState::RESOLVED;
    }
    return GraphNodeState::UNVERIFIED;
}

std::string StoredGuid(const std::string& path)
{
    std::string text;
    if (ReadStoredText(asset::MetaSidecarPath(path), MAX_METADATA_BYTES, text) != StoredReadState::OK) {
        return {};
    }
    const auto parsed = toml::parse(text);
    return parsed ? NormalizeGraphGuid(parsed.table()["meta"]["guid"].value_or(std::string{})) : "";
}

GraphDirection TraceGraph(const GraphReport& report, bool incoming)
{
    std::vector<std::vector<size_t>> adjacent(report.nodes.size());
    for (size_t index = 0; index < report.edges.size(); ++index) {
        const auto& edge = report.edges[index];
        adjacent[incoming ? edge.target : edge.source].push_back(index);
    }
    GraphDirection result;
    std::vector<bool> visited(report.nodes.size(), false);
    std::vector<std::pair<size_t, size_t>> queue{{report.root, 0}};
    visited[report.root] = true;
    for (size_t cursor = 0; cursor < queue.size(); ++cursor) {
        const auto [node, distance] = queue[cursor];
        if (distance == report.maxDepth) {
            result.depthLimited = result.depthLimited || !adjacent[node].empty();
            continue;
        }
        for (size_t index : adjacent[node]) {
            const auto& edge = report.edges[index];
            const auto targetState = report.nodes[edge.target].state;
            const auto next = incoming ? edge.source : edge.target;
            result.hops.push_back({index, distance + 1});
            if (targetState == GraphNodeState::MISSING_GUID || targetState == GraphNodeState::MISSING_PATH) {
                ++result.brokenCount;
            }
            if (targetState == GraphNodeState::UNVERIFIED) {
                ++result.unverifiedCount;
            }
            if (visited[next]) {
                continue;
            }
            visited[next] = true;
            queue.emplace_back(next, distance + 1);
        }
    }
    result.relatedCount = queue.size() - 1;
    return result;
}
} // namespace

void GraphScan::Begin(GraphRequest request, size_t maxDepth)
{
    m_report = {};
    m_report.projectRoot = std::move(request.projectRoot);
    m_report.searchRevision = request.searchRevision;
    m_report.databaseRevision = request.databaseRevision;
    m_report.maxDepth = maxDepth;
    m_projectDirectory = CanonicalPath(m_report.projectRoot);
    m_assetsDirectory = PathKey(asset::ASSETS_DIRECTORY_NAME, m_projectDirectory) + "/";
    m_bakedDirectory = PathKey("Library/Baked", m_projectDirectory) + "/";
    m_candidates.clear();
    m_guidNodes.clear();
    m_pathNodes.clear();
    m_report.root = AddGuidNode(request.guid);
    for (auto& entry : request.entries) {
        if (!PathKey(entry.absolutePath, m_projectDirectory).starts_with(m_assetsDirectory)) {
            continue;
        }
        if (!StoredOwnerKind(entry.extension)) {
            ++m_report.unsupported;
            continue;
        }
        if (m_candidates.size() == MAX_CANDIDATES) {
            m_report.limited = true;
            break;
        }
        m_candidates.push_back(std::move(entry));
    }
    std::sort(m_candidates.begin(), m_candidates.end(), [](const auto& left, const auto& right) {
        return left.absolutePath < right.absolutePath;
    });
    m_report.candidates = m_candidates.size();
    m_reader.Begin(CandidatePaths(m_candidates), MAX_STORED_FILE_BYTES);
    if (m_candidates.empty()) {
        Complete();
    }
}

size_t GraphScan::AddNode(GraphNode node)
{
    const auto index = m_report.nodes.size();
    if (!node.guid.empty()) {
        m_guidNodes.emplace(node.guid, index);
    }
    if (!node.path.empty()) {
        m_pathNodes.emplace(PathKey(node.path, m_projectDirectory), index);
    }
    m_report.nodes.push_back(std::move(node));
    return index;
}

std::optional<size_t> GraphScan::FindGuidNode(const std::string& guid) const
{
    if (const auto found = m_guidNodes.find(guid); found != m_guidNodes.end()) {
        return found->second;
    }
    return std::nullopt;
}

std::optional<size_t> GraphScan::FindPathNode(const std::string& path) const
{
    const auto key = PathKey(path, m_projectDirectory);
    if (const auto found = m_pathNodes.find(key); found != m_pathNodes.end()) {
        return found->second;
    }
    return std::nullopt;
}

size_t GraphScan::AddGuidNode(const std::string& guid)
{
    const auto indexedPath = asset::AssetDatabase::PathFromGuid(guid);
    const auto state = FileState(indexedPath);
    if (state == GraphNodeState::MISSING_PATH) {
        return AddNode({guid, {}, "Unknown", GraphNodeState::MISSING_GUID});
    }
    const auto path = CanonicalPath(indexedPath);
    if (path.empty()) {
        return AddNode({guid, {}, "Unknown", GraphNodeState::UNVERIFIED});
    }
    const auto key = PathKey(path, m_projectDirectory);
    if (const auto found = m_pathNodes.find(key); found != m_pathNodes.end() && m_report.nodes[found->second].guid.empty()) {
        m_report.nodes[found->second].guid = guid;
        m_guidNodes.emplace(guid, found->second);
        return found->second;
    }
    return AddNode({guid, DisplayPath(path, m_projectDirectory), GraphKind(path), state});
}

size_t GraphScan::AddPathNode(const std::string& path)
{
    const auto key = PathKey(path, m_projectDirectory);
    auto resolved = CanonicalPath(path);
    const auto resolvedKey = PathKey(resolved, m_projectDirectory);
    if (resolved.empty() || (!resolvedKey.starts_with(m_assetsDirectory) && !resolvedKey.starts_with(m_bakedDirectory))) {
        return AddNode({{}, DisplayPath(path, m_projectDirectory), GraphKind(path), GraphNodeState::UNVERIFIED});
    }

    auto state = FileState(resolved);
    if (state == GraphNodeState::MISSING_PATH && key.starts_with(m_assetsDirectory)) {
        // 旧形式のパスには既存の移動別名と共有 SDK アセットの解決規則が適用される。
        const auto legacy = CanonicalPath(asset::AssetManager::ResolveAssetPath(DisplayPath(path, m_projectDirectory)));
        if (FileState(legacy) == GraphNodeState::RESOLVED) {
            resolved = legacy;
            state = GraphNodeState::RESOLVED;
        }
    }
    const auto canonicalKey = PathKey(resolved, m_projectDirectory);
    size_t index = m_report.nodes.size();
    if (const auto found = m_pathNodes.find(canonicalKey); found != m_pathNodes.end()) {
        index = found->second;
    } else if (state == GraphNodeState::RESOLVED) {
        // 保存済み meta を読むだけ。索引に別アセットが登録された GUID は owner に割り当てない。
        const auto guid = StoredGuid(resolved);
        if (!guid.empty() && util::path_util::SamePathText(CanonicalPath(asset::AssetDatabase::PathFromGuid(guid)), resolved)) {
            const auto existing = FindGuidNode(guid);
            index = existing ? *existing : AddGuidNode(guid);
        }
    }
    if (index == m_report.nodes.size()) {
        index = AddNode({{}, DisplayPath(resolved, m_projectDirectory), GraphKind(resolved), state});
    }
    m_pathNodes.emplace(key, index);
    return index;
}

bool GraphScan::ConnectTarget(const std::string& value, GraphEdge& edge)
{
    if (asset::AssetDatabase::IsGuidRef(value)) {
        const auto reference = ParseGuidReference(value);
        if (!reference) {
            return false;
        }
        const auto existing = FindGuidNode(reference->guid);
        edge.target = existing ? *existing : AddGuidNode(reference->guid);
        edge.kind = "guid";
        edge.suffix = reference->suffix;
        edge.hint = reference->hint;
        return true;
    }

    // GUID でない値は、プロジェクトの中を指すパスだけを参照とみなす。
    const auto normalized = util::path_util::NormalizePathSeparators(value);
    const auto lower = util::StringUtils::ToLowerCopy(normalized);
    const bool projectPath = lower.starts_with("assets/") || lower.starts_with("library/baked/");
    if (!projectPath && !normalized.starts_with('/') && (normalized.size() < 2 || normalized[1] != ':')) {
        return false;
    }
    if (std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32; })) {
        return false;
    }
    const auto parts = SplitSubAssetPath(normalized);
    const auto base = SourceBase(parts.base);
    auto absolute = util::path_util::FromUtf8(base);
    if (absolute.is_relative()) {
        if (!projectPath || absolute.has_root_path()) {
            return false;
        }
        absolute = util::path_util::FromUtf8(m_projectDirectory) / absolute;
    }
    const auto target = util::path_util::ToUtf8(absolute.lexically_normal());
    const auto key = PathKey(target, m_projectDirectory);
    const auto extension = util::StringUtils::ToLowerCopy(util::path_util::GetExtension(target));
    if ((!key.starts_with(m_assetsDirectory) && !key.starts_with(m_bakedDirectory))
        || extension.size() < 2 || extension.size() > 17 || asset::ClassifyAssetExtension(extension) == asset::AssetKind::Meta
        || !std::all_of(extension.begin() + 1, extension.end(), [](unsigned char c) { return std::isalnum(c) != 0; })) {
        return false;
    }
    const auto existing = FindPathNode(target);
    edge.target = existing ? *existing : AddPathNode(target);
    edge.kind = "path";
    edge.suffix = parts.suffix;
    return true;
}

void GraphScan::Collect(const std::string& path, const StoredFile& file)
{
    std::optional<size_t> source;
    for (const StoredString& text : file.strings) {
        if (m_report.edges.size() >= MAX_EVIDENCE) {
            m_report.limited = true;
            return;
        }
        GraphEdge edge;
        if (!ConnectTarget(text.value, edge)) {
            continue;
        }
        if (!source) {
            const auto existing = FindPathNode(path);
            source = existing ? *existing : AddPathNode(path);
        }
        edge.source = *source;
        edge.field = text.field;
        edge.line = text.line;
        m_report.edges.push_back(std::move(edge));
    }
}

void GraphScan::Advance(size_t maxFiles)
{
    if (m_report.finished) {
        return;
    }
    for (const StoredFile& file : m_reader.Take(maxFiles)) {
        const auto path = CanonicalPath(m_candidates[m_report.processed++].absolutePath);
        // リンクをたどった先がプロジェクトの外なら、読んだ内容を使わない。
        if (path.empty() || !PathKey(path, m_projectDirectory).starts_with(m_assetsDirectory)) {
            ++m_report.unreadable;
            continue;
        }
        if (CountRead(file, m_report)) {
            Collect(path, file);
        }
        if (m_report.edges.size() >= MAX_EVIDENCE) {
            m_report.limited = true;
            Complete();
            return;
        }
    }
    if (m_report.processed == m_candidates.size()) {
        Complete();
    }
}

void GraphScan::Complete()
{
    m_report.incoming = TraceGraph(m_report, true);
    m_report.outgoing = TraceGraph(m_report, false);
    m_report.finished = true;
}

} // namespace fbzz::editor::assetrefs
