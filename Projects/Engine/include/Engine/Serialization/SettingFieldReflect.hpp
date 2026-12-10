/// @file    SettingFieldReflect.hpp
/// @brief   設定構造体の項目一覧 (SettingField の tuple) から IReflector への宣言を行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 項目ごとの Field / IntRange / FloatRange / 列挙の呼び分けをここ 1 か所に集める。保存形式ごとの違い (キーの綴り・範囲の扱い・列挙の厳しさ) は SettingFormat で切り替える。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace fbzz::util {

/// @brief 項目一覧をどの保存先の形式で読み書きするか。
enum class SettingFormat : std::uint8_t {
    /// アセット (.fzdata)。キーは SettingField::key、対象は owner が Asset の項目。範囲は Inspector に渡し、列挙は未知の名前を読み込みエラーとして報告する。
    Asset,
    /// ProjectSettings.toml の `[render]`。キーは SettingField::projectKey、対象は projectKey が付いた項目 (owner は問わない)。範囲は渡さず、列挙は未知の名前を先頭の値へ倒す。
    Project,
};

namespace setting_field_detail {

/// @brief static_assert を型に依存させるための常に false の値。
template<typename T>
inline constexpr bool ALWAYS_FALSE = false;

/// @brief 列挙値を保存名の並びから文字列にする。範囲外の値は先頭の名前にする。
/// @param[in] labels 保存名の並び。
/// @param[in] value 列挙値。
/// @return 保存名。
template<typename E>
[[nodiscard]] std::string_view LabelOf(const renderer::SettingLabels& labels, E value)
{
    const auto index = static_cast<std::size_t>(value);
    return labels.names[index < labels.count ? index : 0];
}

/// @brief 保存名から列挙値を引く。未知の名前なら先頭の値 (0) にする。
/// @param[in] labels 保存名の並び。
/// @param[in] text 保存名。
/// @return 一致した添字の列挙値。無ければ添字 0 の列挙値。
template<typename E>
[[nodiscard]] E EnumOrFirst(const renderer::SettingLabels& labels, std::string_view text)
{
    for (std::size_t i = 0; i < labels.count; ++i) {
        if (text == labels.names[i]) {
            return static_cast<E>(i);
        }
    }
    return static_cast<E>(0);
}

/// @brief 保存名から列挙値を引く。labels.parse があればその規則 (別名の受け付けなど)、なければ完全一致で、未知の名前は parse なら現在の値、なければ先頭の値にする。
/// @param[in] labels 保存名の並びと読み込み規則。
/// @param[in] text 保存名。
/// @param[in] current 現在の値。parse へ未知の名前の戻り値として渡す。
/// @return 引いた列挙値。
template<typename E>
[[nodiscard]] E EnumFromLabels(const renderer::SettingLabels& labels, std::string_view text, E current)
{
    if (labels.parse) {
        return static_cast<E>(labels.parse(text, static_cast<std::size_t>(current)));
    }
    return EnumOrFirst<E>(labels, text);
}

/// @brief Value が std::vector か。リスト型の項目は要素の追加・削除を伴い保存先ごとに形が違うので、一覧からは宣言せず呼び出し側が手で宣言する。
template<typename Value>
inline constexpr bool IS_LIST_VALUE = false;

template<typename Element, typename Allocator>
inline constexpr bool IS_LIST_VALUE<std::vector<Element, Allocator>> = true;

/// @brief 2 要素の float 配列を Vector2 経由で読み書きする。
/// @param[in] reflector 読み書きに使うリフレクタ。
/// @param[in] key 保存キー。
/// @param[in,out] values 値。読み込みでは上書きされる。
inline void ReflectFloatArray(scene::IReflector& reflector, const char* key, float (&values)[2])
{
    math::Vector2 vector{values[0], values[1]};
    reflector.Field(key, vector);
    values[0] = vector.x;
    values[1] = vector.y;
}

/// @brief 3 要素の float 配列 (色など) を Vector3 経由で読み書きする。
/// @param[in] reflector 読み書きに使うリフレクタ。
/// @param[in] key 保存キー。
/// @param[in,out] values 値。読み込みでは上書きされる。
inline void ReflectFloatArray(scene::IReflector& reflector, const char* key, float (&values)[3])
{
    math::Vector3 vector{values[0], values[1], values[2]};
    reflector.Field(key, vector);
    values[0] = vector.x;
    values[1] = vector.y;
    values[2] = vector.z;
}

/// @brief 4 要素の float 配列 (RGBA など) を Vector4 経由で読み書きする。
/// @param[in] reflector 読み書きに使うリフレクタ。
/// @param[in] key 保存キー。
/// @param[in,out] values 値。読み込みでは上書きされる。
inline void ReflectFloatArray(scene::IReflector& reflector, const char* key, float (&values)[4])
{
    math::Vector4 vector{values[0], values[1], values[2], values[3]};
    reflector.Field(key, vector);
    values[0] = vector.x;
    values[1] = vector.y;
    values[2] = vector.z;
    values[3] = vector.w;
}

/// @brief 項目 1 つを、型に合った IReflector の呼び出しで宣言する。
/// @param[in] reflector 読み書きに使うリフレクタ。
/// @param[in,out] object 項目を持つ設定構造体。
/// @param[in] field 項目の情報。
/// @param[in] format 保存先の形式。
template<typename Owner, typename Value>
void ReflectOne(scene::IReflector& reflector, Owner& object, const renderer::SettingField<Owner, Value>& field,
                SettingFormat format)
{
    const bool asset = format == SettingFormat::Asset;
    const char* key = asset ? field.key : field.projectKey;
    Value& value = object.*(field.member);
    const renderer::SettingBounds& bounds = field.bounds;

    if constexpr (std::is_enum_v<Value>) {
        // 保存名のない列挙値は、整数のまま読み書きする。
        if (field.labels.names == nullptr) {
            IntegralField(reflector, key, value);
            return;
        }
        // 列挙値は保存名の文字列で読み書きする。アセットは未知の名前をエラーにし、プロジェクト設定は parse があれば別名を受け付け、なければ先頭の値へ倒す。
        const std::span<const char* const> names(field.labels.names, field.labels.count);
        if (asset) {
            LabeledEnumField(reflector, key, value, names);
            return;
        }
        NamedEnumField(reflector, key, value,
            [&field](Value current) { return LabelOf(field.labels, current); },
            [&field, &value](std::string_view text) { return EnumFromLabels<Value>(field.labels, text, value); });
    } else if constexpr (std::is_same_v<Value, bool>) {
        reflector.Field(key, value);
    } else if constexpr (std::is_same_v<Value, int>) {
        if (asset && bounds.enabled) {
            reflector.IntRange(key, value, static_cast<int>(bounds.min), static_cast<int>(bounds.max));
            return;
        }
        reflector.Field(key, value);
    } else if constexpr (std::is_same_v<Value, float>) {
        if (asset && bounds.enabled) {
            reflector.FloatRange(key, value, static_cast<float>(bounds.min), static_cast<float>(bounds.max));
            return;
        }
        reflector.Field(key, value);
    } else if constexpr (std::is_same_v<Value, std::uint32_t>) {
        // 符号なし整数は、アセットでは 0 以上の整数として保存し、プロジェクト設定では従来どおり int を経由する。
        if (!asset) {
            IntegralField(reflector, key, value);
            return;
        }
        if (bounds.enabled) {
            BoundedUnsignedField(reflector, key, value, static_cast<int>(bounds.min), static_cast<int>(bounds.max));
            return;
        }
        reflector.UInt32Field(key, value);
    } else if constexpr (std::is_same_v<Value, std::string>) {
        reflector.Field(key, value);
    } else if constexpr (std::is_same_v<Value, float[2]>) {
        ReflectFloatArray(reflector, key, value);
    } else if constexpr (std::is_same_v<Value, float[3]>) {
        ReflectFloatArray(reflector, key, value);
    } else if constexpr (std::is_same_v<Value, float[4]>) {
        ReflectFloatArray(reflector, key, value);
    } else {
        static_assert(ALWAYS_FALSE<Value>, "SettingFieldReflect: この型のメンバーの宣言方法が未定義。ここへ分岐を足す。");
    }
}

/// @brief 項目がこの形式の保存対象か。
template<typename Field>
[[nodiscard]] bool IsStoredIn(const Field& field, SettingFormat format)
{
    if (format == SettingFormat::Asset) {
        return field.owner == renderer::SettingOwner::Asset;
    }
    return field.projectKey != nullptr;
}

} // namespace setting_field_detail

