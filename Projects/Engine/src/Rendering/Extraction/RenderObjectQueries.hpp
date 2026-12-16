/// @file    RenderObjectQueries.hpp
/// @brief   描画の対象になる GameObject への問い合わせ。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Engine/Api.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::scene {

class GameObject;
struct AnimatorComponent;

/// @brief 最も近い AnimatorComponent と、それを持つ GameObject の組。見つからなければ両方 null。
struct AnimatorOwner {
    GameObject* object = nullptr; ///< animator を持つ GameObject。
    AnimatorComponent* animator = nullptr; ///< 見つけた AnimatorComponent。
};

/// @brief AnimatorComponent を、自 GO から親 GO の順に探す。
/// @note 子 GO (submesh ごとの SkinnedMeshRenderer) は AnimatorComponent を持たない。モデル構造により複数階層下へ配置されるため、直親で打ち切らない。
[[nodiscard]] AnimatorOwner FindAnimatorOwner(GameObject& go);

/// @brief FindAnimatorOwner のうち AnimatorComponent だけが要るときの入口。
[[nodiscard]] FBZZ_ENGINE_API AnimatorComponent* FindAnimator(GameObject& go);

/// @brief このビューで描く GameObject か。
/// @param[in] mask ビューが描くレイヤー。
/// @return 階層で有効で、レイヤーが mask に含まれるなら true。
FBZZ_ENGINE_API bool ShouldRenderGameObject(const GameObject& go, fbzz::LayerMask mask);

} // namespace fbzz::scene
