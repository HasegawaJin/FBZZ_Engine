/// @file    VolumeEffectParams.cpp
/// @brief   設定の項目一覧から Volume の効果ごとのパラメーターを集め、適用と Reflect を行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Asset/RenderSettings/VolumeEffectParams.hpp>
#include <Graphics/Frame/View/PostProcessBlend.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cstddef>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace fbzz::asset {

namespace {

/// @brief 効果名から、その効果のパラメーターの一覧を引く表。
using ParamTable = std::unordered_map<std::string, std::vector<VolumeParam>>;

/// @brief 項目 1 つを、効果のパラメーターとして表へ足す。
/// @tparam Locate VolumeSettings (根) から項目の持ち主 (節の実体) を返す関数の型。
/// @tparam Field SettingField の型。
/// @param[in] locate 根から項目の持ち主を引く関数。適用のときに根が決まるので、道筋だけを覚える。
/// @param[in] field 項目。volume.effect が空でないこと。
/// @param[in,out] table 足し先の表。上書きに出せない型の項目は足さない。
/// @note 設定のメンバーの型 (bool / float / int / float[3]) でパラメーターの種類と混ぜ方を決める。混ぜ方の規則 (float は線形、bool と int は閾値) は PostProcessBlend の Blend 関数にある。
template<typename Locate, typename Field>
void AddParam(const Locate& locate, const Field& field, ParamTable& table)
{
    using Value = typename Field::ValueType;
    const renderer::SettingVolume& volume = field.volume;
    const auto member = field.member;

    VolumeParam param;
    param.key = volume.key != nullptr ? volume.key : field.key;
    param.volume = &volume;
    param.bounds = &field.bounds;

    if (volume.enablesEffect) {
        // 効果の ON/OFF。効果が載っていること自体が使用の意思表示なので、重みが半分以上なら true にする。
        if constexpr (std::is_same_v<Value, bool>) {
            param.kind = VolumeParamKind::Enable;
            param.apply = [locate, member](renderer::VolumeSettings& target, const VolumeParamValue&, float weight) {
                bool& flag = locate(target).*member;
                flag = renderer::BlendBool(flag, true, weight);
            };
            table[volume.effect].push_back(std::move(param));
        }
        return;
    }

    if constexpr (std::is_same_v<Value, float>) {
        param.kind = VolumeParamKind::Float;
        param.apply = [locate, member](renderer::VolumeSettings& target, const VolumeParamValue& value, float weight) {
            float& current = locate(target).*member;
            current = renderer::BlendFloat(current, value.number[0], weight);
        };
        table[volume.effect].push_back(std::move(param));
    } else if constexpr (std::is_same_v<Value, int>) {
        param.kind = VolumeParamKind::Int;
        param.apply = [locate, member](renderer::VolumeSettings& target, const VolumeParamValue& value, float weight) {
            int& current = locate(target).*member;
            current = renderer::BlendInt(current, value.integer, weight);
        };
        table[volume.effect].push_back(std::move(param));
    } else if constexpr (std::is_same_v<Value, float[3]>) {
        param.kind = VolumeParamKind::Color;
        param.apply = [locate, member](renderer::VolumeSettings& target, const VolumeParamValue& value, float weight) {
            float (&current)[3] = locate(target).*member;
            renderer::BlendColor3(current, value.number, weight, current);
        };
        table[volume.effect].push_back(std::move(param));
    }
}

/// @brief VolumeSettings の全項目から、効果ごとのパラメーターの表を作る。
[[nodiscard]] ParamTable BuildParamTable()
{
    ParamTable table;
    renderer::ForEachVolumeSettingField([&table](const auto& locate, const auto& field) {
        if (field.volume.effect != nullptr) {
            AddParam(locate, field, table);
        }
    });
    return table;
}

/// @brief 全効果ぶんのパラメーターの表。初回に 1 回だけ作る (関数内 static の初期化はスレッドから同時に呼んでも 1 回だけ走る)。
[[nodiscard]] const ParamTable& Table()
{
    static const ParamTable table = BuildParamTable();
    return table;
}

} // namespace

const std::vector<VolumeParam>& VolumeParamsOf(std::string_view effectName)
{
    static const std::vector<VolumeParam> NONE;
    const ParamTable& table = Table();
    const auto it = table.find(std::string(effectName));
    return it != table.end() ? it->second : NONE;
}

