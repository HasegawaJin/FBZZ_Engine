/// @file    EnumTable.hpp
/// @brief   enum の「値・保存名・表示名」を 1 か所で定義する名前表。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note enum→文字列と文字列→enum を別々に手書きすると、列挙子の追加時に片方だけ直し忘れて
/// @note       保存と読み込みが食い違う。値と名前の対応を constexpr 配列 1 つに集約し、
/// @note       ToString / FromString / UI の選択肢の列挙をすべてそこから引く。
/// @note 外部ライブラリ (magic_enum など) は使わず、列挙子の名前は手で書く。
///       保存名はファイル形式の一部なので、識別子の改名で保存形式が変わらないようにするため。
#pragma once
#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

namespace fbzz::util {

/// @brief 保存名の比較で大文字小文字を区別するか。
enum class EnumNameCase {
    Sensitive,   ///< 完全一致のみ受け付ける。
    Insensitive, ///< ASCII の大文字小文字を無視して受け付ける。
};

/// @brief 名前表の 1 行。
/// @tparam E 対象の enum 型。
template <typename E>
struct EnumEntry {
    E value{};                       ///< 列挙子。
    std::string_view saveName{};     ///< ファイルや通信に書く文字列。形式の一部なので変えない。
    std::string_view displayName{};  ///< UI に出す文字列。空なら保存名を使う。
    bool hiddenInUi = false;         ///< true なら UI の選択肢に出さない (保存と読み込みはできる)。
};

/// @brief 読み込み時だけ受け付ける別名 (旧名など)。書き出しには使わない。
/// @tparam E 対象の enum 型。
template <typename E>
struct EnumAlias {
    std::string_view name{};  ///< 受け付ける別名。
    E value{};                ///< 別名が指す列挙子。
};

namespace detail {

/// @brief 名前表の定義ミスを constexpr 評価中のコンパイルエラーにするための関数。
/// @note constexpr ではないので、定数評価の経路で呼ばれると初期化が定数式にならず失敗する。
inline void EnumTableDefinitionError() {}

/// @brief ASCII の大文字を小文字にする。
/// @param[in] c 変換する文字。
/// @return 変換後の文字。ASCII の英大文字以外は変わらない。
[[nodiscard]] constexpr char ToLowerAscii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// @brief 2 つの名前が等しいかを返す。
/// @param[in] a 比較する名前。
/// @param[in] b 比較する名前。
/// @param[in] mode 大文字小文字の扱い。
/// @return 等しければ true。
[[nodiscard]] constexpr bool NameEquals(std::string_view a, std::string_view b, EnumNameCase mode)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (mode == EnumNameCase::Insensitive) {
            if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) {
                return false;
            }
        } else if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

} // namespace detail

/// @brief traits 表 (添字が列挙値) から名前表の行を作る。種別の一覧を traits 表だけに書くための部品。
/// @tparam E 対象の enum 型。添字を列挙値として static_cast する。
/// @tparam Traits `serializedName` と `displayName` (どちらも const char*) を持つ行の型。
/// @param[in] traits 添字が列挙値の traits 表。displayName が空なら保存名を表示に使う。
/// @return 名前表の行の配列。
template <typename E, typename Traits, std::size_t N>
[[nodiscard]] constexpr std::array<EnumEntry<E>, N> EntriesFromTraits(const Traits (&traits)[N])
{
    std::array<EnumEntry<E>, N> entries{};
    for (std::size_t i = 0; i < N; ++i) {
        entries[i].value = static_cast<E>(i);
        entries[i].saveName = traits[i].serializedName;
        entries[i].displayName = traits[i].displayName;
    }
    return entries;
}

/// @brief 保存名を C 文字列の配列として持つ入れ物。リフレクタの Enum が受ける C 配列参照へ `.names` で渡す。
template <std::size_t N>
struct EnumNameList {
    const char* names[N]; ///< 添字が列挙値の保存名。
};

