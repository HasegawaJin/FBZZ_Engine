/// @file    Constants.hlsli
/// @brief   シェーダー共通の定数バッファ宣言。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#ifndef CONSTANTS_HLSLI
#define CONSTANTS_HLSLI

#include "Binding.hlsli"
#include "Common/CameraConstants.hlsli"
#include "Common/LightConstants.hlsli"

/// @note CameraConstants (b0) — 定義は Common/CameraConstants.hlsli が持つ。
/// @note LightConstants (b3) と点・スポット光源の構造体も Common/LightConstants.hlsli が持つ。

/// @note b1 の 2 枠目を別の意味で使いたいシェーダーは、#include より前に
/// @note FBZZ_OBJECT_CONSTANTS を定義して自前で宣言する (MaterialConstants と同じ規約)。
/// @note Velocity パスは法線を扱わないので worldInvTranspose の枠へ prevWorld を入れている。
#ifndef FBZZ_OBJECT_CONSTANTS
cbuffer ObjectConstants : register(CB_OBJECT)
{
    float4x4 world;
    float4x4 worldInvTranspose;
    /// @note x = LOD ディザのしきい値 (Rendering/LodDither.hlsli が解釈する)。
    /// @note 0 が「無効」か: この枠を書かないパスが既定値のまま素通りできるようにするため。
    /// @note 1 を無効値にすると、書き忘れたパスの絵が黙って消える。
    /// @note y = カードのワイヤー診断表示。0=無効、1=Lit、2=Unlit。
    float4   objectParams;
    /// @note rgb = 基準色に掛ける線形の倍率から 1 を引いた値。0 が「色を変えない」なので、この枠を書かないパスはそのまま素通りする。
    float4   objectTint;
};

/// @brief 描画ごとに基準色へ掛ける線形 RGB の倍率。
float3 FBZZ_ObjectTint() { return 1.0f + objectTint.rgb; }
#endif /// @note FBZZ_OBJECT_CONSTANTS

/// @note シェーダーごとに独自の MaterialConstants を宣言したい場合は
/// @note #include より前に #define FBZZ_MATERIAL_CONSTANTS を定義する。
/// @note 全パラメータが必要な PBR 系シェーダーはこのデフォルト定義を使う。
#ifndef FBZZ_MATERIAL_CONSTANTS
cbuffer MaterialConstants : register(CB_MATERIAL)
{
    float4 albedo;                /// @note RGBA ベースカラー               offset  0
    float  metallic;              /// @note 金属度 [0, 1]                   offset 16
    float  roughness;             /// @note 粗さ   [0, 1]                   offset 20
    float  normalStrength;        /// @note 法線マップ強度                   offset 24
    float  occlusionStrength;     /// @note AO 強度 [0, 1]                  offset 28
    float3 emissiveColor;         /// @note エミッシブ色 (emissiveScale と乗算) offset 32
    float  emissiveScale;         /// @note エミッシブ強度                   offset 44
    float2 uvTiling;              /// @note UV タイリング (X, Y)             offset 48
    float2 uvOffset;              /// @note UV オフセット (X, Y)             offset 56
    float  alphaCutoff;           /// @note アルファカットオフしきい値         offset 64
    float  leafWindStrength;      /// @note モデル空間のメートル。0 なら硬いジオメトリのまま。offset 68
    float  leafWindFrequency;     /// @note 角周波数 [rad/s]。offset 72
    float  leafWindRootHeight;    /// @note モデル空間のメートルで測った固定の根元の高さ。offset 76
    uint   textureMask;           /// @note テクスチャ存在フラグ (bit 0-4)    offset 80
    float3 _matPad1;              /// @note x = 表面種別の印、y = 裏面の法線の扱い (OrientSurfaceNormal)、z = 視差の深さ。offset 84
};
#endif /// @note FBZZ_MATERIAL_CONSTANTS

/// @note ShadowConstants (b4) — カスケード配列を含む定義は Common/ShadowConstants.hlsli が持つ。
/// @note Terrain / Water も同じ cbuffer を宣言する必要があり、レイアウトを 3 か所へ
/// @note 手書きしていた頃は片方だけ更新した瞬間に静かに壊れた。定義は 1 か所に集約する。
#include "Common/ShadowConstants.hlsli"

