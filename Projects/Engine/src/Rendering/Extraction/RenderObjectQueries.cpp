/// @file    RenderObjectQueries.cpp
/// @brief   描画の対象になる GameObject への問い合わせ。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#include "RenderObjectQueries.hpp"
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/GameObject.hpp>

namespace fbzz::scene {

AnimatorOwner FindAnimatorOwner(GameObject& go)
{
    // ここで Animator を見失うと、スキニングはバインドポーズ用の定数バッファへ落ち、Trail の初期位置もずれる。
    for (GameObject* current = &go; current; current = current->GetParent()) {
        if (auto* animator = current->GetComponent<AnimatorComponent>()) {
            return {current, animator};
        }
    }
    return {};
}

AnimatorComponent* FindAnimator(GameObject& go)
{
    return FindAnimatorOwner(go).animator;
}

bool ShouldRenderGameObject(const GameObject& go, fbzz::LayerMask mask)
{
    return go.activeInHierarchy() && fbzz::Layer::Contains(mask, go.layer);
}

} // namespace fbzz::scene
