/// @file    WaterSignatureHash.hpp
/// @brief   水面の入力署名 (スプライン・除外・ゾーン) に共通の FNV-1a 混ぜ込み関数。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#pragma once
#include <Core/Util/Fnv1a.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <bit>
#include <cstdint>

namespace fbzz::scene::water_signature {

/// @brief 32 ビット値を下位バイトから 4 回混ぜる。保存済みの署名と一致させるためバイト順を変えない。
/// @param[in] hash 現在の累積値。
/// @param[in] value 混ぜる値。
/// @return 更新後の累積値。
[[nodiscard]] inline std::uint64_t HashU32(std::uint64_t hash, std::uint32_t value)
{
    for (unsigned shift = 0; shift < 32; shift += 8) {
        hash = ::fbzz::util::Fnv1aMixByte(hash, static_cast<std::uint8_t>(value >> shift));
    }
    return hash;
}

/// @brief 64 ビット値を下位 32 ビット、上位 32 ビットの順に混ぜる。
[[nodiscard]] inline std::uint64_t HashU64(std::uint64_t hash, std::uint64_t value)
{
    hash = HashU32(hash, static_cast<std::uint32_t>(value));
    return HashU32(hash, static_cast<std::uint32_t>(value >> 32));
}

/// @brief 単精度浮動小数をビットパターンのまま混ぜる。
[[nodiscard]] inline std::uint64_t HashFloat(std::uint64_t hash, float value)
{
    return HashU32(hash, std::bit_cast<std::uint32_t>(value));
}

/// @brief 3 次元ベクトルを x, y, z の順に混ぜる。
[[nodiscard]] inline std::uint64_t HashVector(std::uint64_t hash, const math::Vector3& value)
{
    hash = HashFloat(hash, value.x);
    hash = HashFloat(hash, value.y);
    return HashFloat(hash, value.z);
}

} // namespace fbzz::scene::water_signature
