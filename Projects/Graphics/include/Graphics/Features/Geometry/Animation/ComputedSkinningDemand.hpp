/// @file    ComputedSkinningDemand.hpp
/// @brief   現在のカメラと影が計算済みスキニング出力を必要とするか判定する。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#pragma once
#include <Graphics/Api.hpp>

namespace fbzz::renderer {
struct RenderObject;
struct RenderSelectionState;
struct ShadowSettings;
struct ViewVisibility;
struct VolumetricLightSettings;

/// @brief このビューで、物体のコンピュートスキニングの出力を今フレーム作る必要があるか (色か影のどちらかで使われるか)。
/// @param[in] visibility このビューの可視性の部品の束 (描画を許すレイヤー・判定ビューの錐台・距離・照明の入力・拡張の要求を読む)。
/// @param[in] selection 選択の輪郭とオブジェクトマスクを描くか (描くなら可視判定で省かない)。
/// @param[in] shadow 影の設定 (影が無効なら画面外の物は省ける)。
/// @param[in] volumetricLight 体積光の設定 (有効なら平行光源の影のカスケードを使う)。
/// @param[in] object 調べる物。
/// @param[in] unknownConsumers 出力を読む側が分からないなら true (省かない)。
/// @return 出力が要るなら true。
/// @note 候補は現在の world bounds と layer/LOD を捕捉した値。材質未解決なら色・影の候補を保守的に残す。
/// @note 未知 consumer・Ray・mask・不明な bounds は全処理へ戻す。資源照会と統計の変更を行わない。
[[nodiscard]] FBZZ_GRAPHICS_API bool RequiresComputedSkinning(const ViewVisibility& visibility, const RenderSelectionState& selection,
    const ShadowSettings& shadow, const VolumetricLightSettings& volumetricLight, const RenderObject& object, bool unknownConsumers = false);
}
