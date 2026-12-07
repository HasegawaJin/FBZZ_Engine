/// @file    WaterMediumViewState.cpp
/// @brief   ビューごとの水中媒質の状態 (無効化した水域・アトラス失敗の記録) と、水中資源の束縛可否の解決。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumViewState.hpp"
#include <Graphics/Pipeline/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
namespace fbzz::renderer {
/// @brief Tests whether this view has disabled a water owner after resource preparation.
bool WaterMediumViewState::IsOwnerDisabled(uint64_t ownerKey) const
{
    const auto& disabled = m_ctx.handles.waterMediumDisabledOwnerKeys;
    return std::find(disabled.begin(), disabled.end(), ownerKey) != disabled.end();
}

/// @note Color and interface consume the same immutable atlas owner indices for the current view.
math::Vector4 WaterMediumViewState::ResolveHorizonRiverMedia(const RenderWaterInput& ocean, const RenderInputs& scene) const
{
    if (!ocean.farOceanEnabled || ocean.constants.horizonWaveSeams.front().w <= 0.0f) {
        return {};
    }
    std::array<float, 4> indices{};
    for (uint32_t i = 0; i < m_ctx.handles.waterMediumBodies.size(); ++i) {
        const auto index = m_ctx.handles.waterMediumBodies[i].waterInputIndex;
        if (index >= scene.View().water.size()) {
            continue;
        }
        const auto& river = scene.View().water[index];
        if (river.horizonReceiverKey != ocean.medium.stableOwnerKey
            || IsOwnerDisabled(river.medium.stableOwnerKey)) {
            continue;
        }
        for (std::size_t seam = 0; seam < indices.size(); ++seam) {
            const auto& a = ocean.constants.horizonWaveSeams[seam];
            const auto& b = river.constants.materialBlendMouth;
            if (a.w > 0.0f && a.x == b.x && a.y == b.y) {
                indices[seam] = static_cast<float>(i + 1u);
            }
        }
    }
    return {indices[0], indices[1], indices[2], indices[3]};
}

/// @brief Adds one owner to the view's fail-closed water list without duplicating its key.
void WaterMediumViewState::DisableOwner(uint64_t ownerKey)
{
    auto& disabled = m_ctx.handles.waterMediumDisabledOwnerKeys;
    if (!IsOwnerDisabled(ownerKey)) {
        disabled.push_back(ownerKey);
    }
}

/// @brief Disables every owner whose dry-volume clipping cannot be evaluated this frame.
void WaterMediumViewState::DisableExclusionOwners()
{
    if (!m_ctx.renderInputs) {
        return;
    }
    for (const auto& input : m_ctx.renderInputs->View().water) {
        if (!input.medium.exclusions.empty()) {
            DisableOwner(input.medium.stableOwnerKey);
        }
    }
}

/// @brief Disables one captured input when its view-local atlas tile cannot be produced.
void WaterMediumViewState::DisableExclusionOwner(uint32_t waterInputIndex)
{
    if (!m_ctx.renderInputs || waterInputIndex >= m_ctx.renderInputs->View().water.size())
    {
        DisableExclusionOwners();
        return;
    }
    const auto& input = m_ctx.renderInputs->View().water[waterInputIndex];
    if (!input.medium.exclusions.empty()) {
        DisableOwner(input.medium.stableOwnerKey);
    }
}

/// @brief Clears stale atlas receipts and hides exclusion owners if atlas capture failed.
void WaterMediumViewState::Invalidate()
{
    DisableExclusionOwners();
    // 計画 (waterMediumPlanned) は変えず、このフレームの失敗として記録する。読み手は IsWaterMediumActive() で読む。
    m_ctx.Res().Blackboard(bbkey::WATER_MEDIUM_INVALIDATED) = true;
    m_ctx.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED) = true;
    m_ctx.handles.waterMediumTable = {};
    m_ctx.handles.waterMediumBodyCount = 0;
    m_ctx.handles.waterMediumTileResolution = 0;
    m_ctx.handles.waterMediumBodies.clear();
}

WaterMediumBindings WaterMediumBindings::Resolve(RenderPassContext& ctx)
{
    WaterMediumBindings bindings;
    bindings.ready = IsWaterMediumActive(ctx) && ctx.handles.waterMediumTable.IsValid()
        && ctx.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && ctx.resources.Get(ctx.handles.waterMediumTable);
    if (bindings.ready) {
        bindings.atlasTexture = ctx.resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::WATER_MEDIUM_ATLAS), 0);
        bindings.ready = bindings.atlasTexture.IsValid();
    }
    return bindings;
}
}
