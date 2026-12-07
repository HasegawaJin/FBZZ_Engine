/// @file    ReflectorFields.hpp
/// @brief   IReflector の値型フィールドを、型変換を挟んで読み書きする補助関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 設定ファイルの Reflect() が、整数型の違う値や文字列で保存する列挙値を 1 行で宣言できるようにする。読み込み側と書き込み側で同じキーを 2 回書かないための部品。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <cstddef>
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
