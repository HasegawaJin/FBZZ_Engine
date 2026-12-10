/// @file    AnimatorBlendTree.cpp
/// @brief   クリップの検索と、ブレンドツリーの重み・進行・ステートの長さの計算。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>
#include <vector>
#include "AnimationClipHelpers.hpp"
#include <Math/Scalar/MathUtils.hpp>

namespace fbzz::scene {

using animation_clip_detail::FindClipBySource;


namespace animator_system_detail {

namespace {

const asset::AnimationClip* FindClipForMotion(const AnimatorComponent& animator,
                                              const BlendTreeMotion& motion)
{
    if (const auto* clip =
            FindClipBySource(animator, motion.sourcePath, motion.clipName)) {
        return clip;
    }
    if (!motion.clipName.empty()) {
        if (const auto* clip = FindClipByName(animator, motion.clipName)) {
            return clip;
        }
    }
    if (motion.clipIndex >= 0 &&
        motion.clipIndex < static_cast<int>(animator.ClipCount())) {
        return &animator.ClipAt(static_cast<size_t>(motion.clipIndex));
    }
    return nullptr;
}

struct WeightedMotion {
    const BlendTreeMotion* motion = nullptr;
    float                  weight = 0.0f;
};

std::vector<WeightedMotion> Compute1DWeights(const AnimatorComponent& animator,
                                             const BlendTree1D& tree)
{
    std::vector<WeightedMotion> result;
    if (tree.motions.empty()) {
        return result;
    }

    std::vector<const BlendTreeMotion*> sorted;
    sorted.reserve(tree.motions.size());
    for (const auto& motion : tree.motions) {
        sorted.push_back(&motion);
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const auto* a, const auto* b) { return a->threshold < b->threshold; });

    const float value = tree.dampTime > math::EPSILON &&
                        tree.dampedValueInitialized
        ? tree.dampedValue
        : animator.GetFloat(tree.paramName);
    if (sorted.size() == 1 || value <= sorted.front()->threshold) {
        return { { sorted.front(), 1.0f } };
    }
    if (value >= sorted.back()->threshold) {
        return { { sorted.back(), 1.0f } };
    }