/// @brief traits 表 (添字が列挙値) から保存名の配列を作る。
/// @tparam Traits `serializedName` (const char*) を持つ行の型。
/// @param[in] traits 添字が列挙値の traits 表。
/// @return 保存名の配列。
template <typename Traits, std::size_t N>
[[nodiscard]] constexpr EnumNameList<N> SerializedNameList(const Traits (&traits)[N])
{
    EnumNameList<N> list{};
    for (std::size_t i = 0; i < N; ++i) {
        list.names[i] = traits[i].serializedName;
    }
    return list;
}

/// @brief enum の名前表。値・保存名・表示名・読み込み専用の別名を 1 か所に持つ。
/// @tparam E 対象の enum 型。
/// @tparam N 行数。
/// @tparam M 別名の数。
/// @note 使い方は `inline constexpr EnumTable<Foo, 2> FOO_TABLE{{{ {Foo::A, "a"}, {Foo::B, "b", "Bee"} }}};`。
///       enum の定義の近くに置き、各所の手書き表をこの表の引き直しに置き換える。
template <typename E, std::size_t N, std::size_t M = 0>
class EnumTable {
public:
    /// @brief 名前表を作る。
    /// @param[in] entries 行の配列。保存名は空にできない。
    /// @param[in] nameCase 読み込み時の大文字小文字の扱い。別名にも同じ扱いを使う。
    /// @param[in] aliases 読み込み時だけ受け付ける別名の配列。
    constexpr EnumTable(const std::array<EnumEntry<E>, N>& entries,
                        EnumNameCase nameCase = EnumNameCase::Sensitive,
                        const std::array<EnumAlias<E>, M>& aliases = {})
        : m_entries(entries)
        , m_aliases(aliases)
        , m_nameCase(nameCase)
    {
        for (std::size_t i = 0; i < N; ++i) {
            if (m_entries[i].saveName.empty()) {
                detail::EnumTableDefinitionError();
            }
        }
    }

    /// @brief 行数を返す。
    /// @return 行数。
    [[nodiscard]] static constexpr std::size_t Size() { return N; }

