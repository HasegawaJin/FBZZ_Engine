/// @file    WaterMediumViewState.cpp
/// @brief   ビューごとの水中媒質の状態 (無効化した水域・アトラス失敗の記録) と、水中資源の束縛可否の解決。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumViewState.hpp"
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cassert>
#include <array>
namespace fbzz::renderer {
/// @brief このビューが、資源の準備後に、指定の水域を無効にしているかを返す。
bool WaterMediumViewState::IsOwnerDisabled(uint64_t ownerKey) const
{
    // 無効にした水域の鍵の一覧から、指定の鍵を探す。
    const auto& disabled = m_view.waterMedium.disabledOwnerKeys;
    return std::find(disabled.begin(), disabled.end(), ownerKey) != disabled.end();
}

/// @note 色の描画と境界の描画は、同じビューの同じアトラスの水域の番号を読む。
math::Vector4 WaterMediumViewState::ResolveHorizonRiverMedia(const RenderWaterInput& ocean, const RenderInputs& scene) const
{
    // 遠方の海に水平線でつながる川の媒質が、アトラスの何番目の水域かを、継ぎ目 (最大 4 か所) ごとに求める。番号は 1 から始まり、0 はつながる川が無いことを表す。
    // 海の継ぎ目の位置と、川の河口の位置が一致するものを探す。
    if (!ocean.farOceanEnabled || ocean.constants.horizonWaveSeams.front().w <= 0.0f) {
        return {};
    }
    std::array<float, 4> indices{};
    const auto& bodies = m_view.waterMedium.bodies;
    for (uint32_t i = 0; i < bodies.size(); ++i) {
        const auto index = bodies[i].waterInputIndex;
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

/// @brief 水域 1 つを、このビューの「安全側で無効にする水域」の一覧へ、重複なく加える。
void WaterMediumViewState::DisableOwner(uint64_t ownerKey)
{
    assert(m_writable && "DisableOwner は書き込める窓口 (非 const の RenderViewResources) で作ったときだけ呼べる");
    auto& disabled = m_writable->waterMedium.disabledOwnerKeys;
    if (!IsOwnerDisabled(ownerKey)) {
        disabled.push_back(ownerKey);
    }
}

/// @brief このフレームで、水に入らない領域 (乾いた空間) による切り取りが評価できない水域を、すべて無効にする。
void WaterMediumViewState::DisableExclusionOwners()
{
    // 切り取り領域 (exclusions) を持つ水域を、すべて無効にする。
    if (!m_core.PassInputs().renderInputs) {
        return;
    }
    for (const auto& input : m_core.PassInputs().renderInputs->View().water) {
        if (!input.medium.exclusions.empty()) {
            DisableOwner(input.medium.stableOwnerKey);
        }
    }
}

/// @brief アトラスのタイルが作れなかった水域 1 つを無効にする。水域の番号が範囲外なら、切り取りを持つ水域をすべて無効にする。
void WaterMediumViewState::DisableExclusionOwner(uint32_t waterInputIndex)
{
    if (!m_core.PassInputs().renderInputs || waterInputIndex >= m_core.PassInputs().renderInputs->View().water.size())
    {
        DisableExclusionOwners();
        return;
    }
    const auto& input = m_core.PassInputs().renderInputs->View().water[waterInputIndex];
    if (!input.medium.exclusions.empty()) {
        DisableOwner(input.medium.stableOwnerKey);
    }
}

/// @brief 古いアトラスの結果を捨てる。アトラスの作成に失敗したときは、切り取りを持つ水域も隠す。
void WaterMediumViewState::Invalidate()
{
    // 媒質の描画を、このフレームでは使えない状態にする。無効の印を残し、媒質の表・水域の数・タイルの大きさ・水域の一覧を空にする。
    DisableExclusionOwners();
    // 計画 (waterMediumPlanned) は変えず、このフレームの失敗として記録する。読み手は IsWaterMediumActive() で読む。
    m_core.Res().Blackboard(bbkey::WATER_MEDIUM_INVALIDATED) = true;
    m_core.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED) = true;
    assert(m_writable && "Invalidate は書き込める窓口で作ったときだけ呼べる");
    m_writable->waterMedium.ClearTable();
}

WaterMediumBindings WaterMediumBindings::Resolve(const ViewCore& core, const RenderViewResources& view,
    const RenderWaterState& water, const RenderPassResourceAccess& access)
{
    // 水の媒質を描画で使うのに必要な資源 (媒質の表とアトラスのテクスチャ) を取り出す。すべてそろっていれば ready を真にする。
    WaterMediumBindings bindings;
    const auto mediumTable = view.waterMedium.table;
    ResourceManager& resources = core.Resources();
    bindings.ready = IsWaterMediumActive(water, access) && mediumTable.IsValid()
        && access.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && resources.Get(mediumTable);
    if (bindings.ready) {
        bindings.atlasTexture = resources.RenderTargets().GetColorTexture(core.Res().Target(resname::WATER_MEDIUM_ATLAS), 0);
        bindings.ready = bindings.atlasTexture.IsValid();
    }
    return bindings;
}
}
