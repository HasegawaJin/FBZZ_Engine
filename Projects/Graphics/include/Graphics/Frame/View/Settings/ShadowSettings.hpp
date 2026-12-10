/// @file    ShadowSettings.hpp
/// @brief   シャドウマップ品質の設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstdint>
#include <tuple>

namespace fbzz::renderer {

/// @note ShadowSettings — シャドウマップ品質の一元管理。
/// @note 解像度と PCF 半径は精細度と GPU コストのトレードオフなのでシーン単位で調整できる。
/// @note カスケードシャドウの最大分割数。定数バッファが固定長なので上限を切る。
/// @note 4 は 2x2 のアトラス配置と対応し、HLSL 側のループ展開も現実的な長さに収まる。
inline constexpr int kMaxShadowCascades = 4;

struct ShadowSettings {
    bool     enabled = true;  ///< 影を描くか。false なら影のパスも影を落とす光の準備も止める。
    /// @note シャドウマップ「アトラス全体」の解像度 (512/1024/2048/4096/8192)。
    /// @note 8192² は深度だけで 268MB / 67M テクセルあり、クリアと塗りだけで数十 ms に達する。
    /// @note cascadeCount >= 2 のときは 2x2 タイルへ分割され、1 カスケードは mapResolution / 2。
    /// @note メモリと塗り量はカスケードを増やしても変わらず、近距離の密度だけが上がる。
    uint32_t mapResolution = 2048u;
    /// @note カスケード分割数 (1 = 従来の単一シャドウマップ, 2〜4 = CSM)。
    /// @note 単一マップでは「近くを細かく」と「遠くまで届かせる」を同じ密度で両立できない。
    int      cascadeCount = 4;
    /// @note 分割位置の対数/等分ブレンド係数 [0,1]。1 に近いほど手前が細かくなる。
    /// @note 等分割は手前が粗すぎ、対数分割は遠方が粗すぎるため、両者の線形補間
    /// @note       (practical split scheme) を使い、シーンに合わせて係数で寄せる。
    float    cascadeSplitLambda = 0.75f;
    /// @note カスケード境界のクロスフェード幅 [0,1] (カスケード端からの割合)。0 で境界が硬くなる。
    /// @note カスケードが切り替わるとテクセル密度が跳び、境界に不連続な線が地面を横切って
    /// @note       見える。隣接カスケードを重ねて混ぜると、その線が消える。
    float    cascadeBlend = 0.1f;
    /// @note 影ボリュームをカメラ前方の何 m まで合わせるか [m] = 影の最大到達距離。
    /// @note LightComponent::shadowDistance > 0 の手動指定があるときはそちらが優先される。
    /// @note シーン全体へ合わせると広いレベルほどテクセルが粗くなる。
    float    autoFitDistance = 120.0f;
    int      pcfRadius     = 2;     ///< PCF カーネル半径: 0=ハード, 1=3x3, 2=5x5, 3=7x7
    /// @note カスケード可視化 (デバッグ)。1 = 影の色をカスケード番号で塗り分ける。
    /// @note 分割位置と境界ブレンドは数値だけでは詰められない。どこで切り替わっているかを
    /// @note       直接見せるのが、cascadeSplitLambda を調整する唯一の実用的な方法。
    bool     debugVisualizeCascades = false;
    /// @note PCSS (Percentage Closer Soft Shadows) — 距離に応じてペナンブラが変化するソフトシャドウ。
    bool     pcssEnabled     = false;
    float    pcssLightRadius = 3.0f; ///< 仮想ライト半径 (world space): 大きいほどソフト

    /// @name Spot / Point シャドウ
    /// @{
    /// @note Directional の CSM とは独立したアトラス。4x4 = 16 タイルへ分割する。
    /// @note CSM は「カメラからの距離帯」で決まるが、こちらは range と円錐角で決まる。
    /// @note 既定 2048² なら 1 タイル 512² で、range 10m の Spot がおよそ 2cm/テクセル。
    uint32_t punctualMapResolution = 2048u;
    int      punctualPcfRadius     = 1;   ///< 0=ハード, 1=3x3, 2=5x5
    /// @note 影を落とす「全方位ライト」(Point / Sphere / Tube) の上限。
    /// @note 1 個でキューブ 6 面 = 6 タイルを消費する。既定 2 個で 12 タイル、
    /// @note 残り 4 タイルが Spot / Area (1 個 1 タイル) へ回る。
    /// @note 割り当てはカメラから近い順なので、近くに全方位ライトを置くと 6 枚まとめて
    /// @note   持っていかれ、遠くの Spot が枠から落ちる。蛍光灯を何十本も並べた部屋で
    /// @note   「主照明の影だけ消える」のがこれ。器具側の castShadows を絞って調整する。
    int      maxShadowedPointLights = 2;
    /// @note カメラからこの距離を超えるライトは影を落とさない [m]。
    /// @note アトラスのタイルは 16 枚しかないので、遠くて画面に数ピクセルしか映らない
    /// @note       ライトへ 1 枚割り当てるより、手前のライトへ回す方が常に得。
    float    punctualShadowDistance = 60.0f;
    /// @}
};

/// @brief ShadowSettings の項目一覧。並びがアセット (.fzdata) の `[shadow]` 節の項目の並びになる。
/// @note debugVisualizeCascades は Scene View の診断表示で、アセットへ保存もコピーもしない。
/// @note `InProject` の綴りは ProjectSettings.toml の `[render]` の旧来のキー。付いていない項目はそこへ保存しない。
inline constexpr auto SHADOW_SETTINGS_FIELDS = std::tuple{
    AssetField("enabled", &ShadowSettings::enabled).InProject("shadow"),
    AssetField("mapResolution", &ShadowSettings::mapResolution).Within(1, MAX_SETTING_DIMENSION).InProject("shadowResolution"),
    AssetField("cascadeCount", &ShadowSettings::cascadeCount).Within(1, kMaxShadowCascades).InProject("shadowCascadeCount"),
    AssetField("cascadeSplitLambda", &ShadowSettings::cascadeSplitLambda).Within(0, 1).InProject("shadowCascadeSplitLambda"),
    AssetField("cascadeBlend", &ShadowSettings::cascadeBlend).Within(0, 1).InProject("shadowCascadeBlend"),
    AssetField("autoFitDistance", &ShadowSettings::autoFitDistance).InProject("shadowAutoFitDistance"),
    AssetField("pcfRadius", &ShadowSettings::pcfRadius).Within(0, 8).InProject("shadowPcfRadius"),
    RuntimeField("debugVisualizeCascades", &ShadowSettings::debugVisualizeCascades),
    AssetField("pcssEnabled", &ShadowSettings::pcssEnabled).InProject("pcssEnabled"),
    AssetField("pcssLightRadius", &ShadowSettings::pcssLightRadius).InProject("pcssLightRadius"),
    AssetField("punctualMapResolution", &ShadowSettings::punctualMapResolution).Within(1, MAX_SETTING_DIMENSION),
    AssetField("punctualPcfRadius", &ShadowSettings::punctualPcfRadius).Within(0, 8),
    AssetField("maxShadowedPointLights", &ShadowSettings::maxShadowedPointLights),
    AssetField("punctualShadowDistance", &ShadowSettings::punctualShadowDistance),
};
static_assert(IsCompleteSettingFieldList<ShadowSettings>(SHADOW_SETTINGS_FIELDS),
    "ShadowSettings にメンバーを足したら SHADOW_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief ShadowSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<ShadowSettings> = SHADOW_SETTINGS_FIELDS;

} // namespace fbzz::renderer
