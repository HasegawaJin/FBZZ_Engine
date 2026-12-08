/// @file    AnimatorControllerBinding.hpp
/// @brief   Animator Controller アセットと AnimatorComponent の間でステートマシン定義をコピーする。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>

namespace fbzz::scene {

struct AnimatorComponent;

/// @brief Controller アセットの定義を Animator へ反映する。
/// @param[in] asset 反映元の Controller アセット。
/// @param[in,out] animator 定義を書き込む Animator。再生状態は初期化するが、同じ Controller の再反映では再生中のステートと同名 Layer の実行状態を維持する。
/// @note Trigger パラメーターの値は反映時に false へ戻す。
FBZZ_ENGINE_API void ApplyAnimatorControllerAsset(const asset::AnimatorControllerAsset& asset,
                                                  AnimatorComponent& animator);

/// @brief Animator のステートマシン定義を Controller アセットとして取り出す。
/// @param[in] animator 取り出し元の Animator。再生状態とエディターのノード配置は含まない。
/// @return Animator の定義を複製した Controller アセット。
[[nodiscard]] FBZZ_ENGINE_API asset::AnimatorControllerAsset MakeAnimatorControllerAsset(
    const AnimatorComponent& animator);

} // namespace fbzz::scene
