/// @file    AdvancedGraphicsSettings.hpp
/// @brief   追加コストの大きい描画機能 (IBL・SSR・体積光・Froxel フォグ・自動露出・TAA など) の設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/RenderGraphSettings.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cmath>
#include <cstdint>
#include <string>
#include <tuple>

namespace fbzz::renderer {

/// @note IBLSettings — Image-Based Lighting による環境光。PBR の ambient を物理的に正確に置き換える。
/// @note 定数 ambient では金属素材がくすんで見えるが、事前畳み込みキューブマップで
/// @note       環境光を再現することで金属の映り込みが正しく現れる。
struct IBLSettings {
    bool        enabled       = false;  ///< テクスチャ未ロード時は無効
    float       intensity     = 1.0f;  ///< 環境光全体の強度。
    float       diffuseScale  = 1.0f;  ///< 拡散 IBL の倍率。
    float       specularScale = 1.0f;  ///< 鏡面 IBL の倍率。
    int         maxMipLevel   = 6;      ///< prefilter キューブマップの最大 mip
    std::string irradiancePath;         ///< Diffuse irradiance cubemap (.dds)
    std::string prefilterPath;          ///< Specular prefiltered cubemap (.dds)
};

/// @brief IBLSettings の項目一覧。
/// @note 全項目が実行時だけの値。環境光は EnvironmentLightComponent が毎フレーム書き込み、アセットも Volume も保存・供給しない。
inline constexpr auto IBL_SETTINGS_FIELDS = std::tuple{
    RuntimeField("enabled", &IBLSettings::enabled),
    RuntimeField("intensity", &IBLSettings::intensity),
    RuntimeField("diffuseScale", &IBLSettings::diffuseScale),
    RuntimeField("specularScale", &IBLSettings::specularScale),
    RuntimeField("maxMipLevel", &IBLSettings::maxMipLevel),
    RuntimeField("irradiancePath", &IBLSettings::irradiancePath),
    RuntimeField("prefilterPath", &IBLSettings::prefilterPath),
};
static_assert(IsCompleteSettingFieldList<IBLSettings>(IBL_SETTINGS_FIELDS),
    "IBLSettings にメンバーを足したら IBL_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief IBLSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<IBLSettings> = IBL_SETTINGS_FIELDS;

/// @note SSRSettings — スクリーンスペース反射。金属・濡れた床・水面の映り込みをリアルタイムに表現。
/// @note キューブマップでは静的シーンしか反射できないが、SSR は動的オブジェクトも映せる。
struct SSRSettings {
    bool  enabled     = false;  ///< SSR を有効にするか。
    float maxDistance = 50.0f;  ///< 最大レイ距離
    float thickness   = 0.15f;  ///< 深度交差判定の厚み
    int   steps       = 32;  ///< レイマーチの最大ステップ数。
    float intensity   = 0.8f;  ///< 反射の強度。
};

/// @brief SSRSettings の項目一覧。Volume の効果 "SSR" の上書きがここから動く。
/// @note 並びは Volume の Inspector に出る順。`Within` は Volume の Inspector の範囲、`InEffect` の数値は効果を追加した直後の既定値 (設定の既定値と違う項目がある)。
inline constexpr auto SSR_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &SSRSettings::enabled).EnablesEffect("SSR"),
    VolumeField("maxDistance", &SSRSettings::maxDistance).Within(1, 200).InEffect("SSR", 50.0f),
    VolumeField("thickness", &SSRSettings::thickness).Within(0.01, 2).InEffect("SSR", 0.15f),
    VolumeField("intensity", &SSRSettings::intensity).Within(0, 1).InEffect("SSR", 0.8f),
    VolumeField("steps", &SSRSettings::steps).Within(8, 128).InEffect("SSR", 64),
};
static_assert(IsCompleteSettingFieldList<SSRSettings>(SSR_SETTINGS_FIELDS),
    "SSRSettings にメンバーを足したら SSR_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief SSRSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<SSRSettings> = SSR_SETTINGS_FIELDS;

/// @note VolumetricLightSettings — レイマーチによる体積光（ゴッドレイ・霧中の光柱）。
struct VolumetricLightSettings {
    bool  enabled    = false;  ///< 体積光を有効にするか。
    int   steps      = 32;  ///< レイマーチのステップ数。
    float scattering = 0.3f;   ///< Henyey-Greenstein 散乱係数 g
    float intensity  = 0.8f;  ///< 光芒の強度。
    float maxDist    = 30.0f;  ///< レイを積分する最大距離 [m]。
    /// @note この距離まではレイを積分しない。カメラ直前に薄い靄が張り付くのを避ける。
    float minDist    = 0.0f;
    /// @note 大気自身の消散係数。0 で減衰なし (光芒が距離に比例して増え続ける従来挙動)。
    /// @note 上げると遠くの光芒ほど手前の大気に吸われ、奥行きが出る。
    float density    = 0.0f;
    /// @note 高度による密度減衰 [1/m]。0 で無効。地表付近ほど濃い霧になり、光芒が床から立ち上がる。
    float heightFalloff = 0.0f;
    float heightStart   = 0.0f; ///< 減衰の基準高度 [world Y]
    /// @note maxDist 手前でフェードする幅 (割合 [0,1])。0 だと最遠部で光芒が硬く切れる。
    float edgeFade   = 0.2f;
    float tint[3]    = { 1.0f, 1.0f, 1.0f }; ///< 光芒に掛ける色
};

/// @brief 体積光を使うか。判定の唯一の定義。RenderSettings::IsVolumetricLightActive と描画パスの両方がここを呼ぶ。
/// @param[in] volumetricLight 体積光の設定。
/// @param[in] graph RenderGraph の設定 (パスの上書き)。
/// @return 設定が有効で、パスが上書きで無効にされておらず、ステップ数・強さ・最大距離が使える値のとき true。
/// @note 水域の存在では起動しない。大気・水中の積分、資源確保、Composite の読取を同じ設定に揃える。
/// @see Docs/design/volumetric-light.md
[[nodiscard]] inline bool IsVolumetricLightActive(const VolumetricLightSettings& volumetricLight, const RenderGraphSettings& graph)
{
    return volumetricLight.enabled && graph.IsPassEnabled("VolumetricLight") && volumetricLight.steps > 0
        && std::isfinite(volumetricLight.intensity) && volumetricLight.intensity > 0.0f
        && std::isfinite(volumetricLight.maxDist) && volumetricLight.maxDist > 0.0f;
}

/// @brief VolumetricLightSettings の項目一覧。Volume の効果 "VolumetricLight" の上書きがここから動く。
/// @note 並びは Volume の Inspector に出る順。`VolumeKey` の綴りは保存済みの .fzdata が使うキーで、設定のメンバー名 (minDist / maxDist) と違う。
/// @note maxDist の上限が 4000 なのは、屋外の光芒が雲の切れ間から地面まで伸びるため 200 では足りないから。
inline constexpr auto VOLUMETRIC_LIGHT_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &VolumetricLightSettings::enabled).EnablesEffect("VolumetricLight"),
    VolumeField("scattering", &VolumetricLightSettings::scattering).Within(0, 1).InEffect("VolumetricLight", 0.3f)
        .VolumeLabel("Anisotropy (g)")
        .VolumeTip("0 is uniform in all directions. Higher values get stronger when looking toward the light source."),
    VolumeField("intensity", &VolumetricLightSettings::intensity).Within(0, 8).InEffect("VolumetricLight", 0.8f)
        .VolumeLabel("Intensity (×)"),
    VolumeField("tint", &VolumetricLightSettings::tint).InEffect("VolumetricLight", 1.0f, 1.0f, 1.0f),
    VolumeField("minDist", &VolumetricLightSettings::minDist).Within(0, 500).InEffect("VolumetricLight", 0.0f)
        .VolumeKey("minDistance").VolumeLabel("Start Distance (m)"),
    VolumeField("maxDist", &VolumetricLightSettings::maxDist).Within(1, 4000).InEffect("VolumetricLight", 30.0f)
        .VolumeKey("maxDistance").VolumeLabel("Max Distance (m)"),
    VolumeField("edgeFade", &VolumetricLightSettings::edgeFade).Within(0, 1).InEffect("VolumetricLight", 0.2f)
        .VolumeLabel("Edge Fade (0–1)"),
    VolumeField("density", &VolumetricLightSettings::density).Within(0, 0.2).InEffect("VolumetricLight", 0.0f)
        .VolumeLabel("Extinction (1/m)").VolumeStep(0.0001)
        .VolumeTip("Attenuation of the light shafts before they reach the camera. 0 means no distance attenuation."),
    VolumeField("heightFalloff", &VolumetricLightSettings::heightFalloff).Within(0, 0.5).InEffect("VolumetricLight", 0.0f)
        .VolumeLabel("Height Falloff (1/m)").VolumeStep(0.0001),
    VolumeField("heightStart", &VolumetricLightSettings::heightStart).Within(-500, 500).InEffect("VolumetricLight", 0.0f)
        .VolumeLabel("Base Height (m)"),
    VolumeField("steps", &VolumetricLightSettings::steps).Within(4, 128).InEffect("VolumetricLight", 32),
};
static_assert(IsCompleteSettingFieldList<VolumetricLightSettings>(VOLUMETRIC_LIGHT_SETTINGS_FIELDS),
    "VolumetricLightSettings にメンバーを足したら VOLUMETRIC_LIGHT_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief VolumetricLightSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<VolumetricLightSettings> = VOLUMETRIC_LIGHT_SETTINGS_FIELDS;

/// @note FroxelFogSettings — 視錐台を 3D グリッドへ切って霧を焼く方式の体積フォグ。
/// @note VolumetricLightSettings は画面空間レイマーチで解像度に比例して重く、Directional 1 本
/// @note しか扱えない。こちらは粗いグリッドへ一度焼くだけで、点光源やスポットも霧に映る。
/// @note 両方有効にもできるが二重に霧が乗るので、普通はどちらか一方を使う。
struct FroxelFogSettings {
    bool enabled = false;  ///< Froxel フォグを有効にするか。
    /// @note グリッド寸法。XY は画面を切るタイル数、Z は奥行きのスライス数。
    /// @note 既定 160x90x64 は 16:9 に合わせた粗さで、1 タイルが 1080p の 12x12 画素ぶん。
    /// @note       霧は低周波なのでこれで足り、RGBA16F 2 枚で約 14MB に収まる。
    uint32_t gridX = 160;
    uint32_t gridY = 90;  ///< 画面縦方向のグリッド分割数。
    uint32_t gridZ = 64;  ///< 奥行き方向のスライス数。
    /// @note グリッドが覆う奥行き [m]。これより奥は最終スライスの値がそのまま伸びる。
    float nearDistance = 0.1f;
    float farDistance  = 64.0f;  ///< グリッドが覆う最遠距離 [m]。
    /// @note 一様な消散係数 [1/m]。0.02 で 50m 先の背景が e^-1 まで霞む。
    float density = 0.02f;
    /// @note 散乱アルベド。霧そのものの色。
    float albedo[3] = { 1.0f, 1.0f, 1.0f };
    /// @note 自己発光。夜間のもやを完全な黒に落とさないための下駄。
    float emissive[3] = { 0.0f, 0.0f, 0.0f };
    /// @note Henyey-Greenstein の g。正で前方散乱 (逆光で霧が光る)。
    float anisotropy = 0.4f;
    /// @note 高度による密度減衰 [1/m]。0 で無効。地表付近ほど濃い霧になる。
    float heightFalloff = 0.0f;
    float heightStart   = 0.0f;  ///< 減衰の基準高度 [world Y]。
    /// @note 環境光が霧へ寄与する倍率。
    float ambient = 1.0f;
    /// @note 直接光が霧へ散乱する倍率。1 が基準。
    float lightScattering = 2.0f;
};

/// @brief FroxelFogSettings の項目一覧。Volume の効果 "FroxelFog" の上書きがここから動く。
/// @note アセット (.fzdata) の `[froxel]` 節が保存するのはグリッド寸法 (gridX / gridY / gridZ) だけ。それ以外の項目は Volume が供給するので、アセットは保存もコピーもしない。
/// @note 並びは Volume の Inspector に出る順 (グリッド寸法はアセット側の並びを保つため連続させている)。
/// @note グリッド寸法は Volume でブレンドしない。解像度が変わるとボリュームの再確保が走るため、アセットが保存する値を使う。
inline constexpr auto FROXEL_FOG_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &FroxelFogSettings::enabled).EnablesEffect("FroxelFog"),
    AssetField("gridX", &FroxelFogSettings::gridX).Within(1, MAX_SETTING_DIMENSION),
    AssetField("gridY", &FroxelFogSettings::gridY).Within(1, MAX_SETTING_DIMENSION),
    AssetField("gridZ", &FroxelFogSettings::gridZ).Within(1, MAX_SETTING_DIMENSION),
    VolumeField("density", &FroxelFogSettings::density).Within(0, 0.5).InEffect("FroxelFog", 0.02f)
        .VolumeLabel("Density (1/m)").VolumeStep(0.0001)
        .VolumeTip("In uniform fog, at 0.0100, about 37% of the background light passes through after 100 m."),
    VolumeField("albedo", &FroxelFogSettings::albedo).InEffect("FroxelFog", 1.0f, 1.0f, 1.0f),
    VolumeField("emissive", &FroxelFogSettings::emissive).InEffect("FroxelFog", 0.0f, 0.0f, 0.0f),
    VolumeField("anisotropy", &FroxelFogSettings::anisotropy).Within(-0.95, 0.95).InEffect("FroxelFog", 0.4f)
        .VolumeLabel("Anisotropy (g)")
        .VolumeTip("0 is uniform in all directions. Positive values strengthen back-lit scattering and negative values strengthen front-lit scattering."),
    VolumeField("lightScattering", &FroxelFogSettings::lightScattering).Within(0, 8).InEffect("FroxelFog", 2.0f)
        .VolumeLabel("Light Scattering (×)")
        .VolumeTip("How strongly the sun, point lights, spot lights and so on light the fog. 1 is the baseline; 2 doubles the scattered light."),
    VolumeField("heightFalloff", &FroxelFogSettings::heightFalloff).Within(0, 0.5).InEffect("FroxelFog", 0.0f)
        .VolumeLabel("Height Falloff (1/m)").VolumeStep(0.0001)
        .VolumeTip("How fast the fog thins above the reference height. At 0.0100, the density is about 37% at 100 m above it."),
    VolumeField("heightStart", &FroxelFogSettings::heightStart).Within(-500, 500).InEffect("FroxelFog", 0.0f)
        .VolumeLabel("Base Height (m)"),
    VolumeField("nearDistance", &FroxelFogSettings::nearDistance).Within(0.01, 10).InEffect("FroxelFog", 0.1f)
        .VolumeLabel("Near Distance (m)"),
    VolumeField("farDistance", &FroxelFogSettings::farDistance).Within(1, 500).InEffect("FroxelFog", 64.0f)
        .VolumeLabel("Far Distance (m)"),
    VolumeField("ambient", &FroxelFogSettings::ambient).Within(0, 4).InEffect("FroxelFog", 1.0f)
        .VolumeLabel("Ambient Light (×)"),
};
static_assert(IsCompleteSettingFieldList<FroxelFogSettings>(FROXEL_FOG_SETTINGS_FIELDS),
    "FroxelFogSettings にメンバーを足したら FROXEL_FOG_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief FroxelFogSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<FroxelFogSettings> = FROXEL_FOG_SETTINGS_FIELDS;

/// @note AutoExposureSettings — 画面の明るさから露出を自動で決める (眼の順応)。
/// @note 単純平均だと空や光源のごく一部の超高輝度が支配する。対数輝度のヒストグラムを作り、
/// @note 上下のパーセンタイルを捨てて「見ている物」の明るさに合わせる。
struct AutoExposureSettings {
    bool  enabled = false;  ///< 自動露出を有効にするか。
    /// @note ヒストグラムが覆う対数輝度の範囲 [EV]。この外の画素は端のビンへ丸める。
    float minEV = -6.0f;
    float maxEV = 14.0f;  ///< ヒストグラムが覆う対数輝度の上限 [EV]。
    /// @note 露出計算から外す明るさの割合。lowPercent 未満と highPercent 超のビンを捨てる。
    /// @note 暗部の黒つぶれと光源のハイライトはどちらも「見ている物」ではない。
    float lowPercent  = 0.45f;
    float highPercent = 0.95f;  ///< 露出計算から外す上側の割合。
    /// @note 順応速度 [1/秒]。明るい方へ / 暗い方へで別々に持つ。
    /// @note 実際の眼も明順応は速く暗順応は遅いため非対称。同じ速度にすると、
    /// @note       暗い場所へ入った瞬間に画面が白飛びして見え、体感と合わない。
    float speedUp   = 3.0f;
    float speedDown = 1.0f;  ///< 暗い方へ順応する速度 [1/秒]。
    /// @note 求まった露出への手動オフセット [EV]。絵作りの最終調整。
    float compensation = 0.0f;
    /// @note 露出の下限 / 上限 [EV]。真っ暗な画面で露出が無限に上がるのを防ぐ。
    float minExposureEV = -8.0f;
    float maxExposureEV =  8.0f;  ///< 露出の上限 [EV]。
};

/// @brief AutoExposureSettings の項目一覧。Volume の効果 "AutoExposure" の上書きがここから動く。
inline constexpr auto AUTO_EXPOSURE_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &AutoExposureSettings::enabled).EnablesEffect("AutoExposure"),
    VolumeField("minEV", &AutoExposureSettings::minEV).Within(-16, 0).InEffect("AutoExposure", -6.0f),
    VolumeField("maxEV", &AutoExposureSettings::maxEV).Within(0, 20).InEffect("AutoExposure", 14.0f),
    VolumeField("lowPercent", &AutoExposureSettings::lowPercent).Within(0, 0.95).InEffect("AutoExposure", 0.45f),
    VolumeField("highPercent", &AutoExposureSettings::highPercent).Within(0.05, 1).InEffect("AutoExposure", 0.95f),
    VolumeField("speedUp", &AutoExposureSettings::speedUp).Within(0, 20).InEffect("AutoExposure", 3.0f),
    VolumeField("speedDown", &AutoExposureSettings::speedDown).Within(0, 20).InEffect("AutoExposure", 1.0f),
    VolumeField("compensation", &AutoExposureSettings::compensation).Within(-5, 5).InEffect("AutoExposure", 0.0f),
    VolumeField("minExposureEV", &AutoExposureSettings::minExposureEV).Within(-16, 0).InEffect("AutoExposure", -8.0f),
    VolumeField("maxExposureEV", &AutoExposureSettings::maxExposureEV).Within(0, 16).InEffect("AutoExposure", 8.0f),
};
static_assert(IsCompleteSettingFieldList<AutoExposureSettings>(AUTO_EXPOSURE_SETTINGS_FIELDS),
    "AutoExposureSettings にメンバーを足したら AUTO_EXPOSURE_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief AutoExposureSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<AutoExposureSettings> = AUTO_EXPOSURE_SETTINGS_FIELDS;

/// @note TAASettings — テンポラルアンチエイリアシング。FXAA より大幅に高品質でサブピクセルを安定させる。
/// @note 前フレームの情報を蓄積してジャギーを消す。静止シーンはほぼ完璧になる。
struct TAASettings {
    bool  enabled  = false;  ///< TAA を有効にするか。
    float feedback = 0.9f;  ///< 前フレームブレンド比 (0=無効, 0.9=標準, 1=完全履歴)
};

/// @brief TAASettings の項目一覧。Volume の効果 "TAA" の上書きがここから動く。
inline constexpr auto TAA_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &TAASettings::enabled).EnablesEffect("TAA"),
    VolumeField("feedback", &TAASettings::feedback).Within(0, 1).InEffect("TAA", 0.9f),
};
static_assert(IsCompleteSettingFieldList<TAASettings>(TAA_SETTINGS_FIELDS),
    "TAASettings にメンバーを足したら TAA_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief TAASettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<TAASettings> = TAA_SETTINGS_FIELDS;

/// @note MotionBlurSettings — カメラモーションブラー。映像的な動きの残像表現。
struct MotionBlurSettings {
    bool  enabled  = false;  ///< モーションブラーを有効にするか。
    float strength = 0.5f;  ///< ブラーの強さ。
    int   samples  = 8;  ///< 速度方向のサンプル数。
};

/// @brief MotionBlurSettings の項目一覧。Volume の効果 "MotionBlur" の上書きがここから動く。
inline constexpr auto MOTION_BLUR_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &MotionBlurSettings::enabled).EnablesEffect("MotionBlur"),
    VolumeField("strength", &MotionBlurSettings::strength).Within(0, 4).InEffect("MotionBlur", 0.5f),
    VolumeField("samples", &MotionBlurSettings::samples).Within(2, 32).InEffect("MotionBlur", 16),
};
static_assert(IsCompleteSettingFieldList<MotionBlurSettings>(MOTION_BLUR_SETTINGS_FIELDS),
    "MotionBlurSettings にメンバーを足したら MOTION_BLUR_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief MotionBlurSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<MotionBlurSettings> = MOTION_BLUR_SETTINGS_FIELDS;

/// @note GTAOSettings — Ground Truth AO (Horizon-Based AO)。SSAO より高品質で接触部の影が自然になる。
struct GTAOSettings {
    bool  enabled       = false;  ///< GTAO を有効にするか。
    float intensity     = 1.0f;  ///< AO の強度。
    float radius        = 1.5f;  ///< サンプリング半径 (world space)
    int   slices        = 3;  ///< 水平線探索の方向 (スライス) 数。
    int   stepsPerSlice = 4;  ///< 1 スライスあたりの探索ステップ数。
};

/// @brief GTAOSettings の項目一覧。Volume の効果 "GTAO" の上書きがここから動く。
inline constexpr auto GTAO_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &GTAOSettings::enabled).EnablesEffect("GTAO"),
    VolumeField("intensity", &GTAOSettings::intensity).Within(0, 4).InEffect("GTAO", 1.0f),
    VolumeField("radius", &GTAOSettings::radius).Within(0.1, 10).InEffect("GTAO", 1.5f),
    VolumeField("slices", &GTAOSettings::slices).Within(1, 8).InEffect("GTAO", 8),
    VolumeField("stepsPerSlice", &GTAOSettings::stepsPerSlice).Within(1, 16).InEffect("GTAO", 8),
};
static_assert(IsCompleteSettingFieldList<GTAOSettings>(GTAO_SETTINGS_FIELDS),
    "GTAOSettings にメンバーを足したら GTAO_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief GTAOSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<GTAOSettings> = GTAO_SETTINGS_FIELDS;

/// @note ContactShadowSettings — スクリーンスペースコンタクトシャドウ。
/// @note シャドウマップが捉えられない小物直下の接触影を高精度に表現する。
struct ContactShadowSettings {
    bool  enabled   = false;  ///< コンタクトシャドウを有効にするか。
    float strength  = 0.5f;  ///< 影の濃さ。
    float rayLength = 1.5f;  ///< 画面空間レイの長さ [m]。
    int   steps     = 8;  ///< レイマーチのステップ数。
    float thickness = 0.2f;  ///< 深度交差判定の厚み [m]。
};

/// @brief ContactShadowSettings の項目一覧。Volume の効果 "ContactShadow" の上書きがここから動く。
inline constexpr auto CONTACT_SHADOW_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &ContactShadowSettings::enabled).EnablesEffect("ContactShadow"),
    VolumeField("strength", &ContactShadowSettings::strength).Within(0, 1).InEffect("ContactShadow", 0.5f),
    VolumeField("rayLength", &ContactShadowSettings::rayLength).Within(0.1, 20).InEffect("ContactShadow", 1.5f),
    VolumeField("thickness", &ContactShadowSettings::thickness).Within(0.01, 2).InEffect("ContactShadow", 0.2f),
    VolumeField("steps", &ContactShadowSettings::steps).Within(4, 64).InEffect("ContactShadow", 16),
};
static_assert(IsCompleteSettingFieldList<ContactShadowSettings>(CONTACT_SHADOW_SETTINGS_FIELDS),
    "ContactShadowSettings にメンバーを足したら CONTACT_SHADOW_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief ContactShadowSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<ContactShadowSettings> = CONTACT_SHADOW_SETTINGS_FIELDS;

/// @note LensFlareSettings — スクリーンスペースレンズフレア。強いライトソースによる光学現象の表現。
struct LensFlareSettings {
    bool  enabled    = false;  ///< レンズフレアを有効にするか。
    float intensity  = 0.5f;  ///< フレアの強度。
    int   ghostCount = 4;  ///< ゴーストの数。
    float haloWidth  = 0.4f;  ///< ハローの幅。
    float distortion = 1.0f;  ///< ゴーストの歪み量。
};

/// @brief LensFlareSettings の項目一覧。Volume の効果 "LensFlare" の上書きがここから動く。
inline constexpr auto LENS_FLARE_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &LensFlareSettings::enabled).EnablesEffect("LensFlare"),
    VolumeField("intensity", &LensFlareSettings::intensity).Within(0, 4).InEffect("LensFlare", 0.5f),
    VolumeField("haloWidth", &LensFlareSettings::haloWidth).Within(0, 2).InEffect("LensFlare", 0.4f),
    VolumeField("distortion", &LensFlareSettings::distortion).Within(0, 4).InEffect("LensFlare", 1.0f),
    VolumeField("ghostCount", &LensFlareSettings::ghostCount).Within(1, 16).InEffect("LensFlare", 4),
};
static_assert(IsCompleteSettingFieldList<LensFlareSettings>(LENS_FLARE_SETTINGS_FIELDS),
    "LensFlareSettings にメンバーを足したら LENS_FLARE_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief LensFlareSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<LensFlareSettings> = LENS_FLARE_SETTINGS_FIELDS;

/// @note LUTColorGradingSettings — Renderer互換の32^3 LUTをCPU生成するカラーグレーディング設定。
/// @note 外部DDSの色空間・RGB軸順・解像度差を排除し、全プロジェクトで同じルックを再現する。
struct LUTColorGradingSettings {
    bool        enabled     = false;  ///< LUT カラーグレーディングを有効にするか。
    float       blend       = 1.0f;   ///< LUT とオリジナルのブレンド比
    float       contrast    = 0.0f;  ///< コントラスト調整量。0 で無加工。
    float       saturation  = 1.0f;  ///< 彩度の倍率。1 で無加工。
    float       hueShift    = 0.0f;  ///< 色相のずらし量。0 で無加工。
    float       temperature = 0.0f;  ///< 色温度の調整量。0 で無加工。
    float       tint        = 0.0f;  ///< 緑〜マゼンタ方向の色かぶり調整量。0 で無加工。
};

/// @brief LUTColorGradingSettings の項目一覧。Volume の効果 "LUTColorGrading" の上書きがここから動く。
inline constexpr auto LUT_COLOR_GRADING_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &LUTColorGradingSettings::enabled).EnablesEffect("LUTColorGrading"),
    VolumeField("blend", &LUTColorGradingSettings::blend).Within(0, 1).InEffect("LUTColorGrading", 1.0f),
    VolumeField("contrast", &LUTColorGradingSettings::contrast).Within(-1, 2).InEffect("LUTColorGrading", 0.0f),
    VolumeField("saturation", &LUTColorGradingSettings::saturation).Within(0, 3).InEffect("LUTColorGrading", 1.0f),
    VolumeField("hueShift", &LUTColorGradingSettings::hueShift).Within(-180, 180).InEffect("LUTColorGrading", 0.0f),
    VolumeField("temperature", &LUTColorGradingSettings::temperature).Within(-2, 2).InEffect("LUTColorGrading", 0.0f),
    VolumeField("tint", &LUTColorGradingSettings::tint).Within(-2, 2).InEffect("LUTColorGrading", 0.0f),
};
static_assert(IsCompleteSettingFieldList<LUTColorGradingSettings>(LUT_COLOR_GRADING_SETTINGS_FIELDS),
    "LUTColorGradingSettings にメンバーを足したら LUT_COLOR_GRADING_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief LUTColorGradingSettings の項目一覧を、節ごとの処理 (コピー・Reflect・Volume の上書き) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<LUTColorGradingSettings> = LUT_COLOR_GRADING_SETTINGS_FIELDS;

} // namespace fbzz::renderer
