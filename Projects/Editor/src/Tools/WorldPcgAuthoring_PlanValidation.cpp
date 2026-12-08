/// @file    WorldPcgAuthoring_PlanValidation.cpp
/// @brief   World PCG の計画の検証と要約。保持する配置の予算チェック、範囲の書き出し、ライブプレビューの予算判定。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
namespace world_pcg_authoring {

OpResult ValidateRetainedPlacements(const PcgPlan& plan)
{
    const auto limit = plan.profile.maxPlacementsPerCell;
    std::set<std::string_view> competitiveRules;
    std::set<std::string_view> canopyGroups, canopyRules;
    for (const auto& rule : plan.profile.rules)
        if (!rule.canopyGroup.empty()) {
            canopyGroups.insert(rule.canopyGroup);
        }
    for (const auto& rule : plan.profile.rules) {
        if (!rule.competitionGroup.empty()) {
            competitiveRules.insert(rule.key);
        }
        if (!rule.canopyGroup.empty() || canopyGroups.contains(rule.canopySourceGroup)) {
            canopyRules.insert(rule.key);
        }
    }
    const bool hasNewPlacements = plan.generated.stats.accepted != 0;
    if (plan.owned.empty() || (canopyRules.empty() && ((!limit && competitiveRules.empty()) || !hasNewPlacements))) {
        return OpResult::Ok();
    }
    const scene::WorldCellGrid budgetGrid{plan.profile.grid.origin, scene::VEGETATION_BUDGET_CELL_SIZE};
    std::map<scene::WorldCellId, uint32_t> occupied;
    if (limit) for (const auto& group : plan.generated.groups) {
        const auto origin = scene::WorldCellOrigin(plan.profile.grid, group.cell);
        for (const auto& placement : group.placements) {
            scene::WorldCellId cell;
            if (!scene::TryLocateWorldCell(budgetGrid, origin + placement.position, cell)) {
                return OpResult::Err("PCG_OUTPUT_INVALID", "A generated placement has no valid budget cell");
            }
            ++occupied[cell];
        }
    }
    for (const auto& [key, owned] : plan.owned) {
        if (plan.terrainRefresh && (owned.outside || owned.IsProtected())) {
            continue;
        }
        const bool competes = hasNewPlacements && competitiveRules.contains(key.second);
        const bool usesCanopy = canopyRules.contains(key.second);
        if (!limit && !competes && !usesCanopy) {
            continue;
        }
        const auto& snapshot = owned.snapshot;
        if (!snapshot || !owned.validPose) {
            return OpResult::Err("PCG_CONFLICT", "A retained generated owner cannot be sampled");
        }
        const auto matrix = owned.world.GetWorldMatrix();
        for (const auto& placement : snapshot->placements) {
            if (!placement.active) {
                continue;
            }
            const auto p = matrix * math::Vector4{placement.position, 1};
            const math::Vector3 position{p.x, p.y, p.z};
            if (InBounds(plan.profile.bounds, position)) {
                continue;
            }
            if (competes) {
                return OpResult::Err("PCG_COMPETITION_PARTIAL", "Regenerate the full region of the competing rules before replacing their placements");
            }
            if (usesCanopy) {
                return OpResult::Err("PCG_CANOPY_PARTIAL", "Regenerate the full region of the canopy group before replacing its placements");
            }
            scene::WorldCellId cell;
            if (!scene::TryLocateWorldCell(budgetGrid, position, cell)) {
                continue;
            }
            const auto found = occupied.find(cell);
            if (found != occupied.end() && ++found->second > limit)
                return OpResult::Err("PCG_PARTIAL_PLACEMENT_BUDGET",
                    "Retained rows exceed the 128 m placement cap in cell " + scene::WorldCellName(cell)
                    + "; regenerate the entire cell");
        }
    }
    return OpResult::Ok();
}

void DescribePcgBounds(OpData& data, const scene::WorldPcgProfile& profile)
{
    data.Set("boundsMin", profile.bounds.min);
    data.Set("boundsMax", profile.bounds.max);
    auto exclusions = OpData::MakeArray();
    for (const auto& box : profile.exclusions) {
        auto item = OpData::MakeObject();
        item.Set("min", box.min);
        item.Set("max", box.max);
        exclusions.Push(std::move(item));
    }
    data.Set("exclusions", std::move(exclusions));
}

OpResult LivePreviewBudgetExceeded()
{
    return OpResult::Err("PCG_LIVE_BUDGET", "Narrow the update region or use Preview for the full calculation.");
}

bool FitsLiveCandidateBudget(const scene::WorldPcgProfile& profile)
{
    constexpr double MAX_LIVE_CANDIDATES = 65536.0;
    double total = 0.0;
    for (const auto& rule : profile.rules) {
        const double margin = static_cast<double>(rule.embedDepth) + rule.embedJitter;
        const auto count = [&](float low, float high) {
            // 余分の格子セルが、格子の境界からずれた範囲を覆う。
            return std::ceil((static_cast<double>(high) - low + 2.0 * margin) / rule.spacing) + 1.0;
        };
        total += count(profile.bounds.min.x, profile.bounds.max.x) * count(profile.bounds.min.z, profile.bounds.max.z);
        if (total > MAX_LIVE_CANDIDATES) {
            return false;
        }
    }
    return true;
}

} // namespace world_pcg_authoring
} // namespace fbzz::editor
