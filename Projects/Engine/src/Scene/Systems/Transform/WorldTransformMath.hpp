/// @file    WorldTransformMath.hpp
/// @brief   親のワールド姿勢と子のローカル姿勢から、子のワールド姿勢を 4 成分ずつまとめて計算する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
/// @note シーンの全個体を 1 フレームに 3 回計算し直すので、1 個あたりの命令数とメモリの待ち時間がフレーム時間にそのまま出る。
/// @note 加算の順序は Quaternion と Vector3 の演算と同じ。丸めの向きを変えても、結果はビット単位で一致する。
/// @see Docs/design/math-simd.md
#pragma once
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/Simd/Simd.hpp>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace fbzz::scene::world_pose_detail {

/// @brief 位置・回転・倍率を 4 成分ずつ持つ姿勢。position と scale の 4 番目の成分は意味を持たない。
struct PoseLanes {
    math::simd::Vec position; ///< 位置 (x, y, z)。
    math::simd::Vec rotation; ///< 回転 (x, y, z, w)。
    math::simd::Vec scale; ///< 軸ごとの倍率 (x, y, z)。
};

/// @brief 親子を合成した姿勢と、正規化できたかを調べるための長さ。
struct ComposedPose {
    PoseLanes world; ///< 合成したワールド姿勢。rotationLength がほぼ 0 なら回転は使えない。
    float rotationLength; ///< 正規化する前の回転の長さ。
};

/// @brief ローカルの位置・回転・倍率を読む。
/// @param[in] transform 読む姿勢。
/// @return 4 成分ずつの姿勢。
/// @note 位置と倍率は 12 バイトだが 16 バイトずつ読む。どちらの後ろにも同じ Transform の値が続くので、構造体の外は読まない。
inline PoseLanes LoadLocalPose(const Transform& transform)
{
    static_assert(sizeof(Transform) == 88, "Transform の並びを変えたら、16 バイトずつ読む範囲を見直す");
    return {math::simd::Load4(&transform.position.x), math::simd::Load4(&transform.rotation.x),
        math::simd::Load4(&transform.scale.x)};
}

/// @brief ワールドの位置・回転・倍率を読む。
/// @param[in] transform 読む姿勢。
/// @return 4 成分ずつの姿勢。
inline PoseLanes LoadWorldPose(const Transform& transform)
{
    return {math::simd::Load4(&transform.GetWorldPosition().x), math::simd::Load4(&transform.GetWorldRotation().x),
        math::simd::Load4(&transform.GetWorldScale().x)};
}

/// @brief 先頭の 3 成分を Vector3 にする。
/// @param[in] value 変換する 4 成分。
/// @return x・y・z。
inline math::Vector3 ToVector3(math::simd::Vec value)
{
    math::Vector3 result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

/// @brief 4 成分を Quaternion にする。
/// @param[in] value 変換する 4 成分。
/// @return x・y・z・w。
inline math::Quaternion ToQuaternion(math::simd::Vec value)
{
    math::Quaternion result;
    math::simd::Store4(&result.x, value);
    return result;
}

/// @brief ワールドの位置・回転・倍率を書く。
/// @param[in] world 書く姿勢。
/// @param[out] transform 書き込み先。
/// @note 公開の設定関数を通す。静的な影の境界に使われている個体では、値の変化が描画側へ伝わる。
inline void StoreWorldPose(const PoseLanes& world, Transform& transform)
{
    transform.SetWorldPosition(ToVector3(world.position));
    transform.SetWorldRotation(ToQuaternion(world.rotation));
    transform.SetWorldScale(ToVector3(world.scale));
}

/// @brief 回転の積 left * right を求める。
/// @param[in] left 後に適用する回転。
/// @param[in] right 先に適用する回転。
/// @return 正規化していない積。
/// @note 引き算の項は、積を求めてから符号を反転して足す。先に符号を反転すると、丸めの向きを変えたときに値がずれる。
/// @see Projects/Math/include/Math/LinearAlgebra/Quaternion.hpp Quaternion::operator*
inline math::simd::Vec MultiplyRotation(math::simd::Vec left, math::simd::Vec right)
{
    using math::simd::SplatLane;
    const auto wzyx = _mm_shuffle_ps(right, right, _MM_SHUFFLE(0, 1, 2, 3));
    const auto zwxy = _mm_shuffle_ps(right, right, _MM_SHUFFLE(1, 0, 3, 2));
    const auto yxwz = _mm_shuffle_ps(right, right, _MM_SHUFFLE(2, 3, 0, 1));
    auto sum = _mm_mul_ps(SplatLane<3>(left), right);
    sum = _mm_add_ps(sum, _mm_xor_ps(_mm_mul_ps(SplatLane<0>(left), wzyx), _mm_setr_ps(0.0f, -0.0f, 0.0f, -0.0f)));
    sum = _mm_add_ps(sum, _mm_xor_ps(_mm_mul_ps(SplatLane<1>(left), zwxy), _mm_setr_ps(0.0f, 0.0f, -0.0f, -0.0f)));
    return _mm_add_ps(sum, _mm_xor_ps(_mm_mul_ps(SplatLane<2>(left), yxwz), _mm_setr_ps(-0.0f, 0.0f, 0.0f, -0.0f)));
}

/// @brief 外積 a × b を求める。
/// @param[in] a 左辺。
/// @param[in] b 右辺。
/// @return x・y・z に外積。4 番目の成分は意味を持たない。
inline math::simd::Vec CrossProduct(math::simd::Vec a, math::simd::Vec b)
{
    const auto left = _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2)));
    const auto right = _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 1, 0, 2)), _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1)));
    return _mm_sub_ps(left, right);
}

