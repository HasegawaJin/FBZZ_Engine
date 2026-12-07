/// @file    HybridQualityToml.hpp
/// @brief   Hybrid 描画の品質設定を Reflect 1 本で TOML と Inspector へ宣言する非公開の境界。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Graphics/Renderer/View/HybridQualitySettings.hpp>
#include <toml++/toml.hpp>

namespace fbzz::asset {

/// @brief 品質設定のキーと Inspector の編集範囲を宣言する。TOML のキーの唯一の定義。
/// @param[in]     reflector 読み書きに使うリフレクタ。呼び出し側が入れ子のスコープ (hybrid) を開いておく。
/// @param[in,out] quality   読み込みでは上書きされ、書き込みでは変更されない。
/// @note Inspector では先頭にプリセットの選択を足す。ファイルのリフレクタはプリセットを読み書きしない。
void ReflectHybridQuality(scene::IReflector& reflector, renderer::HybridQualitySettings& quality);

/// @brief ハイブリッド描画の品質設定を読み込む。
/// @param[in]  table 品質設定の TOML テーブル。省略した項目は既定値を使う。
/// @param[out] out   型と値域の検証に成功した場合だけ設定を格納する。
/// @return 型が不正、または値域外の場合は false で、out は変更しない。
/// @note .fzdata と ProjectSettings のインラインの代替設定で共用する。
[[nodiscard]] bool LoadHybridQuality(const toml::table& table, renderer::HybridQualitySettings& out);

/// @brief ハイブリッド描画の品質設定を out へ書き出す。out の既存キーは上書きし、未知のキーは残す。
void SaveHybridQuality(const renderer::HybridQualitySettings& value, toml::table& out);

} // namespace fbzz::asset
