/// @file    ClusteredSettings.hpp
/// @brief   クラスタライトカリング (Forward+ / Deferred+) の設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <tuple>

namespace fbzz::renderer {

/// @name 大量ライト時のサンプル数の範囲
/// @note 設定の保存・検証・クランプ・Inspector が同じ範囲を使うための定数。
/// @{
inline constexpr int MIN_MANY_LIGHT_SAMPLES = 1;  ///< manyLightSamples の下限。
inline constexpr int MAX_MANY_LIGHT_SAMPLES = 32; ///< manyLightSamples の上限。
/// @}

/// @note クラスタライトカリング (Forward+ / Deferred+) の設定。
struct ClusteredSettings {
    /// @note pipeline が *Plus のときの実行可否。false ならクラスタ経路を止めて従来動作へ戻す。
    bool  enabled      = true;
    /// @note クラスタ Z 分割の最遠距離 [m]。これより遠いライトは最終スライスへ丸める。
    /// @note camera.far をそのまま使わないのは、far が 10000 のようなシーンでは指数分割の
    /// @note       手前側が潰れ、カメラ近傍のクラスタがほとんど機能しなくなるため。
    float maxDistance  = 200.0f;
    /// @note 1 クラスタあたりのライト数をヒートマップ表示する (緑=空き, 赤=上限, 青成分=あふれ)。
    bool  debugHeatmap = false;
    /// @note カリングを無効化し、全ライトを線形評価する。
    /// @note 評価側のバグとカリング側のバグを切り分ける A/B スイッチ。true でレガシー経路と
    /// @note       絵が一致すれば評価側は正しいと確定できる。
    bool  forceAllLights = false;
    bool manyLights = false;  ///< 大量ライト用の評価経路を使うか。
    int manyLightSamples = 8;  ///< 大量ライト時に 1 画素で評価するライト数の上限 (MIN_MANY_LIGHT_SAMPLES〜MAX_MANY_LIGHT_SAMPLES)。
};

/// @brief ClusteredSettings の項目一覧。並びがアセット (.fzdata) の `[clustered]` 節の項目の並びになる。
/// @note アセットが保存するのは enabled / maxDistance / manyLights / manyLightSamples。debugHeatmap と forceAllLights は診断用の実行時の値でアセットへ保存せず、ProjectSettings.toml だけが持つ。
/// @note `InProject` の綴りは ProjectSettings.toml の `[render]` の旧来のキー。
inline constexpr auto CLUSTERED_SETTINGS_FIELDS = std::tuple{
    AssetField("enabled", &ClusteredSettings::enabled).InProject("clusteredEnabled"),
    AssetField("maxDistance", &ClusteredSettings::maxDistance).InProject("clusteredMaxDistance"),
    RuntimeField("debugHeatmap", &ClusteredSettings::debugHeatmap).InProject("clusteredDebugHeatmap"),
    RuntimeField("forceAllLights", &ClusteredSettings::forceAllLights).InProject("clusteredForceAllLights"),
    AssetField("manyLights", &ClusteredSettings::manyLights).InProject("manyLightsEnabled"),
    AssetField("manyLightSamples", &ClusteredSettings::manyLightSamples)
        .Within(MIN_MANY_LIGHT_SAMPLES, MAX_MANY_LIGHT_SAMPLES).InProject("manyLightSamples"),
};
static_assert(IsCompleteSettingFieldList<ClusteredSettings>(CLUSTERED_SETTINGS_FIELDS),
    "ClusteredSettings にメンバーを足したら CLUSTERED_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief ClusteredSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<ClusteredSettings> = CLUSTERED_SETTINGS_FIELDS;

} // namespace fbzz::renderer