/// @brief 回転の 4 成分の長さを求める。
/// @param[in] rotation 長さを求める回転。
/// @return 4 成分のユークリッド長。二乗の和があふれると無限大。
inline float RotationLength(math::simd::Vec rotation)
{
    using math::simd::SplatLane;
    const auto squared = _mm_mul_ps(rotation, rotation);
    auto sum = _mm_add_ss(squared, SplatLane<1>(squared));
    sum = _mm_add_ss(sum, SplatLane<2>(squared));
    sum = _mm_add_ss(sum, SplatLane<3>(squared));
    return _mm_cvtss_f32(_mm_sqrt_ss(sum));
}

/// @brief 親のワールド姿勢に子のローカル姿勢を重ねる。
/// @param[in] parent 親のワールド姿勢。
/// @param[in] local 子のローカル姿勢。
/// @return 子のワールド姿勢と、正規化する前の回転の長さ。
inline ComposedPose ComposePose(const PoseLanes& parent, const PoseLanes& local)
{
    ComposedPose result;
    // 回転は、親の向きに子の向きを重ねてから長さを 1 に揃える。
    const auto rotation = MultiplyRotation(parent.rotation, local.rotation);
    result.rotationLength = RotationLength(rotation);
    result.world.rotation = _mm_mul_ps(rotation, _mm_set1_ps(1.0f / result.rotationLength));
    // 子の位置は親から見た距離。親の各軸の倍率を掛け、親の向きに回してから、親の位置を足す。
    const auto scaled = _mm_mul_ps(local.position, parent.scale);
    const auto twice = _mm_mul_ps(CrossProduct(parent.rotation, scaled), _mm_set1_ps(2.0f));
    const auto turned = _mm_add_ps(scaled, _mm_mul_ps(twice, math::simd::SplatLane<3>(parent.rotation)));
    result.world.position = _mm_add_ps(parent.position, _mm_add_ps(turned, CrossProduct(parent.rotation, twice)));
    result.world.scale = _mm_mul_ps(parent.scale, local.scale);
    return result;
}

/// @brief 位置と倍率の x・y・z がすべて有限かを返す。回転は長さで調べるので見ない。
/// @param[in] pose 調べる姿勢。
/// @return NaN も無限大も含まなければ true。
inline bool HasFinitePositionAndScale(const PoseLanes& pose)
{
    constexpr int XYZ = 0b111;
    const auto magnitude = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    const auto infinity = _mm_set1_ps(std::numeric_limits<float>::infinity());
    const auto position = _mm_cmplt_ps(_mm_and_ps(pose.position, magnitude), infinity);
    const auto scale = _mm_cmplt_ps(_mm_and_ps(pose.scale, magnitude), infinity);
    return (_mm_movemask_ps(_mm_and_ps(position, scale)) & XYZ) == XYZ;
}

/// @brief 長さで正規化できる回転かを返す。
/// @param[in] rotationLength 正規化する前の回転の長さ。
/// @return 有限で、ほぼ 0 でなければ true。成分に NaN か無限大があれば長さも有限にならない。
inline bool IsNormalizableLength(float rotationLength)
{
    return std::isfinite(rotationLength) && !math::NearlyZero(rotationLength);
}

/// @brief 2 つの姿勢の位置・回転・倍率がビット単位で同じかを返す。
/// @param[in] a 比べる姿勢。
/// @param[in] b 比べる姿勢。
/// @return すべて同じなら true。符号付きの 0 や NaN もビットで比べる。
inline bool SamePoseBits(const PoseLanes& a, const PoseLanes& b)
{
    constexpr int XYZ = 0b111;
    constexpr int XYZW = 0b1111;
    const auto equal = [](math::simd::Vec left, math::simd::Vec right) {
        return _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_castps_si128(left), _mm_castps_si128(right))));
    };
    return (equal(a.position, b.position) & equal(a.scale, b.scale) & XYZ) == XYZ && equal(a.rotation, b.rotation) == XYZW;
}

/// @brief 走査の少し先の姿勢をキャッシュへ読み込み始める。
/// @param[in] transform これから読む姿勢。
/// @note 個体は 1 個ずつ別々に確保されていて並びに規則がなく、CPU の自動の先読みが働かない。
/// @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html _mm_prefetch
inline void PrefetchPose(const Transform& transform)
{
    constexpr std::size_t CACHE_LINE = 64;
    const char* const bytes = static_cast<const char*>(static_cast<const void*>(&transform));
    _mm_prefetch(bytes, _MM_HINT_T0);
    _mm_prefetch(bytes + CACHE_LINE, _MM_HINT_T0);
}

/// @brief 何個先の姿勢を先に読み込み始めるか。4〜24 で測り、8 以上で差がなくなった。
inline constexpr std::size_t PREFETCH_DISTANCE = 8;

}