std::vector<std::string> VolumeEffectNamesInSettings()
{
    std::vector<std::string> names;
    for (const auto& entry : Table()) {
        names.push_back(entry.first);
    }
    std::sort(names.begin(), names.end());
    return names;
}

VolumeParamValue DefaultValueOf(const VolumeParam& param)
{
    // 既定値は項目一覧に double で書かれている。float / int のメンバーへ戻しても値が変わらない数だけを書く規則。
    VolumeParamValue value;
    for (int i = 0; i < 3; ++i) {
        value.number[i] = static_cast<float>(param.volume->defaults[i]);
    }
    value.integer = static_cast<int>(param.volume->defaults[0]);
    return value;
}

void ReflectRangedFloat(scene::IReflector& reflector, const char* key, float& value, float minimum, float maximum)
{
    reflector.BeginField(key, key);
    reflector.SetFieldStep(0.0f);
    reflector.FloatRange(key, value, minimum, maximum);
}

void ReflectRangedInt(scene::IReflector& reflector, const char* key, int& value, int minimum, int maximum)
{
    // 整数にもレンジを与える。Inspector 側 (ImGuiReflector) がスライダーになり、品質パラメーターの現実的な範囲がその場で分かる。
    reflector.BeginField(key, key);
    reflector.IntRange(key, value, minimum, maximum);
}

namespace {

/// @brief float のパラメーターを宣言する。範囲があればスライダー、なければ数値入力。
void ReflectFloatParam(scene::IReflector& reflector, const VolumeParam& param, float& value)
{
    const renderer::SettingVolume& volume = *param.volume;
    if (!param.bounds->enabled) {
        reflector.BeginField(param.key, param.key);
        reflector.Field(param.key, value);
        return;
    }
    // 表示名があれば、それがラベルになる。保存キーは BeginField の第 1 引数で、ラベルを変えても .fzdata のキーは変わらない。
    const char* label = volume.label != nullptr ? volume.label : param.key;
    reflector.BeginField(param.key, label);
    reflector.SetFieldStep(static_cast<float>(volume.step));
    reflector.FloatRange(label, value, static_cast<float>(param.bounds->min), static_cast<float>(param.bounds->max));
}

/// @brief int のパラメーターを宣言する。列挙の表示名があればコンボボックス、範囲があれば範囲つき整数、どちらもなければ数値入力。
void ReflectIntParam(scene::IReflector& reflector, const VolumeParam& param, int& value)
{
    const renderer::SettingVolume& volume = *param.volume;
    if (volume.choices != nullptr) {
        const char* label = volume.label != nullptr ? volume.label : param.key;
        reflector.BeginField(param.key, label);
        reflector.Enum(label, value, std::span<const char* const>(volume.choices, volume.choiceCount));
        return;
    }
    if (param.bounds->enabled) {
        ReflectRangedInt(reflector, param.key, value, static_cast<int>(param.bounds->min), static_cast<int>(param.bounds->max));
        return;
    }
    reflector.BeginField(param.key, param.key);
    reflector.Field(param.key, value);
}

/// @brief float[3] の色を Vector3 経由で宣言し、カラーピッカーのヒントを付ける。
/// @note IReflector は C 配列を直接扱えないため、一時 Vector3 へ写して書き戻す。
void ReflectColorParam(scene::IReflector& reflector, const VolumeParam& param, float (&color)[3])
{
    math::Vector3 value{color[0], color[1], color[2]};
    reflector.BeginField(param.key, param.key);
    reflector.SetFieldHint(scene::IReflector::FieldHint::Color);
    reflector.Field(param.key, value);
    color[0] = value.x;
    color[1] = value.y;
    color[2] = value.z;
}

} // namespace

void ReflectParam(scene::IReflector& reflector, const VolumeParam& param, VolumeParamValue& value)
{
    switch (param.kind) {
    case VolumeParamKind::Enable:
        // ON/OFF は基底の active とリストへの有無で表すので、保存する値を持たない。
        return;
    case VolumeParamKind::Float:
        ReflectFloatParam(reflector, param, value.number[0]);
        break;
    case VolumeParamKind::Int:
        ReflectIntParam(reflector, param, value.integer);
        break;
    case VolumeParamKind::Color:
        ReflectColorParam(reflector, param, value.number);
        break;
    }
    if (param.volume->tooltip != nullptr) {
        reflector.Tooltip(param.volume->tooltip);
    }
}

} // namespace fbzz::asset
