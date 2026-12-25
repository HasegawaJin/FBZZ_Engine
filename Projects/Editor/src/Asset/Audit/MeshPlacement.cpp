/// @file    MeshPlacement.cpp
/// @brief   LODGroup と配置データの LOD を調べ、どちらにも入っていないメッシュを数える。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "MeshPlacement.hpp"
#include "Asset/References/StoredDocument.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>

namespace fbzz::editor::assetaudit {
namespace {

/// @brief メッシュの参照と、モデル全体を描くかの組ごとに、置かれた数を数える。
using PlacementCounts = std::map<std::pair<std::string, bool>, std::uint64_t>;

/// @brief 品質を落とす先か、描かなくする距離を持つ LODGroup なら、登録された描画個体の ID を集める。
/// @param[in] group `LODGroupComponent` の表。
/// @param[in,out] covered 描画個体の ID を足す先。
void CollectLodRenderers(const toml::table& group, std::unordered_set<std::string>& covered)
{
    const auto* levels = group["levels"].as_array();
    if (!levels || !group["enabled"].value_or(true)) {
        return;
    }
    std::size_t usedLevels = 0;
    std::vector<std::string> renderers;
    for (const auto& level : *levels) {
        const auto* table = level.as_table();
        const auto* ids = table ? (*table)["renderers"].as_array() : nullptr;
        if (!ids || ids->empty()) {
            continue;
        }
        ++usedLevels;
        for (const auto& id : *ids) {
            renderers.push_back(id.value_or(std::string{}));
        }
    }
    if (usedLevels >= 2 || (usedLevels == 1 && group["cullBelowLastLevel"].value_or(false))) {
        covered.insert(renderers.begin(), renderers.end());
    }
}

/// @brief シーンかプレハブの描画個体を数える。
void CountSceneMeshes(const toml::table& document, PlacementCounts& counts)
{
    const auto* objects = document["gameobjects"].as_array();
    if (!objects) {
        return;
    }
    // LODGroup は、自分より後ろに保存された子の描画個体も指す。先に全ての LODGroup を読んでから数える。
    std::unordered_set<std::string> covered;
    for (const auto& node : *objects) {
        const auto* object = node.as_table();
        if (const auto* group = object ? (*object)["LODGroupComponent"].as_table() : nullptr) {
            CollectLodRenderers(*group, covered);
        }
    }
    for (const auto& node : *objects) {
        const auto* object = node.as_table();
        if (!object || covered.contains((*object)["instanceId"].value_or(std::string{}))) {
            continue;
        }
        if (const auto mesh = (*object)["MeshRenderer"]["mesh"].value<std::string>(); mesh && !mesh->empty()) {
            ++counts[{*mesh, false}];
        }
        if (const auto model = (*object)["SkinnedMeshRenderer"]["modelPath"].value<std::string>(); model && !model->empty()) {
            ++counts[{*model, true}];
        }
    }
}

/// @brief 配置データの部品を、置かれた数だけ数える。LOD が 2 段以上あれば数えない。
/// @param[in] meshes 部品ごとのメッシュの参照。
/// @param[in] lods 部品ごとの LOD の番号。
/// @param[in] placed 置かれている数。
void CountInstanceMeshes(const std::vector<std::string>& meshes, const std::set<std::int64_t>& lods, std::uint64_t placed, PlacementCounts& counts)
{
    if (lods.size() >= 2) {
        return;
    }
    for (const std::string& mesh : meshes) {
        counts[{mesh, false}] += placed;
    }
}

/// @brief 専用形式の配置データ (.meshinstances) を数える。
void CountMeshInstances(const assetrefs::StoredDocument& document, PlacementCounts& counts)
{
    const auto* parts = document.table["mesh"]["parts"].as_array();
    const auto* ids = document.table["placements"]["ids"].as_array();
    if (!parts || !ids) {
        return;
    }
    std::vector<std::string> meshes;
    std::set<std::int64_t> lods;
    for (const auto& node : *parts) {
        const auto* part = node.as_table();
        if (const auto mesh = part ? (*part)["mesh"].value<std::string>() : std::nullopt) {
            meshes.push_back(*mesh);
            lods.insert((*part)["lod"].value_or(std::int64_t{0}));
        }
    }
    CountInstanceMeshes(meshes, lods, document.ArraySize(*ids), counts);
}

/// @brief データアセット (.fzdata) のうち、インスタンス配置を数える。
void CountInstanceSet(const assetrefs::StoredDocument& document, PlacementCounts& counts)
{
    const auto* paths = document.table["meshPaths"].as_array();
    const auto* ids = document.table["ids"].as_array();
    if (!paths || !ids) {
        return;
    }
    std::vector<std::string> meshes;
    for (const auto& path : *paths) {
        meshes.push_back(path.value_or(std::string{}));
    }
    std::set<std::int64_t> lods;
    if (const auto* partLods = document.table["partLods"].as_array()) {
        for (const auto& lod : *partLods) {
            lods.insert(lod.value_or(std::int64_t{0}));
        }
    }
    CountInstanceMeshes(meshes, lods, document.ArraySize(*ids), counts);
}

} // namespace

bool HoldsMeshPlacements(asset::AssetKind kind)
{
    switch (kind) {
    case asset::AssetKind::Scene:
    case asset::AssetKind::Prefab:
    case asset::AssetKind::MeshInstances:
    case asset::AssetKind::DataAsset:
        return true;
    default:
        return false;
    }
}

void CollectMeshPlacements(const assetrefs::StoredDocument& document, asset::AssetKind kind, std::size_t owner,
    std::vector<MeshPlacement>& placements)
{
    PlacementCounts counts;
    switch (kind) {
    case asset::AssetKind::Scene:
    case asset::AssetKind::Prefab:
        CountSceneMeshes(document.table, counts);
        break;
    case asset::AssetKind::MeshInstances:
        CountMeshInstances(document, counts);
        break;
    case asset::AssetKind::DataAsset:
        CountInstanceSet(document, counts);
        break;
    default:
        break;
    }
    for (const auto& [mesh, count] : counts) {
        if (count != 0) {
            placements.push_back({owner, mesh.first, mesh.second, count});
        }
    }
}

} // namespace fbzz::editor::assetaudit
