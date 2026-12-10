/// @file    SettingField.hpp
/// @brief   設定構造体のメンバーを 1 行ずつ並べる「項目一覧」の部品。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 設定 1 項目の情報 (保存名・範囲・どの保存先が持つか) を構造体の定義の直下に 1 行だけ書き、
/// 保存 (TOML)・アセットへのコピー・Inspector の表示をすべてこの一覧から動かすための部品。
/// 既定値は構造体のメンバー初期化子に書き、一覧には書かない。
/// 一覧の書き漏れと重複は IsCompleteSettingFieldList を static_assert に渡して防ぐ。
#pragma once
#include <Core/Util/AggregateMemberCount.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {

/// @brief 項目を保存・コピーする責任がどこにあるか。
enum class SettingOwner : uint8_t {
    Asset,   ///< RenderPipelineAsset (.fzdata) が保存し、アセットを適用するときにコピーする。
    Runtime, ///< 実行時だけの値 (診断表示など)。アセットは保存もコピーもしない。
    Volume,  ///< Volume (PostProcessProfile) が供給する値。アセットは保存もコピーもしない。
};

/// @brief 解像度やグリッド寸法の上限。符号付き int で表せる最大値で、保存形式の上限と Inspector の上限を揃える。
inline constexpr int MAX_SETTING_DIMENSION = std::numeric_limits<int>::max();

/// @brief 項目の編集範囲。Inspector の表示範囲として使い、ファイルの読み書きでは丸めない。
struct SettingBounds {
    double min = 0.0;      ///< 下限 (この値を含む)。
    double max = 0.0;      ///< 上限 (この値を含む)。
    bool enabled = false;  ///< false なら範囲の指定なし。min と max は読まない。
};

/// @brief 列挙値の保存名の並び。添字が列挙値の整数表現と一致する。
struct SettingLabels {
    const char* const* names = nullptr; ///< 保存名の配列。ファイルの綴りと同じ。
    std::size_t count = 0;              ///< names の要素数。
    /// @brief 保存名から列挙値の添字を引く関数。nullptr なら names との完全一致だけで引く。
    /// @note 旧来の綴り (別名) も受け付けたい列挙型のための任意の規則。第 2 引数は未知の名前のときに返す添字 (現在の値)。
    std::size_t (*parse)(std::string_view text, std::size_t fallback) = nullptr;
};

/// @brief 設定構造体 Owner のメンバー 1 つの情報。
/// @tparam Owner メンバーを持つ構造体。
/// @tparam Value メンバーの型。
/// @note 値を持たず、メンバーへのポインターだけを持つ。同じ一覧を読み込みにも書き込みにも使える。
template<typename Owner, typename Value>
struct SettingField {
    using OwnerType = Owner; ///< メンバーを持つ構造体の型。
    using ValueType = Value; ///< メンバーの型。

    const char* key = nullptr;                    ///< アセット (.fzdata) での保存名。メンバー名と同じ綴り。
    Value Owner::* member = nullptr;              ///< 項目を持つメンバー。
    SettingOwner owner = SettingOwner::Asset;     ///< 保存・コピーの責任。
    SettingBounds bounds{};                       ///< Inspector の編集範囲。
    const char* projectKey = nullptr;             ///< ProjectSettings.toml の [render] での保存名。nullptr ならそこへは保存しない。
    SettingLabels labels{};                       ///< 列挙型のメンバーの保存名。列挙型以外では空。

    /// @brief 編集範囲を付けた複製を返す。
    /// @param[in] low 下限 (含む)。
    /// @param[in] high 上限 (含む)。
    [[nodiscard]] constexpr SettingField Within(double low, double high) const
    {
        SettingField copy = *this;
        copy.bounds = SettingBounds{low, high, true};
        return copy;
    }

    /// @brief ProjectSettings.toml の [render] での保存名を付けた複製を返す。
    /// @param[in] name [render] 節のキー。旧来の綴りをそのまま渡す。
    [[nodiscard]] constexpr SettingField InProject(const char* name) const
    {
        SettingField copy = *this;
        copy.projectKey = name;
        return copy;
    }

    /// @brief 列挙値の保存名を付けた複製を返す。
    /// @param[in] names 保存名の配列。添字が列挙値の整数表現。
    /// @param[in] count names の要素数。
    [[nodiscard]] constexpr SettingField Named(const char* const* names, std::size_t count) const
    {
        SettingField copy = *this;
        copy.labels = SettingLabels{names, count, copy.labels.parse};
        return copy;
    }