/// @brief 項目一覧の保存対象を、一覧の並びのまま IReflector へ宣言する。
/// @param[in] reflector 読み書きに使うリフレクタ。保存では値を読み、読み込みでは上書きする。
/// @param[in,out] object 項目を持つ設定構造体。
/// @param[in] fields object の型の項目一覧 (SettingField の std::tuple)。
/// @param[in] format 保存先の形式。この形式の保存対象でない項目は宣言しない。
/// @note 対応する型は bool / int / float / uint32_t / 列挙型 / std::string / float[2..4]。std::vector と入れ子の節は何もせず読み飛ばし、vector は呼び出し側が手で宣言する。それ以外の型を一覧へ置くとコンパイルエラーになる。
/// @note 保存名 (labels.names) のない列挙型は整数として読み書きする。
template<typename Owner, typename Fields>
void ReflectSettingFields(scene::IReflector& reflector, Owner& object, const Fields& fields, SettingFormat format)
{
    renderer::ForEachSettingField(fields, [&](const auto& field) {
        using Value = typename std::remove_cvref_t<decltype(field)>::ValueType;
        if (!setting_field_detail::IsStoredIn(field, format)) {
            return;
        }
        // リスト型は要素の追加・削除を伴い保存先ごとに形が違うので、ここでは宣言せず呼び出し側が手で宣言する。
        // 入れ子の節 (それ自身が項目一覧を持つ構造体) は保存先を持たないので宣言しない。
        if constexpr (!setting_field_detail::IS_LIST_VALUE<Value> && !renderer::HAS_SETTING_FIELDS<Value>) {
            setting_field_detail::ReflectOne(reflector, object, field, format);
        }
    });
}

/// @brief 描画設定のすべての節について、項目一覧の保存対象を IReflector へ宣言する。
/// @param[in] reflector 読み書きに使うリフレクタ。保存では値を読み、読み込みでは上書きする。
/// @param[in,out] settings 描画設定。
/// @param[in] format 保存先の形式。この形式の保存対象でない項目と、項目一覧を持たない節は宣言しない。
/// @note 節は RENDER_SETTINGS_SECTIONS の順に宣言する。節をまたぐ宣言の順序が要る保存先 (アセットの節の入れ子) は使わず、ReflectSettingFields を節ごとに呼ぶこと。
inline void ReflectSettingSections(scene::IReflector& reflector, renderer::RenderSettings& settings, SettingFormat format)
{
    renderer::ForEachSettingsSection(settings, [&](auto& section) {
        using Section = std::remove_cvref_t<decltype(section)>;
        if constexpr (renderer::HAS_SETTING_FIELDS<Section>) {
            ReflectSettingFields(reflector, section, renderer::SETTING_FIELDS_OF<Section>, format);
        }
    });
}

} // namespace fbzz::util
