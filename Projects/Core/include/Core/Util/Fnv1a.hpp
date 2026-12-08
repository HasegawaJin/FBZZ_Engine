/// @file    Fnv1a.hpp
/// @brief   FNV-1a 64 ビットハッシュの定数と 1 バイト・1 語の混ぜ込み。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <cstdint>

namespace fbzz::util {

/// @brief FNV-1a 64 ビットのオフセット基準値 (14695981039346656037)。
/// @see https://www.ietf.org/archive/id/draft-eastlake-fnv-25.html FNV Basics, section 6 (FNV-1a) / FNV Constants, section 7 (64 bit offset basis)
inline constexpr std::uint64_t FNV1A_64_OFFSET_BASIS = 14695981039346656037ull;

/// @brief FNV-1a 64 ビットの素数 (1099511628211 = 2^40 + 2^8 + 0xb3)。
/// @see https://www.ietf.org/archive/id/draft-eastlake-fnv-25.html FNV Constants, section 7 (64 bit FNV prime)
inline constexpr std::uint64_t FNV1A_64_PRIME = 1099511628211ull;

/// @brief 永続データと決定的な生成結果に使う、FNV-1a 風ハッシュの初期値 (1469598103934665603)。
/// @note 標準の FNV-1a オフセット基準値 (FNV1A_64_OFFSET_BASIS) ではない。標準値の末尾 1 桁 (7) が欠けた値が
/// @note 歴史的に使われてきた。この値を変えると保存済みの指紋 (ベイク・メタ・アセットの変更検知) と、
/// @note 乱数的に決まる配置などの生成結果が変わる。標準値へ直す場合は再ベイクと生成結果の再確認を伴うので、
/// @note 利用箇所を一括で判断してから FNV1A_64_OFFSET_BASIS へ置き換えること。素数は標準の FNV1A_64_PRIME のまま。
/// @see https://www.ietf.org/archive/id/draft-eastlake-fnv-25.html FNV Constants, section 7 (標準の 64 bit offset basis との差を明示するための参照)
inline constexpr std::uint64_t FBZZ_STABLE_HASH_BASIS = 1469598103934665603ull;

/// @brief 1 バイトを FNV-1a の累積値へ混ぜる。
/// @param[in] hash 現在の累積値。初期値は FNV1A_64_OFFSET_BASIS。
/// @param[in] byte 混ぜるバイト。
/// @return 更新後の累積値。
/// @see https://www.ietf.org/archive/id/draft-eastlake-fnv-25.html FNV Basics, section 6 (FNV-1a: XOR してから乗算)
[[nodiscard]] constexpr std::uint64_t Fnv1aMixByte(std::uint64_t hash, std::uint8_t byte) noexcept
{
    return (hash ^ byte) * FNV1A_64_PRIME;
}

} // namespace fbzz::util