    /// @brief 読み込み時の保存名の解釈 (別名の受け付けなど) を差し替えた複製を返す。
    /// @param[in] parse 保存名から列挙値の添字を返す関数。未知の名前は fallback をそのまま返す。
    /// @note 保存名の並び (Named) と合わせて使う。書き出しは Named の並びだけで決まる。
    [[nodiscard]] constexpr SettingField Parsed(std::size_t (*parse)(std::string_view, std::size_t)) const
    {
        SettingField copy = *this;
        copy.labels.parse = parse;
        return copy;
    }
};

/// @brief アセットが保存しコピーする項目を作る。
/// @param[in] key アセットでの保存名。
/// @param[in] member 項目を持つメンバー。
template<typename Owner, typename Value>
[[nodiscard]] constexpr SettingField<Owner, Value> AssetField(const char* key, Value Owner::* member)
{
    return SettingField<Owner, Value>{key, member, SettingOwner::Asset, {}, nullptr, {}};
}

/// @brief 実行時だけの項目 (アセットは保存もコピーもしない) を作る。
/// @param[in] key 保存名。ProjectSettings へ保存するときに InProject で別の綴りを付ける。
/// @param[in] member 項目を持つメンバー。
template<typename Owner, typename Value>
[[nodiscard]] constexpr SettingField<Owner, Value> RuntimeField(const char* key, Value Owner::* member)
{
    return SettingField<Owner, Value>{key, member, SettingOwner::Runtime, {}, nullptr, {}};
}

/// @brief Volume が供給する項目 (アセットは保存もコピーもしない) を作る。
/// @param[in] key 保存名。
/// @param[in] member 項目を持つメンバー。
template<typename Owner, typename Value>
[[nodiscard]] constexpr SettingField<Owner, Value> VolumeField(const char* key, Value Owner::* member)
{
    return SettingField<Owner, Value>{key, member, SettingOwner::Volume, {}, nullptr, {}};
}

/// @brief 設定構造体 Settings の項目一覧。項目一覧を持つ構造体が、一覧の定義の直下で特殊化する。
/// @note 特殊化しない構造体は空の一覧 (保存する項目なし) になる。RenderSettings の節ごとに一覧を回す処理 (コピー・Reflect) が、この表から節の型で一覧を引く。
/// @warning 特殊化は、その構造体を引数にした SETTING_FIELDS_OF / HAS_SETTING_FIELDS を最初に使うより前に書くこと。
template<typename Settings>
inline constexpr auto SETTING_FIELDS_OF = std::tuple<>{};

/// @brief Settings が項目一覧を持つか。
template<typename Settings>
inline constexpr bool HAS_SETTING_FIELDS = std::tuple_size_v<std::remove_cvref_t<decltype(SETTING_FIELDS_OF<Settings>)>> != 0;

/// @brief 一覧の全項目を順に訪問する。
/// @param[in] fields SettingField を並べた std::tuple。一覧の並びがそのまま呼び出し順になる。
/// @param[in] visit 項目ごとに呼ぶ関数。引数は const SettingField<...>&。
template<typename Fields, typename Visitor>
constexpr void ForEachSettingField(const Fields& fields, Visitor&& visit)
{
    std::apply([&visit](const auto&... field) { (visit(field), ...); }, fields);
}

namespace detail {

/// @brief メンバー 1 つをコピーする。C 配列 (float color[3] など) は代入できないので要素ごとに写す。
/// @param[in] source コピー元。
/// @param[out] target コピー先。
template<typename Value>
constexpr void CopyMember(const Value& source, Value& target)
{
    if constexpr (std::is_array_v<Value>) {
        for (std::size_t i = 0; i < std::extent_v<Value>; ++i) {
            CopyMember(source[i], target[i]);
        }
    } else {
        target = source;
    }
}

} // namespace detail

