/// @file    AssetKindPreview.hpp
/// @brief   アセット種別 (AssetKind) に対する Editor のプレビュー可否の問い合わせ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::assetpreview {

/// @brief プレビューを「本文を読んで解析する」種別か (マテリアル・プレファブ・VFX・地形・カーブ・グラディエント)。
/// @note これらはサイズが 1 MiB を超えるとプレビューを諦める。InstanceSet は拡張子ではなく中身で決まるため含まない。
[[nodiscard]] constexpr bool IsTextPreviewKind(asset::AssetKind kind)
{
    switch (kind) {
    case asset::AssetKind::Material:
    case asset::AssetKind::Prefab:
    case asset::AssetKind::Vfx:
    case asset::AssetKind::Terrain:
    case asset::AssetKind::Curve:
    case asset::AssetKind::Gradient:
        return true;
    default:
        return false;
    }
}

/// @brief Asset Browser が .open 系の編集面 (asset.open) へ渡せるドキュメント種別か。
/// @note シーン・プレファブ・VFX・流体・アニメーターコントローラー・ビヘイビアツリー・シンセ・シーケンス。
[[nodiscard]] constexpr bool IsOpenableDocumentKind(asset::AssetKind kind)
{
    switch (kind) {
    case asset::AssetKind::Scene:
    case asset::AssetKind::Prefab:
    case asset::AssetKind::Vfx:
    case asset::AssetKind::Fluid:
    case asset::AssetKind::AnimatorController:
    case asset::AssetKind::BehaviorTree:
    case asset::AssetKind::Synth:
    case asset::AssetKind::Sequence:
        return true;
    default:
        return false;
    }
}

} // namespace fbzz::editor::assetpreview
