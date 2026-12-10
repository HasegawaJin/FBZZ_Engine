/// @file    AggregateMemberCount.hpp
/// @brief   集成体 (aggregate) の直下のデータメンバーの数をコンパイル時に数える。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 設定構造体のメンバー一覧が、メンバーを足したときに書き漏れていないことを static_assert で確かめる部品。
/// @note 数える対象は直下のメンバーだけで、入れ子の構造体の中身や配列の要素は数えない。
/// @see https://en.cppreference.com/w/cpp/language/aggregate_initialization Aggregate initialization
/// @see https://github.com/boostorg/pfr/blob/develop/include/boost/pfr/detail/fields_count.hpp Boost.PFR fields_count (同じ数え方)
#pragma once
#include <cstddef>
#include <type_traits>
#include <utility>

namespace fbzz::util {
namespace detail {

/// @brief どのメンバーの型へも参照として変換できる、中身のない初期化子。
/// @note 宣言だけで定義しない。式の型検査にだけ使い、実行はしない。
struct AnyMember {
    template<typename T>
    operator T&() const noexcept;
};

/// @brief T を、Index の個数だけ `{AnyMember}` を並べた波括弧初期化で作れるか。
/// @tparam T 集成体。
/// @tparam Index 0 から連番の添字。個数が並べる初期化子の数になる。
/// @note 初期化子を `{}` で包むのは、配列メンバー (`float color[3]`) を 1 つのメンバーとして数えるため。
/// @note       包まないと波括弧の省略 (brace elision) が働き、配列の要素 1 つずつが別のメンバーとして数えられてしまう。
template<typename T, std::size_t... Index>
constexpr bool CanInitializeWith(std::index_sequence<Index...>)
{
    // メンバー数より多く並べると波括弧初期化がエラーになり、requires 式が false になる。
    return requires { T{{(static_cast<void>(Index), AnyMember{})}...}; };
}

/// @brief 初期化子を 1 個ずつ増やし、初めて作れなくなった個数の手前をメンバー数として返す。
/// @tparam T 集成体。
/// @tparam Count すでに作れると分かっている初期化子の数。次はこの数 + 1 個で試す。
template<typename T, std::size_t Count = 0>
constexpr std::size_t CountMembers()
{
    static_assert(Count < 256, "AggregateMemberCount: メンバーが多すぎるか、集成体ではない型が渡された。");
    if constexpr (CanInitializeWith<T>(std::make_index_sequence<Count + 1>{})) {
        return CountMembers<T, Count + 1>();
    } else {
        return Count;
    }
}

} // namespace detail

/// @brief 集成体かどうかを確かめてからメンバー数を数える。
/// @tparam T 数える型。
template<typename T>
constexpr std::size_t CountAggregateMembers()
{
    static_assert(std::is_aggregate_v<T>, "AggregateMemberCount: 集成体 (aggregate) だけを数えられる。");
    return detail::CountMembers<T>();
}

/// @brief 集成体 T の直下のデータメンバーの数。
/// @tparam T 基底クラス・仮想関数・ユーザー宣言のコンストラクターを持たない構造体。
/// @note 既定メンバー初期化子を持つ構造体も数えられる。ビットフィールドと無名の共用体は対象外。
template<typename T>
inline constexpr std::size_t AggregateMemberCount = CountAggregateMembers<T>();

} // namespace fbzz::util