    /// @brief UI の選択肢に出す行数を返す。
    /// @return hiddenInUi でない行の数。
    [[nodiscard]] constexpr std::size_t UiCount() const
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < N; ++i) {
            if (!m_entries[i].hiddenInUi) {
                ++count;
            }
        }
        return count;
    }

    /// @brief 全行を返す。
    /// @return 行の配列。
    [[nodiscard]] constexpr const std::array<EnumEntry<E>, N>& Entries() const { return m_entries; }

    /// @brief 列挙子に対応する保存名を返す。
    /// @param[in] value 列挙子。
    /// @return 保存名。表にない値なら std::nullopt。
    [[nodiscard]] constexpr std::optional<std::string_view> TryToString(E value) const
    {
        for (std::size_t i = 0; i < N; ++i) {
            if (m_entries[i].value == value) {
                return m_entries[i].saveName;
            }
        }
        return std::nullopt;
    }

    /// @brief 列挙子に対応する保存名を返す。
    /// @param[in] value 列挙子。
    /// @param[in] fallback 表にない値のときに返す文字列。
    /// @return 保存名。表にない値なら fallback。
    [[nodiscard]] constexpr std::string_view ToString(E value, std::string_view fallback) const
    {
        const std::optional<std::string_view> name = TryToString(value);
        if (name.has_value()) {
            return *name;
        }
        return fallback;
    }

    /// @brief 列挙子に対応する表示名を返す。
    /// @param[in] value 列挙子。
    /// @return 表示名 (空なら保存名)。表にない値なら std::nullopt。
    [[nodiscard]] constexpr std::optional<std::string_view> TryToDisplayName(E value) const
    {
        for (std::size_t i = 0; i < N; ++i) {
            if (m_entries[i].value == value) {
                return DisplayNameOf(m_entries[i]);
            }
        }
        return std::nullopt;
    }

    /// @brief 列挙子に対応する表示名を返す。
    /// @param[in] value 列挙子。
    /// @param[in] fallback 表にない値のときに返す文字列。
    /// @return 表示名 (空なら保存名)。表にない値なら fallback。
    [[nodiscard]] constexpr std::string_view ToDisplayName(E value, std::string_view fallback) const
    {
        const std::optional<std::string_view> name = TryToDisplayName(value);
        if (name.has_value()) {
            return *name;
        }
        return fallback;
    }

    /// @brief 保存名 (または読み込み専用の別名) から列挙子を引く。
    /// @param[in] name 読み込んだ文字列。
    /// @return 見つかった列挙子。無ければ std::nullopt。
    [[nodiscard]] constexpr std::optional<E> FromString(std::string_view name) const
    {
        for (std::size_t i = 0; i < N; ++i) {
            if (detail::NameEquals(m_entries[i].saveName, name, m_nameCase)) {
                return m_entries[i].value;
            }
        }
        for (std::size_t i = 0; i < M; ++i) {
            if (detail::NameEquals(m_aliases[i].name, name, m_nameCase)) {
                return m_aliases[i].value;
            }
        }
        return std::nullopt;
    }

    /// @brief 列挙子に対応する保存名を C 文字列で返す。
    /// @param[in] value 列挙子。
    /// @param[in] fallback 表にない値のときに返す文字列。
    /// @return 保存名の先頭。表にない値なら fallback。
    /// @note 名前は文字列リテラルから作る前提なので、先頭から NUL 終端されている。
    [[nodiscard]] constexpr const char* ToCString(E value, const char* fallback) const
    {
        const std::optional<std::string_view> name = TryToString(value);
        if (name.has_value()) {
            return name->data();
        }
        return fallback;
    }

    /// @brief 列挙子に対応する表示名を C 文字列で返す (ImGui など C 文字列を取る API 向け)。
    /// @param[in] value 列挙子。
    /// @param[in] fallback 表にない値のときに返す文字列。
    /// @return 表示名 (空なら保存名) の先頭。表にない値なら fallback。
    /// @note 名前は文字列リテラルから作る前提なので、先頭から NUL 終端されている。
    [[nodiscard]] constexpr const char* ToDisplayCString(E value, const char* fallback) const
    {
        const std::optional<std::string_view> name = TryToDisplayName(value);
        if (name.has_value()) {
            return name->data();
        }
        return fallback;
    }

    /// @brief 保存名から列挙子を引き、見つからなければ既定値を返す。
    /// @param[in] name 読み込んだ文字列。
    /// @param[in] fallback 見つからないときに返す列挙子。
    /// @return 見つかった列挙子。無ければ fallback。
    [[nodiscard]] constexpr E FromStringOr(std::string_view name, E fallback) const
    {
        const std::optional<E> value = FromString(name);
        if (value.has_value()) {
            return *value;
        }
        return fallback;
    }

    /// @brief UI の選択肢を表の順に列挙する。
    /// @tparam F `void(E value, std::string_view displayName)` の呼び出し可能オブジェクト。
    /// @param[in] callback 選択肢ごとに呼ぶ関数。hiddenInUi の行は呼ばない。
    template <typename F>
    constexpr void ForEachUiEntry(F&& callback) const
    {
        for (std::size_t i = 0; i < N; ++i) {
            if (!m_entries[i].hiddenInUi) {
                callback(m_entries[i].value, DisplayNameOf(m_entries[i]));
            }
        }
    }

private:
    /// @brief 行の表示名を返す。
    /// @param[in] entry 対象の行。
    /// @return 表示名。空なら保存名。
    [[nodiscard]] static constexpr std::string_view DisplayNameOf(const EnumEntry<E>& entry)
    {
        if (entry.displayName.empty()) {
            return entry.saveName;
        }
        return entry.displayName;
    }

    std::array<EnumEntry<E>, N> m_entries;   ///< 全行。
    std::array<EnumAlias<E>, M> m_aliases;   ///< 読み込み専用の別名。
    EnumNameCase m_nameCase;                 ///< 読み込み時の大文字小文字の扱い。
};

} // namespace fbzz::util
