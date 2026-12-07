/// @file    ReflectorFields.hpp
/// @brief   IReflector の値型フィールドを、型変換を挟んで読み書きする補助関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 設定ファイルの Reflect() が、整数型の違う値や文字列で保存する列挙値を 1 行で宣言できるようにする。読み込み側と書き込み側で同じキーを 2 回書かないための部品。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::util {

/// @brief int 以外の整数型・数値で保存する列挙値を int のフィールドとして読み書きする。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in]     name      永続キー。
/// @param[in,out] value     読み込みでは上書きされ、書き込みでは変更されない。
/// @note 欠損キーは value を変えない。int の範囲外の値は IReflector 側の規則に従う。
template<typename T>
void IntegralField(scene::IReflector& reflector, const char* name, T& value)
{
    int stored = static_cast<int>(value);
    reflector.Field(name, stored);
    value = static_cast<T>(stored);
}

/// @brief 列挙値を名前の文字列で読み書きする。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in]     name      永続キー。
/// @param[in,out] value     列挙値。
/// @param[in]     toText    列挙値から保存名を返す関数 (const char* か std::string を返す)。
/// @param[in]     fromText  保存名から列挙値を返す関数。未知の名前の扱いは呼び出し側が決める。
/// @note 欠損キーや文字列でない値は、現在の値の保存名がそのまま残るため値は変わらない。書き込み後に fromText(toText(value)) が元の値へ戻ることを呼び出し側が保証すること。
template<typename E, typename ToText, typename FromText>
void NamedEnumField(scene::IReflector& reflector, const char* name, E& value,
                    ToText&& toText, FromText&& fromText)
{
    std::string stored = std::string(toText(value));
    reflector.Field(name, stored);
    value = fromText(std::string_view(stored));
}

/// @brief 列挙値を名前の文字列で読み書きし、未知の名前を読み込みエラーとして報告する。NamedEnumField の厳格版。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in]     name      永続キー。
/// @param[in,out] value     列挙値。未知の名前のときは変わらない。
/// @param[in]     toText    列挙値から保存名を返す関数 (const char* か std::string を返す)。
/// @param[in]     fromText  保存名から列挙値を返す関数 `std::optional<E>(std::string_view)`。未知の名前は std::nullopt を返す。
/// @note 未知の名前は reflector.ReportInvalidValue で報告する。TomlReadReflector は SetRecordTypeMismatches(true) の間だけ TypeMismatches() へ記録するため、読み込みを失敗にするかは呼び出し側が決める。欠損キーと文字列でない値は現在の値の保存名が残るので値は変わらない。
template<typename E, typename ToText, typename FromText>
void StrictEnumField(scene::IReflector& reflector, const char* name, E& value,
                     ToText&& toText, FromText&& fromText)
{
    std::string stored = std::string(toText(value));
    reflector.Field(name, stored);
    const std::optional<E> parsed = fromText(std::string_view(stored));
    if (parsed) {
        value = *parsed;
        return;
    }
    reflector.ReportInvalidValue(name, stored);
}

/// @brief 0 から連番の列挙値を、ラベルの並びを名前にして読み書きする。ファイルでは名前の文字列、Inspector ではコンボで扱う。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in]     name      永続キー。
/// @param[in,out] value     列挙値。ラベルの添字がそのまま列挙値の整数表現であること。
/// @param[in]     labels    列挙値の順に並べたラベル。ファイルの保存名と同じ綴り。
/// @note ファイルのリフレクタ (IsFileSerializer) は StrictEnumField と同じ扱いで、未知の名前は報告して値を変えない。範囲外の列挙値を書き出すときは空文字列になる。それ以外のリフレクタは従来どおり Enum (コンボ) を使う。
template<typename E>
void LabeledEnumField(scene::IReflector& reflector, const char* name, E& value,
                      std::span<const char* const> labels)
{
    if (!reflector.IsFileSerializer()) {
        int index = static_cast<int>(value);
        reflector.Enum(name, index, labels);
        value = static_cast<E>(index);
        return;
    }
    StrictEnumField(reflector, name, value,
        [labels](E current) {
            const auto index = static_cast<std::size_t>(current);
            return index < labels.size() ? labels[index] : "";
        },
        [labels](std::string_view text) -> std::optional<E> {
            for (std::size_t i = 0; i < labels.size(); ++i) {
                if (text == labels[i]) {
                    return static_cast<E>(i);
                }
            }
            return std::nullopt;
        });
}

/// @brief 符号なし整数を、ファイルでは 0 以上の整数、Inspector では範囲つきスライダーで読み書きする。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in]     name      永続キー。
/// @param[in,out] value     値。
/// @param[in]     low       Inspector で編集できる下限。
/// @param[in]     high      Inspector で編集できる上限。
/// @note ファイルの読み書きは範囲を丸めず UInt32Field に任せる (負の値は型違いとして記録される)。範囲の検査は呼び出し側が読み込みの後に行う。
inline void BoundedUnsignedField(scene::IReflector& reflector, const char* name, std::uint32_t& value, int low, int high)
{
    if (reflector.IsFileSerializer()) {
        reflector.UInt32Field(name, value);
        return;
    }
    int editable = static_cast<int>(value);
    reflector.IntRange(name, editable, low, high);
    if (editable >= low && editable <= high) {
        value = static_cast<std::uint32_t>(editable);
    }
}

/// @brief BeginObject / EndObject を対にする。早期 return でも EndObject が抜けない。
class ObjectScope {
public:
    ObjectScope(scene::IReflector& reflector, const char* name)
        : m_reflector(reflector)
    {
        m_reflector.BeginObject(name);
    }
    ~ObjectScope() { m_reflector.EndObject(); }
    ObjectScope(const ObjectScope&) = delete;
    ObjectScope& operator=(const ObjectScope&) = delete;

private:
    scene::IReflector& m_reflector; ///< スコープを開いたリフレクタ。
};

/// @brief 構造体の配列を、要素ごとの宣言関数で読み書きする。
/// @param[in]     reflector      読み書きに使うリフレクタ。
/// @param[in]     name           配列の永続キー。
/// @param[in,out] list           要素の配列。読み込みではファイルの要素数へ伸縮する (キーが無ければ空になる)。
/// @param[in]     reflectElement 1 要素を宣言する関数 `void(IReflector&, T&)`。
/// @note 読み込みで伸ばした分は T の既定値から始まり、先頭の既存要素は現在の値から始まる。
template<typename T, typename ReflectElement>
void ObjectListField(scene::IReflector& reflector, const char* name, std::vector<T>& list,
                     ReflectElement&& reflectElement)
{
    const std::size_t count = reflector.BeginObjectList(name, list.size());
    list.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        reflector.BeginObjectElement(i);
        reflectElement(reflector, list[i]);
        reflector.EndObjectElement();
    }
    (void)reflector.EndObjectList();
}

} // namespace fbzz::util
