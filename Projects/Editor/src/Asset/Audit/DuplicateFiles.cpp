/// @file    DuplicateFiles.cpp
/// @brief   大きさ・ハッシュ・中身の順に候補を絞り、同じファイルの組を確定する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "DuplicateFiles.hpp"
#include "AssetUsage.hpp"
#include "AuditInventory.hpp"
#include <Core/Util/Fnv1a.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <fstream>
#include <map>
#include <optional>
#include <utility>

namespace fbzz::editor::assetaudit {
namespace {

/// @brief 1 回に読む大きさ [byte]。数百 MB の素材でも、メモリーに全体を載せずに調べる。
constexpr std::size_t READ_BLOCK_BYTES = 1024 * 1024;

/// @brief ファイル全体のハッシュを求める。
/// @return 読めなければ nullopt。
std::optional<std::uint64_t> HashFile(const std::string& path)
{
    std::ifstream input(util::path_util::FromUtf8(path), std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    std::vector<char> block(READ_BLOCK_BYTES);
    std::uint64_t hash = util::FNV1A_64_OFFSET_BASIS;
    while (input) {
        input.read(block.data(), static_cast<std::streamsize>(block.size()));
        const auto count = static_cast<std::size_t>(input.gcount());
        for (std::size_t index = 0; index < count; ++index) {
            hash = util::Fnv1aMixByte(hash, static_cast<std::uint8_t>(block[index]));
        }
    }
    return input.bad() ? std::nullopt : std::optional(hash);
}

/// @brief 2 つのファイルの中身が同じか。どちらかを読めなければ false。
bool SameContent(const std::string& leftPath, const std::string& rightPath)
{
    std::ifstream left(util::path_util::FromUtf8(leftPath), std::ios::binary);
    std::ifstream right(util::path_util::FromUtf8(rightPath), std::ios::binary);
    if (!left || !right) {
        return false;
    }
    std::vector<char> leftBlock(READ_BLOCK_BYTES);
    std::vector<char> rightBlock(READ_BLOCK_BYTES);
    while (left && right) {
        left.read(leftBlock.data(), static_cast<std::streamsize>(leftBlock.size()));
        right.read(rightBlock.data(), static_cast<std::streamsize>(rightBlock.size()));
        if (left.gcount() != right.gcount()
            || !std::equal(leftBlock.begin(), leftBlock.begin() + left.gcount(), rightBlock.begin())) {
            return false;
        }
    }
    return left.eof() && right.eof();
}

/// @brief 同じ中身なら 1 つにまとめられるファイルか。
bool IsComparedFile(const AuditFile& file)
{
    if (!file.packaged || file.bytes == 0) {
        return false;
    }
    switch (file.kind) {
    // コンパイル済みシェーダーや取り込みの生成物は、作り直すたびに元の場所へ戻る。コードと文書は、同じ中身でも役割が違う。
    case asset::AssetKind::Unknown:
    case asset::AssetKind::BakedModel:
    case asset::AssetKind::Skeleton:
    case asset::AssetKind::Shader:
    case asset::AssetKind::CppSource:
    case asset::AssetKind::Script:
    case asset::AssetKind::TextFile:
        return false;
    default:
        return true;
    }
}

} // namespace

std::vector<DuplicateGroup> FindDuplicateFiles(const AuditInventory& inventory, const AssetUsage& usage,
    AuditProgress& progress, const std::stop_token& stop)
{
    const auto& files = inventory.Files();
    std::map<std::uint64_t, std::vector<std::size_t>> bySize;
    for (std::size_t index = 0; index < files.size(); ++index) {
        if (IsComparedFile(files[index])) {
            bySize[files[index].bytes].push_back(index);
        }
    }
    std::erase_if(bySize, [](const auto& entry) { return entry.second.size() < 2; });
    std::size_t candidates = 0;
    for (const auto& [bytes, indices] : bySize) {
        candidates += indices.size();
    }
    progress.Begin(AuditStage::DUPLICATES, candidates);

    std::vector<DuplicateGroup> groups;
    for (const auto& [bytes, indices] : bySize) {
        std::map<std::uint64_t, std::vector<std::size_t>> byHash;
        for (const std::size_t index : indices) {
            if (stop.stop_requested()) {
                return groups;
            }
            if (const auto hash = HashFile(inventory.AbsolutePath(index))) {
                byHash[*hash].push_back(index);
            }
            progress.Step();
        }
        for (const auto& [hash, matches] : byHash) {
            // 消してよいかの判断に使うので、ハッシュが同じだけでは決めず、先頭のファイルと中身を比べて確かめる。
            DuplicateGroup group;
            group.bytes = bytes;
            for (const std::size_t index : matches) {
                if (index == matches.front() || SameContent(inventory.AbsolutePath(matches.front()), inventory.AbsolutePath(index))) {
                    group.files.push_back({files[index].path, usage.used[index]});
                }
            }
            if (group.files.size() >= 2) {
                groups.push_back(std::move(group));
            }
        }
    }
    std::stable_sort(groups.begin(), groups.end(),
        [](const DuplicateGroup& left, const DuplicateGroup& right) { return left.WastedBytes() > right.WastedBytes(); });
    return groups;
}

} // namespace fbzz::editor::assetaudit
