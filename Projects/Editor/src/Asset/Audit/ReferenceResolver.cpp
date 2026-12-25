/// @file    ReferenceResolver.cpp
/// @brief   GUID・パス・途中までのパスを、Assets のファイルへ引き当てる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "ReferenceResolver.hpp"
#include "AuditInventory.hpp"
#include "Asset/References/StoredReferences.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <numeric>

namespace fbzz::editor::assetaudit {
namespace {

constexpr std::string_view ASSETS_KEY = "assets/"; ///< Assets の中を指すキーの先頭。
constexpr std::string_view BAKED_KEY = "library/baked/"; ///< 取り込みで作られたファイルを指すキーの先頭。
constexpr std::size_t GUID_LENGTH = 32; ///< GUID の桁数。

/// @brief 実行時に組み立てる部分の手前で文字列を切る。
/// @note `$"Assets/Icons/{name}.png"` の `{` から後ろと、区切り文字で並べた一覧の 2 つ目から後ろは、パスとして使えない。
std::string_view TrimToFixedPart(std::string_view value)
{
    return value.substr(0, value.find_first_of("{,;"));
}

} // namespace

const std::vector<std::size_t>& ReferenceResolver::Resolve(const std::string& value, ReferenceSource source)
{
    auto& results = source == ReferenceSource::ASSET ? m_assetResults : m_textResults;
    const auto [entry, added] = results.try_emplace(value);
    if (added) {
        entry->second = Lookup(value, source);
    }
    return entry->second;
}

std::optional<std::size_t> ReferenceResolver::FromAbsolutePath(const std::string& path) const
{
    const std::string key = m_inventory.KeyOf(path);
    if (!key.starts_with(BAKED_KEY)) {
        return m_inventory.Find(key);
    }
    // 取り込みで作られたファイルは `Library/Baked/<原本の GUID>/` にある。使っているのは原本とみなす。
    const std::string source = asset::AssetDatabase::PathFromGuid(key.substr(BAKED_KEY.size(), GUID_LENGTH));
    return source.empty() ? std::nullopt : m_inventory.Find(m_inventory.KeyOf(source));
}

std::vector<std::size_t> ReferenceResolver::Lookup(const std::string& value, ReferenceSource source) const
{
    std::string guid;
    std::string fallback = value;
    if (asset::AssetDatabase::IsGuidRef(value)) {
        const auto reference = assetrefs::ParseGuidReference(value);
        if (!reference) {
            return {};
        }
        guid = reference->guid;
        fallback = reference->hint;
    } else {
        // C# の型付き参照は、`guid:` を付けずに 32 桁だけを書くことがある。
        guid = assetrefs::NormalizeGraphGuid(value);
    }

    if (!guid.empty()) {
        const std::string path = asset::AssetDatabase::PathFromGuid(guid);
        if (!path.empty()) {
            // 索引で引けた GUID は、それが正。共有のエンジン素材ならプロジェクトの外なので、何も指していないことになる。
            const auto target = FromAbsolutePath(path);
            return target ? std::vector<std::size_t>{*target} : std::vector<std::size_t>{};
        }
    }
    return fallback.empty() ? std::vector<std::size_t>{} : FromPath(fallback, source);
}

std::vector<std::size_t> ReferenceResolver::FromPath(const std::string& value, ReferenceSource source) const
{
    std::string key = m_inventory.KeyOf(assetrefs::SplitSubAssetPath(value).base);
    if (key.empty()) {
        return {};
    }
    // 画像は `Boat.png.meta` のようにサイドカーの名前でも指せる。
    if (asset::IsMetaSidecarPath(key)) {
        key.resize(key.size() - std::string_view(asset::META_EXTENSION).size());
    }
    if (key.starts_with(BAKED_KEY)) {
        const auto target = FromAbsolutePath(m_inventory.AbsolutePath(key));
        return target ? std::vector<std::size_t>{*target} : std::vector<std::size_t>{};
    }

    // 読み込み側は `Assets/` を省いたパスも受け付ける。省いた書き方はただの名前と区別しにくいので、途中までの一致には条件を付ける。
    const bool rooted = key.starts_with(ASSETS_KEY);
    if (!rooted) {
        key.insert(0, ASSETS_KEY);
    }
    if (const auto exact = m_inventory.Find(key)) {
        return {*exact};
    }
    if (const auto package = FromPackagePath(key)) {
        return {*package};
    }
    if (rooted) {
        if (const auto moved = FromMovedPath(key)) {
            return {*moved};
        }
    }
    const bool fromText = source == ReferenceSource::TEXT;
    if (!rooted && (!fromText || value.find_first_of("/\\") == std::string::npos)) {
        return {};
    }

    // 拡張子を省いたフォント、フォルダー、スクリプトが後ろを継ぎ足すパスは、その先にある全てを指しているとみなす。
    const std::string_view prefix = fromText ? TrimToFixedPart(key) : std::string_view(key);
    if (prefix.size() <= ASSETS_KEY.size()) {
        return {};
    }
    const auto [first, last] = m_inventory.FindPrefix(prefix);
    std::vector<std::size_t> targets(last - first);
    std::iota(targets.begin(), targets.end(), first);
    return targets;
}

std::optional<std::size_t> ReferenceResolver::FromPackagePath(std::string_view key) const
{
    switch (asset::ClassifyAssetPath(key)) {
    case asset::AssetKind::BakedModel:
    case asset::AssetKind::Mesh:
    case asset::AssetKind::Skeleton:
    case asset::AssetKind::Material:
    case asset::AssetKind::Animation:
        break;
    default:
        return std::nullopt;
    }
    for (std::size_t slash = key.rfind('/'); slash != std::string_view::npos && slash > ASSETS_KEY.size(); slash = key.rfind('/', slash - 1)) {
        for (const std::string_view extension : asset::MODEL_SOURCE_EXTENSIONS) {
            if (const auto source = m_inventory.Find(std::string(key.substr(0, slash)) + std::string(extension))) {
                return source;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> ReferenceResolver::FromMovedPath(const std::string& key) const
{
    const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(m_inventory.AbsolutePath(key));
    const std::string path = guid.empty() ? std::string{} : asset::AssetDatabase::PathFromGuid(guid);
    return path.empty() ? std::nullopt : FromAbsolutePath(path);
}

} // namespace fbzz::editor::assetaudit