    for (size_t i = 0; i + 1 < sorted.size(); ++i) {
        const float a = sorted[i]->threshold;
        const float b = sorted[i + 1]->threshold;
        if (value < a || value > b) {
            continue;
        }
        const float span = b - a;
        const float t = span > math::EPSILON ? (value - a) / span : 0.0f;
        return { { sorted[i], 1.0f - t }, { sorted[i + 1], t } };
    }
    return { { sorted.back(), 1.0f } };
}

std::vector<float> ComputeGradientBandWeights(
    const std::vector<const BlendTreeMotion*>& motions,
    float px,
    float py)
{
    std::vector<float> weights(motions.size(), 0.0f);
    if (motions.empty()) {
        return weights;
    }
    if (motions.size() == 1) {
        weights[0] = 1.0f;
        return weights;
    }

    for (size_t i = 0; i < motions.size(); ++i) {
        float score = 1.0f;
        bool compared = false;
        for (size_t j = 0; j < motions.size(); ++j) {
            if (i == j) {
                continue;
            }
            const float dx = motions[i]->posX - motions[j]->posX;
            const float dy = motions[i]->posY - motions[j]->posY;
            const float denominator = dx * dx + dy * dy;
            if (denominator <= math::EPSILON) {
                continue;
            }
            const float band =
                ((px - motions[j]->posX) * dx + (py - motions[j]->posY) * dy)
                / denominator;
            score = (std::min)(score, band);
            compared = true;
        }
        weights[i] = compared ? (std::max)(0.0f, score) : 1.0f;
    }

    const float sum = std::accumulate(weights.begin(), weights.end(), 0.0f);
    if (sum > math::EPSILON) {
        for (float& weight : weights) {
            weight /= sum;
        }
    } else {
        size_t nearest = 0;
        float nearestDistance = std::numeric_limits<float>::max();
        for (size_t i = 0; i < motions.size(); ++i) {
            const float dx = px - motions[i]->posX;
            const float dy = py - motions[i]->posY;
            const float distance = dx * dx + dy * dy;
            if (distance < nearestDistance) {
                nearestDistance = distance;
                nearest = i;
            }
        }
        weights[nearest] = 1.0f;
    }
    return weights;
}

/// @note 原点に最も近いモーションの添字と、その原点からの距離の 2 乗。
struct OriginMotion {
    size_t index    = 0;                                  ///< 原点に最も近いモーションの添字。
    float  distance = std::numeric_limits<float>::max();  ///< 原点からの距離の 2 乗。
};

/// @note 原点に最も近いモーションを探す。モーションが無ければ index は motions.size() になる。
OriginMotion FindOriginMotion(const std::vector<const BlendTreeMotion*>& motions)
{
    OriginMotion origin;
    origin.index = motions.size();
    for (size_t i = 0; i < motions.size(); ++i) {
        const float distance =
            motions[i]->posX * motions[i]->posX + motions[i]->posY * motions[i]->posY;
        if (distance < origin.distance) {
            origin.distance = distance;
            origin.index = i;
        }
    }
    return origin;
}

/// @note SimpleDirectional の、原点以外のモーションを方向だけの単位位置へ直したもの。
struct DirectionalMotions {
    std::vector<BlendTreeMotion> normalized;  ///< 単位位置へ直したモーション。
    std::vector<size_t>          indices;     ///< normalized の各要素が元の列で何番目か。
};

/// @note 原点のモーションと、原点にある (大きさが 0 の) モーションを除いて、方向だけの単位位置へ直して集める。
DirectionalMotions CollectDirectionalMotions(const std::vector<const BlendTreeMotion*>& motions,
                                             const OriginMotion& origin)
{
    DirectionalMotions result;
    result.normalized.reserve(motions.size());
    for (size_t i = 0; i < motions.size(); ++i) {
        if (i == origin.index && origin.distance <= math::EPSILON) {
            continue;
        }
        const float motionMagnitude = std::sqrt(
            motions[i]->posX * motions[i]->posX +
            motions[i]->posY * motions[i]->posY);
        if (motionMagnitude <= math::EPSILON) {
            continue;
        }
        result.normalized.push_back(*motions[i]);
        result.normalized.back().posX /= motionMagnitude;
        result.normalized.back().posY /= motionMagnitude;
        result.indices.push_back(i);
    }
    return result;
}

/// @note SimpleDirectional の重み。入力が原点付近なら原点のモーションだけを使い、
/// そうでなければ方向のモーションの重みを入力の大きさの分だけ配分して、残りを原点のモーションへ回す。
std::vector<float> ComputeSimpleDirectionalWeights(
    const std::vector<const BlendTreeMotion*>& motions, float px, float py)
{
    // 原点に最も近いモーションを探す。入力が原点付近なら、そのモーションだけを使う。
    const OriginMotion origin = FindOriginMotion(motions);

    std::vector<float> weights;
    const float magnitude = std::sqrt(px * px + py * py);
    if (magnitude <= math::EPSILON) {
        weights.assign(motions.size(), 0.0f);
        weights[origin.index] = 1.0f;
        return weights;
    }

    // 原点以外のモーションを、方向だけの単位位置に直して集める。
    const DirectionalMotions directionalMotions = CollectDirectionalMotions(motions, origin);
    std::vector<const BlendTreeMotion*> directional;
    directional.reserve(directionalMotions.normalized.size());
    for (const auto& motion : directionalMotions.normalized) {
        directional.push_back(&motion);
    }

    // 方向のモーションの重みを求めて、入力の大きさの分だけ配分する。残りは原点のモーションへ回す。
    weights.assign(motions.size(), 0.0f);
    const float directionAmount = std::clamp(magnitude, 0.0f, 1.0f);
    if (directional.empty()) {
        weights[origin.index] = 1.0f;
        return weights;
    }
    const auto directionalWeights =
        ComputeGradientBandWeights(directional, px / magnitude, py / magnitude);
    if (origin.distance <= math::EPSILON) {
        weights[origin.index] = 1.0f - directionAmount;
    }
    for (size_t i = 0; i < directionalWeights.size(); ++i) {
        weights[directionalMotions.indices[i]] = directionalWeights[i] * directionAmount;
    }
    return weights;
}

std::vector<WeightedMotion> Compute2DWeights(const AnimatorComponent& animator,
                                             const BlendTree2D& tree)
{
    std::vector<WeightedMotion> result;
    if (tree.motions.empty()) {
        return result;
    }

    // 入力の値は、減衰が有効なら減衰済みの値、無効なら Animator のパラメーターから取る。
    const bool damped = tree.dampTime > math::EPSILON && tree.dampedValueInitialized;
    const float px = damped ? tree.dampedX : animator.GetFloat(tree.paramX);
    const float py = damped ? tree.dampedY : animator.GetFloat(tree.paramY);
    // 有効なモーションだけを集める。
    std::vector<const BlendTreeMotion*> motions;
    motions.reserve(tree.motions.size());
    for (const auto& motion : tree.motions) {
        motions.push_back(&motion);
    }

    // ブレンドの種類ごとに、入力点に対する各モーションの重みを求める。
    const std::vector<float> weights = tree.type == BlendTree2DType::SimpleDirectional
        ? ComputeSimpleDirectionalWeights(motions, px, py)
        : ComputeGradientBandWeights(motions, px, py);

    // 重みを持つモーションだけを結果へ移す。
    for (size_t i = 0; i < motions.size(); ++i)
        if (weights[i] > math::EPSILON) {
            result.push_back({ motions[i], weights[i] });
        }
    return result;
}

std::vector<WeightedMotion> ComputeStateWeights(const AnimatorComponent& animator,
                                                const AnimationState& state)
{
    if (state.mode == AnimationStateMode::BlendTree1D) {
        return Compute1DWeights(animator, state.blendTree1D);
    }
    if (state.mode == AnimationStateMode::BlendTree2D) {
        return Compute2DWeights(animator, state.blendTree2D);
    }
    return {};
}

} // namespace

/// @brief クリップ名で探す。完全一致を優先し、無ければ大文字小文字を無視した部分一致。
/// @note エクスポーターによっては "Walk" が "Armature|Walk" のようにプレフィックス付きになる。
const asset::AnimationClip* FindClipByName(const AnimatorComponent& animator,
                                           const std::string& clipName)
{
    if (clipName.empty() || animator.ClipCount() == 0) {
        return nullptr;
    }

    for (const auto& c : animator.Clips())
        if (c.name == clipName) {
            return &c;
        }

    auto toLower = [](std::string s) {
        for (auto& ch : s) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return s;
    };
    const std::string lowerTarget = toLower(clipName);
    for (const auto& c : animator.Clips()) {
        if (toLower(c.name).find(lowerTarget) != std::string::npos) {
            return &c;
        }
    }

    return nullptr;
}

/// @brief ステートのクリップを Source → 名前 → clipIndex の順で解決する。
/// @note Mixamo はクリップ名が "mixamo.com" になり名前検索が効かないので clipIndex へ落とす。
const asset::AnimationClip* FindClipForState(const AnimatorComponent& animator,
                                             const AnimationState& state)
{
    if (const auto* clip =
            FindClipBySource(animator, state.sourcePath, state.clipName)) {
        return clip;
    }
    if (!state.clipName.empty()) {
        if (const auto* c = FindClipByName(animator, state.clipName)) {
            return c;
        }
    }
    const int idx = state.clipIndex;
    if (idx >= 0 && idx < static_cast<int>(animator.ClipCount())) {
        return &animator.ClipAt(idx);
    }
    return nullptr;
}

std::vector<WeightedClip> BuildStateClips(const AnimatorComponent& animator,
                                          const AnimationState& state,
                                          float stateTime)
{
    std::vector<WeightedClip> result;
    const auto isReverse = [&animator, &state](float motionSpeed) {
        return animator.speed * state.speed * motionSpeed < 0.0f;
    };

    if (state.mode == AnimationStateMode::Clip) {
        if (const auto* clip = FindClipForState(animator, state)) {
            const double tps = clip->ticksPerSecond > 0.0 ? clip->ticksPerSecond : 30.0;
            result.push_back({
                clip, nullptr, static_cast<double>(stateTime) * tps, 1.0f, state.ikWeight,
                ResolveRootMotion(animator, *clip), isReverse(1.0f)
            });
        }
        return result;
    }

    for (const auto& weighted : ComputeStateWeights(animator, state)) {
        const auto* clip = FindClipForMotion(animator, *weighted.motion);
        if (!clip) {
            continue;
        }
        const double tps = clip->ticksPerSecond > 0.0 ? clip->ticksPerSecond : 30.0;
        const float duration = static_cast<float>(clip->GetDurationSeconds());
        float motionTime = stateTime * weighted.motion->speed;
        const bool sync1D = state.mode == AnimationStateMode::BlendTree1D &&
                            state.blendTree1D.syncNormalizedTime &&
                            state.blendTree1D.normalizedPhaseInitialized;
        const bool sync2D = state.mode == AnimationStateMode::BlendTree2D &&
                            state.blendTree2D.syncNormalizedTime &&
                            state.blendTree2D.normalizedPhaseInitialized;
        if (sync1D || sync2D) {
            // 共通の 0..1 位相を各クリップ長へ写す。個別に Wrap すると weight 0 から戻った Walk が別位相で現れる。
            motionTime = (sync1D ? state.blendTree1D.normalizedPhase
                                 : state.blendTree2D.normalizedPhase) * duration;
        } else {
            motionTime = state.loop
                ? WrapTime(motionTime, duration)
                : std::clamp(motionTime, 0.0f, duration);
        }
        result.push_back({
            clip,
            weighted.motion,
            static_cast<double>(motionTime) * tps,
            weighted.weight,
            // State は全体係数、Motion は固有係数。BlendTree を一括調整しつつ Run だけ足 IK を弱められる。
            state.ikWeight * weighted.motion->ikWeight,
            ResolveRootMotion(animator, *clip),
            isReverse(weighted.motion->speed)
        });
    }

    const float sum = std::accumulate(
        result.begin(), result.end(), 0.0f,
        [](float total, const WeightedClip& clip) { return total + clip.weight; });
    if (sum > math::EPSILON)
        for (auto& clip : result) {
            clip.weight /= sum;
        }
    return result;
}

float GetStateDuration(const AnimatorComponent& animator, const AnimationState& state)
{
    if (state.mode == AnimationStateMode::Clip) {
        const auto* clip = FindClipForState(animator, state);
        if (!clip) {
            return 0.0f;
        }
        return static_cast<float>(clip->GetDurationSeconds());
    }

    // BlendTree の周期は Weight に依存させず全 Motion の最大実効長で固定する。加重平均だと Damping 中に周期が縮んで巻き戻る。
    float duration = 0.0f;
    const auto accumulateMotionDuration = [&](const BlendTreeMotion& motion) {
        const auto* clip = FindClipForMotion(animator, motion);
        if (!clip) {
            return;
        }
        const float speed = (std::max)(std::abs(motion.speed), 1e-4f);
        duration = (std::max)(
            duration,
            static_cast<float>(clip->GetDurationSeconds()) / speed);
    };

    if (state.mode == AnimationStateMode::BlendTree1D) {
        for (const auto& motion : state.blendTree1D.motions) {
            accumulateMotionDuration(motion);
        }
    } else if (state.mode == AnimationStateMode::BlendTree2D) {
        for (const auto& motion : state.blendTree2D.motions) {
            accumulateMotionDuration(motion);
        }
    }
    return duration;
}

/// @brief BlendTree の入力値を時定数 dampTime [s] の指数補間で平滑化する。
/// @note Script が離散的に値を入れても Weight を連続させる。2D は入力を離した瞬間の方向の飛びも抑える。
void UpdateBlendTreeDampingIn(AnimatorComponent& animator,
                              std::vector<AnimationState>& states,
                              float dt)
{
    if (!animator.playing) {
        return;
    }

    const auto damp = [dt](float current, float target, float dampTime) {
        const float alpha =
            1.0f - std::exp(-(std::max)(dt, 0.0f) / (std::max)(dampTime, 1e-4f));
        float value = current + (target - current) * std::clamp(alpha, 0.0f, 1.0f);
        // 指数補間は目標に届かないので近傍で確定する。極小 weight のクリップを評価し続けると定常負荷が倍になる。
        const float snapEpsilon = (std::max)(0.001f, std::abs(target) * 0.001f);
        if (std::abs(target - value) <= snapEpsilon) {
            value = target;
        }
        return value;
    };

    for (auto& state : states) {
        if (state.mode == AnimationStateMode::BlendTree1D) {
            auto& tree = state.blendTree1D;
            const float target = animator.GetFloat(tree.paramName);
            if (!tree.dampedValueInitialized || tree.dampTime <= math::EPSILON) {
                tree.dampedValue = target;
                tree.dampedValueInitialized = true;
                continue;
            }
            tree.dampedValue = damp(tree.dampedValue, target, tree.dampTime);
        } else if (state.mode == AnimationStateMode::BlendTree2D) {
            auto& tree = state.blendTree2D;
            const float targetX = animator.GetFloat(tree.paramX);
            const float targetY = animator.GetFloat(tree.paramY);
            if (!tree.dampedValueInitialized || tree.dampTime <= math::EPSILON) {
                tree.dampedX = targetX;
                tree.dampedY = targetY;
                tree.dampedValueInitialized = true;
                continue;
            }
            tree.dampedX = damp(tree.dampedX, targetX, tree.dampTime);
            tree.dampedY = damp(tree.dampedY, targetY, tree.dampTime);
        }
    }
}

void UpdateBlendTreeDamping(AnimatorComponent& animator, float dt)
{
    UpdateBlendTreeDampingIn(animator, animator.states, dt);
}

/// @brief 現在の Weight でサイクル周波数を加重平均し、共通の正規化位相を積分する。
/// @note 最長クリップへ引き伸ばす同期だと本来の速度が失われる。単独 Motion は元速度、ブレンド中は中間テンポになる。
void AdvanceBlendTreePhase(AnimatorComponent& animator,
                           AnimationState& state,
                           float stateTime,
                           float dt)
{
    if (!animator.playing) {
        return;
    }
    const bool is1D = state.mode == AnimationStateMode::BlendTree1D &&
                      state.blendTree1D.syncNormalizedTime;
    const bool is2D = state.mode == AnimationStateMode::BlendTree2D &&
                      state.blendTree2D.syncNormalizedTime;
    if (!is1D && !is2D) {
        return;
    }

    float cycleFrequency = 0.0f;
    float validWeight = 0.0f;
    for (const auto& weighted : ComputeStateWeights(animator, state)) {
        const asset::AnimationClip* clip =
            FindClipForMotion(animator, *weighted.motion);
        if (!clip) {
            continue;
        }
        const float duration = static_cast<float>(clip->GetDurationSeconds());
        if (duration <= math::EPSILON) {
            continue;
        }
        cycleFrequency += weighted.weight * weighted.motion->speed / duration;
        validWeight += weighted.weight;
    }
    if (validWeight <= math::EPSILON) {
        return;
    }
    cycleFrequency /= validWeight;

    float& phase = is1D ? state.blendTree1D.normalizedPhase
                        : state.blendTree2D.normalizedPhase;
    bool&  initialized = is1D ? state.blendTree1D.normalizedPhaseInitialized
                              : state.blendTree2D.normalizedPhaseInitialized;
    if (!initialized) {
        phase = state.loop
            ? stateTime * cycleFrequency -
                std::floor(stateTime * cycleFrequency)
            : math::Clamp01(stateTime * cycleFrequency);
        initialized = true;
        return;
    }

    phase += dt * state.speed * animator.speed * cycleFrequency;
    if (state.loop) {
        phase -= std::floor(phase);
    } else {
        phase = math::Clamp01(phase);
    }
}

} // namespace animator_system_detail
} // namespace fbzz::scene
