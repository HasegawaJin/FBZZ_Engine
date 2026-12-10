/// @file    UIAnimatorSystem.cpp
/// @brief   UIAnimator の Tween 評価。
/// @author  Hasegawa Jin
/// @date    2026-05-23

/// @note 時間経過に応じて UIImage の色と Transform の位置を更新する。
/// @note UISystem より前に呼ぶことで描画へ反映される。
#include "Engine/Scene/Systems/UI/UIAnimatorSystem.hpp"
#include <Math/LinearAlgebra/Vector4.hpp>
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/GameObject.hpp"
#include "Engine/Scene/Components/UI/UIAnimator.hpp"
#include "Engine/Scene/Components/UI/UIImage.hpp"
#include "Engine/Scene/Components/UI/UIText.hpp"
#include <Core/Logger/Logger.hpp>
#include "Math/LinearAlgebra/Quaternion.hpp"
#include "Math/LinearAlgebra/Vector3.hpp"
#include <algorithm>
#include <cmath>

namespace fbzz::scene {

namespace {

float ApplyEasing(float t, UIEasingType easing)
{
    switch (easing) {
    case UIEasingType::EaseIn:
        return t * t;
    case UIEasingType::EaseOut:
        return 1.0f - (1.0f - t) * (1.0f - t);
    case UIEasingType::EaseInOut:
        return t < 0.5f ? 2.0f * t * t : 1.0f - 2.0f * (1.0f - t) * (1.0f - t);
    // 線形
    default:
        return t;
    }
}

math::Vector2 LerpV2(const math::Vector2& a, const math::Vector2& b, float t)
{
    return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t };
}

/// @brief active のまま elapsed をラップしたとき didWrap = true を返す。
/// @note fmod の結果が厳密に 0.0f にならない浮動小数点誤差があるため、pingPong の折り返し
/// @note 検出を elapsed の値比較ではなくフラグで行う。
void AdvanceTween(float& elapsed, float duration, bool loop, float dt, bool& active, bool& didWrap)
{
    didWrap = false;
    if (!active) {
        return;
    }
    elapsed += dt;
    if (elapsed >= duration) {
        if (loop) {
            elapsed = std::fmod(elapsed, duration);
            didWrap = true;
        } else {
            elapsed = duration;
            active  = false;
        }
    }
}

/// @note 数値トゥイーンを 1 段進め、この瞬間の値を返す。active でなければ書かない。
bool EvaluateFloatTween(UIFloatTween& tween, float dt, float& out)
{
    if (!tween.active) {
        return false;
    }
    bool didWrap = false;
    AdvanceTween(tween.elapsed, tween.duration, tween.loop, dt, tween.active, didWrap);
    float t = (tween.duration > 0.0f)
        ? std::clamp(tween.elapsed / tween.duration, 0.0f, 1.0f) : 1.0f;
    t = ApplyEasing(t, tween.easing);
    out = tween.from + (tween.to - tween.from) * t;
    if (tween.loop && tween.pingPong && didWrap) {
        std::swap(tween.from, tween.to);
    }
    return true;
}

void ProcessGO(GameObject& go, float dt);

/// @brief トゥイーンを 1 段進め、イージング適用後の進行度 (0..1) を返す。
template<class Tween>
float AdvanceTweenProgress(Tween& tween, float dt, bool& didWrap)
{
    AdvanceTween(tween.elapsed, tween.duration, tween.loop, dt, tween.active, didWrap);
    const float t = (tween.duration > 0.0f) ? std::clamp(tween.elapsed / tween.duration, 0.0f, 1.0f) : 1.0f;
    return ApplyEasing(t, tween.easing);
}

/// @brief ループ + pingPong のトゥイーンが一周したとき、from と to を入れ替えて往復させる。
template<class Tween>
void SwapOnPingPong(Tween& tween, bool didWrap)
{
    if (tween.loop && tween.pingPong && didWrap) {
        std::swap(tween.from, tween.to);
    }
}

/// @brief 子 GameObject を順に処理する。
void ProcessChildren(GameObject& go, float dt)
{
    for (int i = 0; i < go.GetChildCount(); ++i) {
        if (GameObject* child = go.GetChild(i)) {
            ProcessGO(*child, dt);
        }
    }
}

/// @brief 待ちは全トゥイーン共通の前段。待っている間は 1 つも進めない。
/// @note 「0.1 秒後に色と位置を同時に動かす」が普通の使い方で、個別に持たせると必ずどれかがずれる。
/// @return まだ待っているなら true。
bool IsWaitingForDelay(UIAnimator& anim, float dt)
{
    if (anim.delayElapsed < anim.delay) {
        anim.delayElapsed += dt;
        return anim.delayElapsed < anim.delay;
    }
    return false;
}

/// @brief 色 Tween: UIImage または UIText が必要。どちらも無ければ一度だけ警告する。
void StepColorTween(const GameObject& go, UIAnimator& anim, UIImage* image, UIText* text, float dt)
{
    UIColorTween& ct = anim.colorTween;
    if (!ct.active) {
        return;
    }
    if (!image && !text) {
        static bool s_warnedColor = false;
        if (!s_warnedColor) {
            FBZZ_LOG_WARN("UIAnimatorSystem: colorTween is active but no UIImage/UIText found on '%s'",
                          go.name.c_str());
            s_warnedColor = true;
        }
        return;
    }
    bool didWrap = false;
    const float t = AdvanceTweenProgress(ct, dt, didWrap);
    const math::Vector4 col = math::Vector4::Lerp(ct.from, ct.to, t);
    if (image && image->enabled) {
        image->color = col;
    }
    if (text  && text->enabled) {
        text->color  = col;
    }
    SwapOnPingPong(ct, didWrap);
}

/// @brief 位置 Tween: UIImage の有無に依存しない。
void StepPositionTween(GameObject& go, UIAnimator& anim, float dt)
{
    UIPositionTween& pt = anim.positionTween;
    if (!pt.active) {
        return;
    }
    bool didWrap = false;
    const float t = AdvanceTweenProgress(pt, dt, didWrap);
    const math::Vector2 posVal = LerpV2(pt.from, pt.to, t);
    go.transform.position.x = posVal.x;
    go.transform.position.y = posVal.y;
    SwapOnPingPong(pt, didWrap);
}

/// @brief スケール Tween。
void StepScaleTween(GameObject& go, UIAnimator& anim, float dt)
{
    UIScaleTween& st = anim.scaleTween;
    if (!st.active) {
        return;
    }
    bool didWrap = false;
    const float t = AdvanceTweenProgress(st, dt, didWrap);
    const math::Vector2 scaleVal = LerpV2(st.from, st.to, t);
    go.transform.scale.x = scaleVal.x;
    go.transform.scale.y = scaleVal.y;
    SwapOnPingPong(st, didWrap);
}

/// @brief 数値トゥイーン (回転・塗り潰し・マテリアル) を進める。
void StepScalarTweens(GameObject& go, UIAnimator& anim, UIImage* image, float dt)
{
    // 回転 Tween: 度で持ち、Z 軸だけを回す。UI の回転は必ず画面に平行な 1 軸で
    // オイラー角の曖昧さが起きないため、クォータニオンにせず度のまま補間する方が往復も素直。
    if (float degrees = 0.0f; EvaluateFloatTween(anim.rotationTween, dt, degrees)) {
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        go.transform.rotation =
            math::Quaternion::FromAxisAngle(math::Vector3{ 0.0f, 0.0f, 1.0f },
                                            degrees * kDegToRad);
    }

    // 塗り潰し Tween: クールダウンや充填の演出。
    if (float fill = 0.0f; EvaluateFloatTween(anim.fillTween, dt, fill)) {
        if (image) {
            image->fillAmount = std::clamp(fill, 0.0f, 1.0f);
        }
    }

    // マテリアルの 1 パラメータ。要素ごとの上書きへ書くので、同じ .mat を
    // 使う他の要素へは波及しない (UIImage.hpp の materialParamOverrides を参照)。
    if (float param = 0.0f; EvaluateFloatTween(anim.materialTween, dt, param)) {
        if (image && !anim.materialParam.empty()) {
            auto& values = image->materialParamOverrides[anim.materialParam];
            values.assign(1, param);
        }
    }
}

void ProcessGO(GameObject& go, float dt)
{
    if (!go.activeInHierarchy()) {
        return;
    }

    auto* anim  = go.GetComponent<UIAnimator>();
    auto* image = go.GetComponent<UIImage>();
    auto* text  = go.GetComponent<UIText>();

    if (anim && anim->enabled) {
        if (IsWaitingForDelay(*anim, dt)) {
            ProcessChildren(go, dt);
            return;
        }
        StepColorTween(go, *anim, image, text, dt);
        StepPositionTween(go, *anim, dt);
        StepScaleTween(go, *anim, dt);
        StepScalarTweens(go, *anim, image, dt);
    }

    ProcessChildren(go, dt);
}

} // namespace

ComponentAccess UIAnimatorSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<UIAnimator>()
        .Writes<UIAnimator, UIImage, UIText, Transform>();
}

OrderingHints UIAnimatorSystem::GetOrder() const
{
    return OrderingHints{}.Before<TransformLateUpdate>();
}

void UIAnimatorSystem::Update(SystemContext& ctx)
{
    if (ctx.scene.GetEntities<UIAnimator>().empty()) {
        return;
    }
    for (GameObject* root : ctx.scene.GetRootGameObjects()) {
        if (root) {
            ProcessGO(*root, ctx.dt);
        }
    }
}

} // namespace fbzz::scene
