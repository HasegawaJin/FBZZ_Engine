/// @file    AdvancedGraphicsSettings.hpp
/// @brief   追加コストの大きい描画機能 (IBL・SSR・体積光・Froxel フォグ・自動露出・TAA など) の設定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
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

/// @note SSRSettings — スクリーンスペース反射。金属・濡れた床・水面の映り込みをリアルタイムに表現。
/// @note キューブマップでは静的シーンしか反射できないが、SSR は動的オブジェクトも映せる。
struct SSRSettings {
    bool  enabled     = false;  ///< SSR を有効にするか。
    float maxDistance = 50.0f;  ///< 最大レイ距離
    float thickness   = 0.15f;  ///< 深度交差判定の厚み
    int   steps       = 32;  ///< レイマーチの最大ステップ数。
    float intensity   = 0.8f;  ///< 反射の強度。
};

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

/// @note TAASettings — テンポラルアンチエイリアシング。FXAA より大幅に高品質でサブピクセルを安定させる。
/// @note 前フレームの情報を蓄積してジャギーを消す。静止シーンはほぼ完璧になる。
struct TAASettings {
    bool  enabled  = false;  ///< TAA を有効にするか。
    float feedback = 0.9f;  ///< 前フレームブレンド比 (0=無効, 0.9=標準, 1=完全履歴)
};

/// @note MotionBlurSettings — カメラモーションブラー。映像的な動きの残像表現。
struct MotionBlurSettings {
    bool  enabled  = false;  ///< モーションブラーを有効にするか。
    float strength = 0.5f;  ///< ブラーの強さ。
    int   samples  = 8;  ///< 速度方向のサンプル数。
};

/// @note GTAOSettings — Ground Truth AO (Horizon-Based AO)。SSAO より高品質で接触部の影が自然になる。
struct GTAOSettings {
    bool  enabled       = false;  ///< GTAO を有効にするか。
    float intensity     = 1.0f;  ///< AO の強度。
    float radius        = 1.5f;  ///< サンプリング半径 (world space)
    int   slices        = 3;  ///< 水平線探索の方向 (スライス) 数。
    int   stepsPerSlice = 4;  ///< 1 スライスあたりの探索ステップ数。
};

/// @note ContactShadowSettings — スクリーンスペースコンタクトシャドウ。
/// @note シャドウマップが捉えられない小物直下の接触影を高精度に表現する。
struct ContactShadowSettings {
    bool  enabled   = false;  ///< コンタクトシャドウを有効にするか。
    float strength  = 0.5f;  ///< 影の濃さ。
    float rayLength = 1.5f;  ///< 画面空間レイの長さ [m]。
    int   steps     = 8;  ///< レイマーチのステップ数。
    float thickness = 0.2f;  ///< 深度交差判定の厚み [m]。
};

/// @note LensFlareSettings — スクリーンスペースレンズフレア。強いライトソースによる光学現象の表現。
struct LensFlareSettings {
    bool  enabled    = false;  ///< レンズフレアを有効にするか。
    float intensity  = 0.5f;  ///< フレアの強度。
    int   ghostCount = 4;  ///< ゴーストの数。
    float haloWidth  = 0.4f;  ///< ハローの幅。
    float distortion = 1.0f;  ///< ゴーストの歪み量。
};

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

/// @brief FroxelFogSettings の項目一覧。
/// @note アセット (.fzdata) の `[froxel]` 節が保存するのはグリッド寸法 (gridX / gridY / gridZ) だけ。それ以外の項目は Volume (FroxelFogOverride) が供給するので、アセットは保存もコピーもしない。
inline constexpr auto FROXEL_FOG_SETTINGS_FIELDS = std::tuple{
    VolumeField("enabled", &FroxelFogSettings::enabled),
    AssetField("gridX", &FroxelFogSettings::gridX).Within(1, MAX_SETTING_DIMENSION),
    AssetField("gridY", &FroxelFogSettings::gridY).Within(1, MAX_SETTING_DIMENSION),
    AssetField("gridZ", &FroxelFogSettings::gridZ).Within(1, MAX_SETTING_DIMENSION),
    VolumeField("nearDistance", &FroxelFogSettings::nearDistance),
    VolumeField("farDistance", &FroxelFogSettings::farDistance),
    VolumeField("density", &FroxelFogSettings::density),
    VolumeField("albedo", &FroxelFogSettings::albedo),
    VolumeField("emissive", &FroxelFogSettings::emissive),
    VolumeField("anisotropy", &FroxelFogSettings::anisotropy),
    VolumeField("heightFalloff", &FroxelFogSettings::heightFalloff),
    VolumeField("heightStart", &FroxelFogSettings::heightStart),
    VolumeField("ambient", &FroxelFogSettings::ambient),
    VolumeField("lightScattering", &FroxelFogSettings::lightScattering),
};
static_assert(IsCompleteSettingFieldList<FroxelFogSettings>(FROXEL_FOG_SETTINGS_FIELDS),
    "FroxelFogSettings にメンバーを足したら FROXEL_FOG_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief FroxelFogSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<FroxelFogSettings> = FROXEL_FOG_SETTINGS_FIELDS;

} // namespace fbzz::renderer
