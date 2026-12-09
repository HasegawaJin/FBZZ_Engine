/// @file    AnimationSampling.hpp
/// @brief   時刻付きキー列を 1 つの値へ落とすサンプリング関数群。
/// @author  Hasegawa Jin
/// @date    2026-08-26
///
/// AnimatorSystem (.anim) と SequenceSystem (.sequence) が共有する評価関数。
/// 実装を二重化すると補間結果がずれるため、ここに一本化する。
#pragma once

#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::asset {

/// @brief ticks を挟むキーの組。b が nullptr なら端の外 (または 1 本だけ) で a の値をそのまま使う。
template<typename Key>
struct KeySegment {
    const Key* a = nullptr; ///< 区間の前のキー。端の外なら端のキー。
    const Key* b = nullptr; ///< 区間の後のキー。補間しないとき nullptr。
    float      t = 0.0f;    ///< a から b へ進んだ割合 [0,1)。b が nullptr なら 0。
    double     span = 0.0;  ///< b.time - a.time (tick)。b が nullptr なら 0。
};

/// @brief ticks を挟むキーの組を二分探索で探す。upper_bound の結果が begin/end になる経路を端の判定で避ける。
/// @param[in] keys 時刻の昇順に並んだキー列。空でないこと。
/// @param[in] ticks 評価する時刻 (tick)。NaN でないこと。
template<typename Key>
[[nodiscard]] KeySegment<Key> LocateKeySegment(const std::vector<Key>& keys, double ticks)
{
    if (keys.size() == 1 || ticks <= keys.front().time) {
        return { &keys.front() };
    }
    if (ticks >= keys.back().time) {
        return { &keys.back() };
    }
    const auto upper = std::upper_bound(keys.begin(), keys.end(), ticks,
        [](double value, const Key& key) { return value < key.time; });
    KeySegment<Key> segment;
    segment.b = &*upper;
    segment.a = &*(upper - 1);
    segment.span = segment.b->time - segment.a->time;
    segment.t = segment.span > 0.0 ? static_cast<float>((ticks - segment.a->time) / segment.span) : 0.0f;
    return segment;
}

[[nodiscard]] inline math::Vector3 SampleVectorKeys(const std::vector<VectorKey>& keys,
                                                    double ticks,
                                                    const math::Vector3& fallback,
                                                    AnimInterp interp = AnimInterp::Linear)
{
    if (keys.empty()) {
        return fallback;
    }
    const auto segment = LocateKeySegment(keys, ticks);
    if (!segment.b || interp == AnimInterp::Step) {
        return segment.a->value;
    }
    return math::Vector3::Lerp(segment.a->value, segment.b->value, segment.t);
}

[[nodiscard]] inline math::Quaternion SampleQuaternionKeys(const std::vector<QuaternionKey>& keys,
                                                           double ticks,
                                                           const math::Quaternion& fallback,
                                                           AnimInterp interp = AnimInterp::Linear)
{
    if (keys.empty()) {
        return fallback;
    }
    const auto segment = LocateKeySegment(keys, ticks);
    if (!segment.b || interp == AnimInterp::Step) {
        return segment.a->value;
    }
    return math::Quaternion::Slerp(segment.a->value, segment.b->value, segment.t).Normalized();
}

[[nodiscard]] inline float SampleFloatKeys(const std::vector<FloatKey>& keys,
                                           double ticks,
                                           AnimInterp interp)
{
    // NaN は順序付き区間を定められないため、upper_bound に渡して end() を間接参照する経路を避ける。
    if (std::isnan(ticks) || keys.empty()) {
        return 0.0f;
    }
    const auto segment = LocateKeySegment(keys, ticks);
    if (!segment.b || interp == AnimInterp::Step) {
        return segment.a->value;
    }
    const FloatKey& a = *segment.a;
    const FloatKey& b = *segment.b;
    const float t = segment.t;
    if (interp != AnimInterp::Cubic) {
        return a.value + (b.value - a.value) * t;
    }
    const float t2 = t * t;
    const float t3 = t2 * t;
    const float duration = static_cast<float>(segment.span);
    return (2.0f * t3 - 3.0f * t2 + 1.0f) * a.value
         + (t3 - 2.0f * t2 + t) * a.outTangent * duration
         + (-2.0f * t3 + 3.0f * t2) * b.value
         + (t3 - t2) * b.inTangent * duration;
}

[[nodiscard]] inline math::Vector2 SampleVector2Keys(const std::vector<Vector2Key>& keys,
                                                     double ticks,
                                                     AnimInterp interp)
{
    if (keys.empty()) {
        return math::Vector2::ZERO;
    }
    const auto segment = LocateKeySegment(keys, ticks);
    if (!segment.b || interp == AnimInterp::Step) {
        return segment.a->value;
    }
    return math::Vector2::Lerp(segment.a->value, segment.b->value, segment.t);
}

[[nodiscard]] inline math::Vector4 SampleVector4Keys(const std::vector<Vector4Key>& keys,
                                                     double ticks,
                                                     AnimInterp interp)
{
    if (keys.empty()) {
        return math::Vector4::ZERO;
    }
    const auto segment = LocateKeySegment(keys, ticks);
    if (!segment.b || interp == AnimInterp::Step) {
        return segment.a->value;
    }
    return segment.a->value + (segment.b->value - segment.a->value) * segment.t;
}

/// 補間しない値 (int / bool) は直前のキーをそのまま返す。
template<typename Key>
[[nodiscard]] const Key& SampleDiscreteKey(const std::vector<Key>& keys, double ticks)
{
    const auto upper = std::upper_bound(keys.begin(), keys.end(), ticks,
        [](double value, const Key& key) { return value < key.time; });
    return upper == keys.begin() ? keys.front() : *(upper - 1);
}

} // namespace fbzz::asset
