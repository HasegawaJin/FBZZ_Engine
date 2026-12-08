/// @file    AssetTypeFilter.cpp
/// @brief   Asset Browser の種別フィルターの定義と、種別・拡張子への対応。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Asset/Browser/AssetTypeFilter.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <string_view>

namespace fbzz::editor {

namespace {

/// @brief 種別の固定長配列を span にする。KindsOfTypeFilter の表の書き出し用。
/// @param[in] kinds 静的に確保された種別の配列。span はこの配列を借りるので、寿命は呼び出し側が保証する。
/// @return kinds 全体を指す span。
template <std::size_t N>
constexpr std::span<const asset::AssetKind> AsSpan(const std::array<asset::AssetKind, N>& kinds)
{
    return std::span<const asset::AssetKind>(kinds.data(), kinds.size());
}

} // namespace

const char* AssetTypeFilterLabel(AssetTypeFilter type)
{
    using TF = AssetTypeFilter;
    switch (type) {
    case TF::Scene:
        return "Scene";
    case TF::Material:
        return "Material";
    case TF::Script:
        return "Script";
    case TF::Texture:
        return "Texture";
    case TF::Audio:
        return "Audio";
    case TF::Mesh:
        return "Mesh";
    case TF::Shader:
        return "Shader";
    case TF::Prefab:
        return "Prefab";
    case TF::Animation:
        return "Animation";
    case TF::Asset:
        return "Asset";
    case TF::InstanceSet:
        return "Instance Set";
    default:
        return "All";
    }
}

std::vector<std::string> ExtensionsForAssetTypeFilter(AssetTypeFilter type)
{
    // MatchesTypeFilter は Entry を受け取る述語で、AssetSearch へ渡すのは拡張子の列。
    // 索引側で先に絞る方が候補を大幅に減らせる (全件を Entry 化してから捨てるのは無駄)。
    // 両者は KindsOfTypeFilter の同じ種別表から作るので、対応は常に揃う。
    std::vector<std::string> extensions;
    for (const asset::AssetKind kind : KindsOfAssetTypeFilter(type)) {
        for (const std::string_view extension : asset::SupportedExtensions(kind)) {
            extensions.emplace_back(extension);
        }
    }
    return extensions;
}

std::span<const asset::AssetKind> KindsOfAssetTypeFilter(AssetTypeFilter type)
{
    static constexpr std::array<asset::AssetKind, 1> kScene = { asset::AssetKind::Scene };
    static constexpr std::array<asset::AssetKind, 1> kMaterial = { asset::AssetKind::Material };
    static constexpr std::array<asset::AssetKind, 2> kScript = { asset::AssetKind::CppSource, asset::AssetKind::Script };
    // フォントも «画像として見るもの» として Texture フィルタに入れる。
    static constexpr std::array<asset::AssetKind, 4> kTexture = {
        asset::AssetKind::Texture, asset::AssetKind::CompressedTexture,
        asset::AssetKind::BitmapFont, asset::AssetKind::Font,
    };
    static constexpr std::array<asset::AssetKind, 2> kAudio = { asset::AssetKind::Audio, asset::AssetKind::Synth };
    static constexpr std::array<asset::AssetKind, 2> kMesh = { asset::AssetKind::Model, asset::AssetKind::Mesh };
    static constexpr std::array<asset::AssetKind, 1> kShader = { asset::AssetKind::Shader };
    static constexpr std::array<asset::AssetKind, 1> kPrefab = { asset::AssetKind::Prefab };
    // Animator Controller と Avatar Mask もアニメーション制作物として一緒に絞り込む: 上半身レイヤーを
    // 組むときは .anim / .animcontroller / .mask を行き来するため、同じフィルタで一望できないと
    // 毎回 All に戻すことになる。
    static constexpr std::array<asset::AssetKind, 4> kAnimation = {
        asset::AssetKind::Animation, asset::AssetKind::AnimatorController,
        asset::AssetKind::LegacyAnimatorController, asset::AssetKind::AvatarMask,
    };
    static constexpr std::array<asset::AssetKind, 1> kAsset = { asset::AssetKind::GenericAsset };
    static constexpr std::array<asset::AssetKind, 1> kInstanceSet = { asset::AssetKind::DataAsset };

    switch (type) {
    case AssetTypeFilter::Scene:
        return AsSpan(kScene);
    case AssetTypeFilter::Material:
        return AsSpan(kMaterial);
    case AssetTypeFilter::Script:
        return AsSpan(kScript);
    case AssetTypeFilter::Texture:
        return AsSpan(kTexture);
    case AssetTypeFilter::Audio:
        return AsSpan(kAudio);
    case AssetTypeFilter::Mesh:
        return AsSpan(kMesh);
    case AssetTypeFilter::Shader:
        return AsSpan(kShader);
    case AssetTypeFilter::Prefab:
        return AsSpan(kPrefab);
    case AssetTypeFilter::Animation:
        return AsSpan(kAnimation);
    case AssetTypeFilter::Asset:
        return AsSpan(kAsset);
    case AssetTypeFilter::InstanceSet:
        return AsSpan(kInstanceSet);
    case AssetTypeFilter::All:
    default:
        return {};
    }
}

std::vector<std::string> ExtensionsForAssetTypeFilterMask(uint32_t mask)
{
    // 有効な種別すべての拡張子を連結する (PassesTypeFilter の OR 判定と同じ集合)。
    if (mask == 0) {
        return {};
    }

    std::vector<std::string> merged;
    for (int type = 1; type < static_cast<int>(AssetTypeFilter::COUNT); ++type) {
        if ((mask & (1u << type)) == 0) {
            continue;
        }
        const auto exts = ExtensionsForAssetTypeFilter(static_cast<AssetTypeFilter>(type));
        merged.insert(merged.end(), exts.begin(), exts.end());
    }
    return merged;
}

bool MatchesAssetTypeFilter(AssetTypeFilter type, asset::AssetKind kind, bool isInstanceSet, const std::string& path)
{
    if (type == AssetTypeFilter::InstanceSet) {
        return isInstanceSet && !NormalizeAssetPath(path).starts_with("Assets/Terrain/Scatter/Painted/");
    }
    const std::span<const asset::AssetKind> kinds = KindsOfAssetTypeFilter(type);
    if (kinds.empty()) {
        return true;
    }
    return std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
}

bool IsInstanceSetFile(const std::string& path)
{
    const asset::AssetKind kind = asset::ClassifyAssetPath(path);
    if (kind == asset::AssetKind::TerrainPaint || kind == asset::AssetKind::MeshInstances) {
        return true;
    }
    // Native writers place the top-level type before arrays or at the end. Avoid reading all placements for filtering.
    std::ifstream file(util::FileSystem::PathFromUtf8(path), std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    constexpr std::streamoff PROBE_BYTES = 4096;
    const std::streamoff size = file.tellg();
    if (size <= 0) {
        return false;
    }
    const auto readType = [&](std::streamoff offset) {
        std::string bytes(static_cast<size_t>(std::min(size, PROBE_BYTES)), '\0');
        file.seekg(offset);
        file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        std::string_view lines(bytes.data(), static_cast<size_t>(file.gcount()));
        if (offset != 0) {
            const auto newline = lines.find('\n');
            if (newline == std::string_view::npos) {
                return false;
            }
            lines.remove_prefix(newline + 1);
        }
        while (!lines.empty()) {
            const auto newline = lines.find('\n');
            auto line = lines.substr(0, newline);
            if (const auto start = line.find_first_not_of(" \t"); start != std::string_view::npos) {
                line.remove_prefix(start);
                if (line.starts_with("type")) {
                    line.remove_prefix(4);
                    if (const auto equals = line.find_first_not_of(" \t");
                        equals != std::string_view::npos && line[equals] == '=') {
                        line.remove_prefix(equals + 1);
                        const auto quote = line.find_first_not_of(" \t");
                        if (quote != std::string_view::npos && (line[quote] == '\'' || line[quote] == '"')) {
                            const auto end = line.find(line[quote], quote + 1);
                            if (end != std::string_view::npos) {
                                return line.substr(quote + 1, end - quote - 1) == asset::InstanceSetAsset::TYPE_NAME;
                            }
                        }
                    }
                }
            }
            if (newline == std::string_view::npos) {
                break;
            }
            lines.remove_prefix(newline + 1);
        }
        return false;
    };
    return readType(0) || (size > PROBE_BYTES && readType(size - PROBE_BYTES));
}

} // namespace fbzz::editor
