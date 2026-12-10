/// @file    VolumeEffectParams.hpp
/// @brief   Volume の効果ごとの上書き値の一覧を、設定の項目一覧 (SettingField) から集める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 効果 (Bloom・Fog など) の上書きが持つパラメーターは、設定構造体の項目一覧で「この効果の値」と印を付けた項目 (SettingVolume) そのもの。
/// 上書き側にメンバー・既定値・キー名・範囲・コピーを別に書かず、ここで一覧を 1 回だけ集めて、適用 (Apply)・Inspector と保存 (Reflect) が同じ一覧を使う。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Graphics/Frame/View/Settings/VolumeSettings.hpp>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::asset {

/// @brief 上書きが持つ値の種類。設定のメンバーの型で決まる。
enum class VolumeParamKind {
    Enable, ///< 効果の ON/OFF (bool メンバー)。上書きは値を持たず、適用すると true を書く。
    Float,  ///< float。範囲があればスライダー、なければ数値入力。
    Int,    ///< int。列挙の表示名があればコンボボックス、なければ範囲つき整数。
    Color,  ///< float[3] の RGB 色。カラーピッカーで編集する。
};

/// @brief 上書きが持つ 1 パラメーター分の値。
struct VolumeParamValue {
    float number[3] = {0.0f, 0.0f, 0.0f}; ///< Float は先頭の 1 つ、Color は 3 要素。
    int integer = 0;                      ///< Int の値。
};

/// @brief 効果のパラメーター 1 つ。項目一覧の 1 項目に対応する。
/// @note volume と bounds は項目一覧 (constexpr の表) の中を指すので、プログラムの終わりまで有効。
struct VolumeParam {
    VolumeParamKind kind = VolumeParamKind::Float; ///< 値の種類。
    const char* key = nullptr;                     ///< .fzdata のキー。
    const renderer::SettingVolume* volume = nullptr; ///< 既定値・表示名・説明文・列挙の表示名。
    const renderer::SettingBounds* bounds = nullptr; ///< Inspector の範囲。enabled が false なら範囲なし。
    /// @brief 解決中の設定 (第 1 引数) へ、上書きの値 (第 2 引数) を重み (第 3 引数) で混ぜる関数。Enable は値を使わず true を混ぜる。
    std::function<void(renderer::VolumeSettings&, const VolumeParamValue&, float)> apply;
};

/// @brief 効果 effectName のパラメーターを、Inspector に出る順に返す。
/// @param[in] effectName 効果の登録名 (SettingField の EnablesEffect / InEffect に渡した綴り)。
/// @return パラメーターの一覧。その名前の項目が 1 つもなければ空。参照はプログラムの終わりまで有効。
/// @note 一覧は初回の呼び出しで全効果ぶんを 1 回だけ集める。スレッドから呼んでも安全。
[[nodiscard]] FBZZ_ENGINE_API const std::vector<VolumeParam>& VolumeParamsOf(std::string_view effectName);

/// @brief 項目一覧に出てくる効果名を、重複なしで返す。登録済みの効果の表と突き合わせるテストが使う。
[[nodiscard]] FBZZ_ENGINE_API std::vector<std::string> VolumeEffectNamesInSettings();

/// @brief パラメーターの既定値 (効果を追加した直後の値) を返す。
/// @param[in] param 対象のパラメーター。
[[nodiscard]] VolumeParamValue DefaultValueOf(const VolumeParam& param);

/// @brief パラメーター 1 つを IReflector へ宣言する。Inspector の表示と .fzdata の読み書きが同じ呼び出しを通る。
/// @param[in,out] reflector 読み書きに使うリフレクタ。
/// @param[in] param 対象のパラメーター。Enable は何も宣言しない (ON/OFF は基底の active とリストへの有無で表す)。
/// @param[in,out] value 読み書きする値。
void ReflectParam(scene::IReflector& reflector, const VolumeParam& param, VolumeParamValue& value);

/// @brief 範囲つきの float を宣言する。CustomEffectOverride のように設定の項目一覧に載らない値にも使う。
/// @param[in,out] reflector 読み書きに使うリフレクタ。
/// @param[in] key 保存キー。
/// @param[in,out] value 値。
/// @param[in] minimum 下限。
/// @param[in] maximum 上限。
void ReflectRangedFloat(scene::IReflector& reflector, const char* key, float& value, float minimum, float maximum);

/// @brief 範囲つきの int を宣言する。表示名はキーと同じ。
/// @param[in,out] reflector 読み書きに使うリフレクタ。
/// @param[in] key 保存キー。
/// @param[in,out] value 値。
/// @param[in] minimum 下限。
/// @param[in] maximum 上限。
void ReflectRangedInt(scene::IReflector& reflector, const char* key, int& value, int minimum, int maximum);

} // namespace fbzz::asset
