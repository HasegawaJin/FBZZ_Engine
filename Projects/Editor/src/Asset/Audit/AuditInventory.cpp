/// @file    AuditInventory.cpp
/// @brief   Assets を列挙し、照合用のキーの順に並べる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "AuditInventory.hpp"
#include "BuildPipeline/PackagedAssets.hpp"
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <filesystem>
#include <system_error>
#include <unordered_set>

namespace fbzz::editor::assetaudit {

AuditInventory AuditInventory::Build(const std::string& projectRoot, const std::stop_token& stop)
{
    namespace fs = std::filesystem;
    AuditInventory inventory;
    inventory.m_projectRoot = util::path_util::NormalizePathSeparators(projectRoot);
    inventory.m_rootKey = util::StringUtils::ToLowerCopy(inventory.m_projectRoot) + '/';

    const fs::path root = util::path_util::FromUtf8(projectRoot);
    const fs::path assets = asset::ProjectAssetsDirPath(root);
    std::unordered_set<std::string> metaTargets;
    std::error_code error;
    fs::recursive_directory_iterator iterator(assets, fs::directory_options::skip_permission_denied, error);
    for (const fs::recursive_directory_iterator end; !error && iterator != end && !stop.stop_requested(); iterator.increment(error)) {
        std::error_code entryError;
        if (!iterator->is_regular_file(entryError)) {
            continue;
        }
        const fs::path relative = iterator->path().lexically_relative(assets);
        AuditFile file;
        file.path = std::string(asset::ASSETS_DIRECTORY_NAME) + '/'
            + util::path_util::NormalizePathSeparators(util::path_util::ToUtf8(relative));
        file.key = util::StringUtils::ToLowerCopy(file.path);
        file.kind = asset::ClassifyAssetPath(file.path);
        if (file.kind == asset::AssetKind::Meta) {
            metaTargets.insert(file.key.substr(0, file.key.size() - std::string_view(asset::META_EXTENSION).size()));
            continue;
        }
        const auto bytes = iterator->file_size(entryError);
        file.bytes = entryError ? 0 : static_cast<std::uint64_t>(bytes);
        file.packaged = !IsEditorOnlyAsset(relative);
        inventory.m_files.push_back(std::move(file));
    }

    for (AuditFile& file : inventory.m_files) {
        file.hasMeta = metaTargets.contains(file.key);
    }
    std::sort(inventory.m_files.begin(), inventory.m_files.end(),
        [](const AuditFile& left, const AuditFile& right) { return left.key < right.key; });
    return inventory;
}

std::string AuditInventory::AbsolutePath(std::size_t index) const
{
    return AbsolutePath(m_files[index].path);
}

std::string AuditInventory::AbsolutePath(std::string_view relative) const
{
    return m_projectRoot + '/' + std::string(relative);
}

std::optional<std::size_t> AuditInventory::Find(std::string_view key) const
{
    const auto found = std::lower_bound(m_files.begin(), m_files.end(), key,
        [](const AuditFile& file, std::string_view value) { return file.key < value; });
    if (found == m_files.end() || found->key != key) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(found - m_files.begin());
}

std::pair<std::size_t, std::size_t> AuditInventory::FindPrefix(std::string_view prefix) const
{
    const auto first = std::lower_bound(m_files.begin(), m_files.end(), prefix,
        [](const AuditFile& file, std::string_view value) { return file.key < value; });
    const auto last = std::find_if_not(first, m_files.end(),
        [prefix](const AuditFile& file) { return file.key.starts_with(prefix); });
    return {static_cast<std::size_t>(first - m_files.begin()), static_cast<std::size_t>(last - m_files.begin())};
}

std::string AuditInventory::KeyOf(std::string path) const
{
    path = util::path_util::NormalizePathSeparators(std::move(path));
    // `./` や `../` を含む書き方でも、同じファイルなら同じキーにする。
    if (path.find("./") != std::string::npos || path.find("//") != std::string::npos) {
        path = util::path_util::NormalizePathSeparators(
            util::path_util::ToUtf8(util::path_util::FromUtf8(path).lexically_normal()));
    }
    std::string key = util::StringUtils::ToLowerCopy(std::move(path));
    if (key.starts_with(m_rootKey)) {
        return key.substr(m_rootKey.size());
    }
    const bool absolute = key.starts_with('/') || (key.size() > 1 && key[1] == ':');
    return absolute ? std::string{} : key;
}

} // namespace fbzz::editor::assetaudit
