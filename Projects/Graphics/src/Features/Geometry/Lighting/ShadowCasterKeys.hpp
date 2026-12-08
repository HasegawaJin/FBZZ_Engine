/// @file    ShadowCasterKeys.hpp
/// @brief   影の caster の並べ替えと変更検知に使う、GPU なしで検証できるキー計算。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 光源方向の深度キーと、静的な深度の再利用を判定する 64bit 署名の混ぜ方だけを持つ。
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <bit>
#include <cstdint>

namespace fbzz::renderer::shadow_detail {

/// @brief 署名の初期値 (FNV-1a 64bit の offset basis)。
/// @see https://datatracker.ietf.org/doc/html/draft-eastlake-fnv-17 The FNV Non-Cryptographic Hash Algorithm, Section 2 (FNV offset basis / FNV prime)。
inline constexpr uint64_t CONTENT_HASH_OFFSET = ::fbzz::util::FNV1A_64_OFFSET_BASIS;

/// @brief 署名へ 1 つの値を混ぜる。
/// @param[in,out] key 混ぜる先の署名。
/// @param[in] value 混ぜる値。
/// @note 値を XOR してから FNV prime を掛ける。混ぜる順序が違えば署名も変わる。
/// @see https://datatracker.ietf.org/doc/html/draft-eastlake-fnv-17 The FNV Non-Cryptographic Hash Algorithm, Section 2。
inline void AppendContentHash(uint64_t& key, uint64_t value)
{
    constexpr uint64_t CONTENT_HASH_PRIME = ::fbzz::util::FNV1A_64_PRIME;
    key = (key ^ value) * CONTENT_HASH_PRIME;
}

/// @brief 署名へ 4x4 行列の 16 要素を行優先で混ぜる。
/// @param[in,out] key 混ぜる先の署名。
/// @param[in] matrix 混ぜる行列。各要素はビット列として混ぜる。
inline void AppendMatrixContentHash(uint64_t& key, const math::Matrix4& matrix)
{
    for (const auto& row : matrix.m) {
        for (float value : row) {
            AppendContentHash(key, std::bit_cast<uint32_t>(value));
        }
    }
}

/// @brief ライト空間の深度キー。ライトビューの第 3 行 (ライト前方への射影) で中心を射影し、
/// @note 視線方向の距離を取り出す。
/// @note 全カスケードは同じ lightDir/up で LookAt するため view 第 3 行の xyz は同一で、
/// @note 違いは eye 由来の平行移動項 m[2][3] だけ。この項は全 caster に同じ定数として乗る
/// @note ため、光源に近い順の並びはカスケードに依存せず、ソートは 1 回で済む。
inline float ComputeLightDepthKey(const math::Matrix4& lightView, const math::Vector3& center)
{
    return lightView.m[2][0] * center.x
         + lightView.m[2][1] * center.y
         + lightView.m[2][2] * center.z
         + lightView.m[2][3];
}

} // namespace fbzz::renderer::shadow_detail
