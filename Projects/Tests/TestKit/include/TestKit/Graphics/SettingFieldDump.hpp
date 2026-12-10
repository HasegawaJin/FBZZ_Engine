/// @file    SettingFieldDump.hpp
/// @brief   設定の節の全項目を `節.キー=値` の行へ書き出し、2 つの設定の差を行で比べる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 設定の項目一覧 (SettingField) を使う処理 (Volume の適用・画質プリセットなど) が、置き換え前と同じ結果を出すことを、
/// 設定全体のダンプの差で固定するために使う。値の書式は処理系によらず同じになるようにしている (float は有効 9 桁)。
#pragma once
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

namespace fbzz::testkit {

namespace setting_dump_detail {

/// @brief 値を 1 つの文字列にする。入れ子のオブジェクトは種類だけを返し、リストは要素数を返す。
template<typename Value>
[[nodiscard]] std::string FormatValue(const Value& value)
{
    if constexpr (std::is_same_v<Value, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_enum_v<Value>) {
        return std::to_string(static_cast<long long>(value));
    } else if constexpr (std::is_integral_v<Value>) {
        return std::to_string(value);
    } else if constexpr (std::is_floating_point_v<Value>) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(value));
        return buffer;
    } else if constexpr (std::is_array_v<Value>) {
        std::string joined;
        for (const auto& element : value) {
            joined += joined.empty() ? "(" : ", ";
            joined += FormatValue(element);
        }
        return joined + ")";
    } else if constexpr (std::is_same_v<Value, std::string>) {
        return "\"" + value + "\"";
    } else {
        return "<object>";
    }
}

/// @brief 型が size() を持つリスト (std::vector) か。
template<typename Value, typename = void>
inline constexpr bool IS_LIST = false;

template<typename Value>
inline constexpr bool IS_LIST<Value, std::void_t<decltype(std::declval<const Value&>().size()), typename Value::value_type>> =
    !std::is_same_v<Value, std::string>;

} // namespace setting_dump_detail

/// @brief 節 section の全項目を `name.キー=値` の行にして lines の末尾へ足す。入れ子の節は `name.節のキー.キー=値` になる。
/// @tparam Section 項目一覧 (SETTING_FIELDS_OF) を持つ構造体。
/// @param[in] name 行の先頭に付ける節の名前。
/// @param[in] section 書き出す節。
/// @param[in,out] lines 行の追加先。一覧の並びのまま足す。
template<typename Section>
void AppendSettingLines(const std::string& name, const Section& section, std::vector<std::string>& lines)
{
    renderer::ForEachSettingField(renderer::SETTING_FIELDS_OF<Section>, [&](const auto& field) {
        using Value = typename std::remove_cvref_t<decltype(field)>::ValueType;
        const std::string path = name + "." + field.key;
        const Value& value = section.*(field.member);
        if constexpr (renderer::HAS_SETTING_FIELDS<Value>) {
            AppendSettingLines(path, value, lines);
        } else if constexpr (setting_dump_detail::IS_LIST<Value>) {
            lines.push_back(path + "=list[" + std::to_string(value.size()) + "]");
        } else {
            lines.push_back(path + "=" + setting_dump_detail::FormatValue(value));
        }
    });
}

/// @brief VolumeSettings の全節を行へ書き出す。節の名前は VolumeSettings のメンバー名と同じ。
/// @param[in] volume 書き出す Volume の設定。
/// @note 節を 1 つずつ書いているのは、VOLUME_SETTINGS_SECTIONS への登録漏れをこの関数の出力が見逃さないため (一覧から節を辿ると、漏れた節はダンプからも消える)。
[[nodiscard]] inline std::vector<std::string> DumpVolumeSettings(const renderer::VolumeSettings& volume)
{
    std::vector<std::string> lines;
    AppendSettingLines("post", volume.post, lines);
    AppendSettingLines("ssr", volume.ssr, lines);
    AppendSettingLines("gtao", volume.gtao, lines);
    AppendSettingLines("contactShadow", volume.contactShadow, lines);
    AppendSettingLines("taa", volume.taa, lines);
    AppendSettingLines("motionBlur", volume.motionBlur, lines);
    AppendSettingLines("volumetricLight", volume.volumetricLight, lines);
    AppendSettingLines("froxelFog", volume.froxelFog, lines);
    AppendSettingLines("autoExposure", volume.autoExposure, lines);
    AppendSettingLines("lensFlare", volume.lensFlare, lines);
    AppendSettingLines("lutColorGrading", volume.lutColorGrading, lines);
    return lines;
}

/// @brief RenderSettings のうち項目一覧を持つ節を、すべて行へ書き出す。節の名前は RenderSettings のメンバー名と同じ。
/// @param[in] settings 書き出す描画設定。
/// @note display は実行時だけの値で項目一覧を持たないので出さない。
[[nodiscard]] inline std::vector<std::string> DumpRenderSettings(const renderer::RenderSettings& settings)
{
    std::vector<std::string> lines;
    AppendSettingLines("plan", settings.plan, lines);
    AppendSettingLines("shadow", settings.shadow, lines);
    AppendSettingLines("geometry", settings.geometry, lines);
    AppendSettingLines("particles", settings.particles, lines);
    AppendSettingLines("selection", settings.selection, lines);
    AppendSettingLines("graph", settings.graph, lines);
    AppendSettingLines("postProcess", settings.postProcess, lines);
    AppendSettingLines("ibl", settings.ibl, lines);
    AppendSettingLines("ssr", settings.ssr, lines);
    AppendSettingLines("volumetricLight", settings.volumetricLight, lines);
    AppendSettingLines("froxelFog", settings.froxelFog, lines);
    AppendSettingLines("autoExposure", settings.autoExposure, lines);
    AppendSettingLines("taa", settings.taa, lines);
    AppendSettingLines("motionBlur", settings.motionBlur, lines);
    AppendSettingLines("gtao", settings.gtao, lines);
    AppendSettingLines("contactShadow", settings.contactShadow, lines);
    AppendSettingLines("lensFlare", settings.lensFlare, lines);
    AppendSettingLines("lutColorGrading", settings.lutColorGrading, lines);
    AppendSettingLines("clustered", settings.clustered, lines);
    AppendSettingLines("modeRequest", settings.modeRequest, lines);
    AppendSettingLines("hybridQuality", settings.hybridQuality, lines);
    return lines;
}

/// @brief 同じ形のダンプ 2 つを行ごとに比べ、値が違う行を `名前: 前 -> 後` で返す。
/// @param[in] before 変更前のダンプ。
/// @param[in] after 変更後のダンプ。before と同じ行数・同じ並びであること。
/// @return 違う行の一覧。完全に同じなら空。行数が違うときは先頭に `<size mismatch>` を返す。
[[nodiscard]] inline std::vector<std::string> DiffSettingLines(const std::vector<std::string>& before, const std::vector<std::string>& after)
{
    if (before.size() != after.size()) {
        return {"<size mismatch>"};
    }
    std::vector<std::string> changed;
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (before[i] == after[i]) {
            continue;
        }
        const std::size_t split = before[i].find('=');
        changed.push_back(before[i].substr(0, split) + ": " + before[i].substr(split + 1) + " -> " + after[i].substr(after[i].find('=') + 1));
    }
    return changed;
}

} // namespace fbzz::testkit