cbuffer PostProcConstants : register(CB_POSTPROC)
{
    float2 texelSize;
    float2 screenSize;
    float  exposure;
    float  time;
    float  fogDensity;
    float  bloomIntensity;
    float3 fogColor;
    float  fogFar;
    float  contrast;
    float  saturation;
    float  hueShift;
    float  temperature;
    float  tint;
    float  vignetteIntensity;
    float  vignetteSmoothness;
    float  vignetteRoundness;
    float3 vignetteColor;
    float  filmGrainIntensity;
    float  filmGrainResponse;
    float  chromaticAberration;
    float  lensDistortion;
    float  ssaoIntensity;
    float  customIntensity;
    float  customBlend;
    float2 _customPad;
    float4 customParameters;
    float  underwaterStrength;
    float  underwaterDepth;
    float2 _underwaterPad;
    float3 underwaterColor;
    float  underwaterFogDensity;
    float  sharpenStrength;
    float  sharpenRadius;
    float  dofFocusDistance;
    float  dofFocusRange;
    float  dofBlurRadius;
    float  sepiaIntensity;
    float  invertIntensity;
    float  posterizeLevels;
    float  pixelSize;
    /// @note 以下の 3 つは旧 _stylizedPad (float3)。pixelSize と同じレジスタの残りなので配置は変わらない。
    float  toneMapper;    /// @note 0 = ACES 近似、1 = PBR Neutral、2 = AgX、3 = 内村式 (ToneMap.hlsli の TONEMAPPER_*)
    float  dofAperture;   /// @note 絞り値 (F 値)。0 以下は従来の簡易ぼかし
    float  dofAutoFocus;  /// @note 0 = 固定距離、1 = 画面中央、2 = 右寄り、3 = 左寄りの最も近い面に合焦
    float  bloomThreshold;
    float  bloomSoftKnee;
    float  clarityStrength;
    float  clarityRadius;
    float  shadowLift;
    float  highlightCompression;
    float  colorFilterIntensity;
    float  stencilShadowStrength;
    float3 colorFilter;
    /// @note Option の「明るさ」。float3 colorFilter の 4 成分目にあたる空きスロットを流用するため、
    /// @note cbuffer のレイアウトは変わらない。1.0 で無加工。Composite だけが読む。
    float  userBrightness;
    /// @note 画面フェード — Composite パスの最終出力に適用する。
    float3 screenFadeColor;
    float  screenFadeAlpha;
    /// @note 大気フォグ統合 (環境システム §3-3): 0=Exponential(固定 fogColor), 1=Atmosphere(大気散乱)。
    float  fogSource;
    /// @note 放射ブラー (VFXScreenEffect)。画面中心から外へ引き伸ばす量 [0,1]。
    float  radialBlur;
    float2 _fogPad;
    /// @note 投影コースティクス改良 (Phase C-2): 水域 XZ 範囲 + 波連動。C++ PostProcCB と一致。
    float  causticsCenterX;
    float  causticsCenterZ;
    float  causticsHalfExtentX;
    float  causticsHalfExtentZ;
    float  causticsWaveAmp;
    float  causticsWaveFreq;
    float  causticsWaveSpeed;
    float  _causticsPad;
    /// @note Bloom のミップ連鎖 — texelSize は書き込み先、こちらは読み込み元。
    float2 bloomSrcTexel;
    float  bloomApplyThreshold; /// @note 1 = 輝度閾値を掛ける (連鎖の 1 段目だけ)
    float  bloomAdditive;       /// @note 1 = 書き込み先へ加算、0 = 上書き
    /// @note カスタムパスのパラメーター 4〜7 (customParameters が 0〜3)。
    /// @note 末尾か: 途中へ挿すと以降の全オフセットがずれ、この 4 コピーのうち
    /// @note 直し忘れた 1 つだけが静かに別の値を読む。
    float4 customParameters2;
    /// @note カスタムパスの «走り方» (書き手ではなくエンジンが埋める)。
    /// @note x = 入力 UV の横の倍率 (縮小後の幅 / 実寸の幅) / y = 何回目の反復 / z = 反復の総数
    /// @note w = 入力 UV の縦の倍率 (縮小後の高さ / 実寸の高さ)。縦横は別々に切り捨てられるので一致しない
    float4 customPassInfo;
    /// @note 衝撃波リング (VFXScreenEffect)。C++ PostProcCB と一致。Amplitude=0 で無効。
    float2 shockRingCenter;
    float  shockRingRadius;
    float  shockRingWidth;
    float  shockRingAmplitude;
    /// @note 有効なときだけ現在フレームのレイ反射を読む。既定の 0 では Raster と同じ結果を保つ。
    float  rayReflectionEnabled;
    /// @note Hybrid はポストプロセスの前に間接スペキュラーを解決する。0 なら Raster との互換を保つ。
    float  reflectionResolveEnabled;
    /// @note このビュー・このフレームで記録に成功した後にだけ SSR を読む。
    float  reflectionSsrEnabled;
    /// @note 水面と共有するRGB光学係数 [m^-1]。PostProcCB末尾と一致する。
    float3 underwaterAbsorption;
    float underwaterOpticalMode;
    float3 underwaterScattering;
    float underwaterPhaseG;
    float underwaterSurfaceY;
    float underwaterBottomY;
    float underwaterMaxDistance;
    float underwaterLightStrength;
    float underwaterWaveAmplitude;
    float underwaterWaveFrequency;
    float underwaterWaveSpeed;
    float underwaterDistortion;
    float2 underwaterCenter;
    float2 underwaterHalfExtent;
    float underwaterCosYaw;
    float underwaterSinYaw;
    float underwaterLightSteps;
    float underwaterLightReady;
    uint4 waterOpticalDryTiles[2];
};