/// @brief owner が一致する項目のメンバーだけを source から target へコピーする。
/// @param[in] source コピー元。
/// @param[out] target コピー先。owner が一致しない項目は変更しない。
/// @param[in] fields Owner の項目一覧。
/// @param[in] owner コピーする項目の持ち主。
template<typename Owner, typename Fields>
void CopySettingFields(const Owner& source, Owner& target, const Fields& fields, SettingOwner owner)
{
    ForEachSettingField(fields, [&](const auto& field) {
        if (field.owner != owner) {
            return;
        }
        detail::CopyMember(source.*(field.member), target.*(field.member));
    });
}

/// @brief owner が一致する列挙型の項目が、すべて保存名の数の範囲内か調べる。
/// @param[in] object 項目を持つ設定構造体。
/// @param[in] fields object の型の項目一覧。
/// @param[in] owner 調べる項目の持ち主。
/// @return 保存名 (labels) を持つ列挙型の項目の値がすべて labels.count 未満なら true。
/// @note 列挙値の範囲検査を一覧の保存名から導くための関数。列挙子を足したときは保存名を足せば範囲が広がり、検査の書き換えは要らない。
template<typename Owner, typename Fields>
[[nodiscard]] bool AreEnumFieldsInRange(const Owner& object, const Fields& fields, SettingOwner owner)
{
    bool inRange = true;
    ForEachSettingField(fields, [&](const auto& field) {
        using Value = typename std::remove_cvref_t<decltype(field)>::ValueType;
        if constexpr (std::is_enum_v<Value>) {
            const bool outOfRange = static_cast<std::size_t>(object.*(field.member)) >= field.labels.count;
            if (field.owner == owner && field.labels.names != nullptr && outOfRange) {
                inRange = false;
            }
        }
    });
    return inRange;
}

namespace detail {

/// @brief 2 つの項目が同じメンバーを指しているか。型が違えば別のメンバー。
template<typename FieldA, typename FieldB>
constexpr bool PointsAtSameMember(const FieldA& a, const FieldB& b)
{
    if constexpr (std::is_same_v<FieldA, FieldB>) {
        return a.member == b.member;
    } else {
        return false;
    }
}

/// @brief 一覧の Index 番目より後ろに、同じメンバーを指す項目があるか。
template<std::size_t Index, typename Fields>
constexpr bool MemberRepeatedAfter(const Fields& fields)
{
    constexpr std::size_t REST = std::tuple_size_v<Fields> - Index - 1;
    return [&]<std::size_t... Offset>(std::index_sequence<Offset...>) {
        return (false || ... || PointsAtSameMember(std::get<Index>(fields), std::get<Index + 1 + Offset>(fields)));
    }(std::make_index_sequence<REST>{});
}

/// @brief 一覧のどこかで同じメンバーが 2 回書かれているか。
template<typename Fields>
constexpr bool HasRepeatedMember(const Fields& fields)
{
    return [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        return (false || ... || MemberRepeatedAfter<Index>(fields));
    }(std::make_index_sequence<std::tuple_size_v<Fields>>{});
}

/// @brief 一覧の全項目が Settings のメンバーを指しているか。
template<typename Settings, typename Fields>
constexpr bool AllFieldsBelongTo()
{
    return []<std::size_t... Index>(std::index_sequence<Index...>) {
        return (true && ... && std::is_same_v<Settings, typename std::tuple_element_t<Index, Fields>::OwnerType>);
    }(std::make_index_sequence<std::tuple_size_v<Fields>>{});
}

} // namespace detail

/// @brief 一覧が Settings の全メンバーを 1 つずつ過不足なく並べているか。
/// @tparam Settings 項目を持つ集成体 (aggregate)。基底クラスやコンストラクターを持たない構造体。
/// @param[in] fields Settings の項目一覧。
/// @return 項目数がメンバー数と等しく、同じメンバーの重複がなく、すべて Settings のメンバーなら true。
/// @note メンバーを足して一覧へ書き忘れると項目数が合わずコンパイルエラーになる。重複の検査は、書き忘れと重複で項目数が偶然合う場合を見逃さないための検査。
/// @note メンバー数を数える仕組みの制約は Core/Util/AggregateMemberCount.hpp を参照。
template<typename Settings, typename Fields>
[[nodiscard]] constexpr bool IsCompleteSettingFieldList(const Fields& fields)
{
    return std::tuple_size_v<Fields> == util::AggregateMemberCount<Settings>
        && detail::AllFieldsBelongTo<Settings, Fields>()
        && !detail::HasRepeatedMember(fields);
}

} // namespace fbzz::renderer