/// @brief カスタムパスが入力テクスチャを引く UV。縮小して走るときの倍率を掛け、有効範囲の内側へ留める。
/// @note 縮小結果は実寸の RT の左上にしか無く、その外はクリアした 0。倍率を掛けるだけだと端のタップと
/// @note 双線形の隣が 0 を拾い、右端と下端が暗くなる。texelSize は «縮小後» の 1 画素なので半画素ぶん内側で止める。
/// @note customPassInfo を埋めないパス (x = 0) では倍率 1 として扱う。
float2 FBZZ_CustomInputUV(float2 uv)
{
    const float2 scale = customPassInfo.x > 0.0f
        ? float2(customPassInfo.x, customPassInfo.w > 0.0f ? customPassInfo.w : customPassInfo.x)
        : float2(1.0f, 1.0f);
    const float2 maxUV = scale * (1.0f - 0.5f * texelSize);
    return clamp(uv * scale, float2(0.0f, 0.0f), maxUV);
}

cbuffer AtmosphereConstants : register(CB_ATMOSPHERE)
{
    float3 rayleighScattering;
    float  mieScattering;
    float  planetRadius;
    float  atmosphereRadius;
    float  sunIntensity;
    float  mieG;
    /// @note 月 (Phase B) — C++ AtmosphereCB と一致。
    float  moonEnabled;     /// @note 0/1
    float  moonSize;
    float  moonBrightness;
    float  starBrightness;
    float3 moonColor;
    float  _moonPad1;
};

/// @note AdvancedGraphicsConstants (b8) — 定義は Common/AdvancedGraphicsConstants.hlsli が持つ。
/// @note Terrain / Water も同じ cbuffer を読む必要があり、手書きの部分コピーは
/// @note 末尾へのフィールド追加に追従できなかった。定義は 1 か所に集約する。
#include "Common/AdvancedGraphicsConstants.hlsli"

#define MAX_SKINNING_BONES 128
cbuffer SkinningConstants : register(CB_SKINNING)
{
    float4x4 boneMatrices[MAX_SKINNING_BONES];
};

#endif /// @note CONSTANTS_HLSLI
