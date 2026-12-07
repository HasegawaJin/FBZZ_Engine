/// @file    WaterConstantsCB.hpp
/// @brief   水面の定数バッファ (WaterCB・WaterEffectParams) と頂点。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstdint>


namespace fbzz::renderer {


/// @note WaterVertex — Assets/Shaders/Water/Water.hlsl の WaterVSInput と一致する頂点。
struct WaterVertex {
    math::Vector3 position;
    math::Vector2 uv;
    /// @note x=スプラインの水深 [m]、yz=ワールド XZ 流速 [m/s]、w=スプライン頂点なら 1。
    math::Vector4 splineData{};
    /// @note 三角形のプロファイル添字 3 個を詰めた値を 2 組と、頂点番号に 1 を足した値、供給元の重みを保持する。
    math::Vector4 zoneMaterial{};
    math::Vector2 riverTravelTimes{}; ///< 基本波と短波帯の符号付き伝播時間 [s]。
};
static_assert(sizeof(WaterVertex) == 60, "WaterVertex size mismatch");

/// @note WaterCB — Water シェーダーの b1。
/// @note LAYOUT: Assets/Shaders/Water/Water.hlsl の WaterCB と完全に一致させること。
struct WaterMaterialBlendTarget {
    math::Vector4 shallowColorDepth{};
    math::Vector4 deepColorDepth{};
    math::Vector4 surface{};
    math::Vector4 normalReflectionRefraction{};
    math::Vector4 detail{};
    math::Vector4 foam{};
    math::Vector4 crestFoam{};
    math::Vector4 foamColorRoughness{};
    math::Vector4 absorptionPhase{};
    math::Vector4 scatteringMode{};
    math::Vector4 sss{};
    math::Vector4 effects{};
    math::Vector4 skyTint{};
    math::Vector4 rippleColor{};
};
static_assert(sizeof(WaterMaterialBlendTarget) == 224);

inline constexpr uint32_t WATER_RIVER_WAVE_ROCK_COUNT = 8;

struct WaterCB {
    math::Matrix4 worldMatrix; ///< モデルのローカル座標からワールド座標への変換行列。
    math::Matrix4 wvpMatrix; ///< ローカル座標を描画先のクリップ座標に変換する合成行列。
    math::Vector4 shallowColorDepth;
    math::Vector4 deepColorDepth;
    math::Vector4 surfaceParams;
    math::Vector4 normalParams;
    math::Vector4 timeParams;
    math::Vector4 foamParams;
    math::Vector4 refractionFlowParams;
    math::Vector4 waveDir[16];
    math::Vector4 waveParams[16];
    math::Vector4 detailParams;
    math::Vector4 sssParams;
    math::Vector4 reflectParams;
    math::Vector4 flowParams;
    /// @note x=方向広がり [0,1]、y=有効な流れの本数、zw=描画ビューが求めた集中格子のローカル中心。
    math::Vector4 waveShapeParams;
    /// @note 流れの場が水面へ出す形。xy = 中心のワールド XZ [m], z = 影響半径 [m], w = 変位 [m] (符号つき)。
    /// @note 本数は waveShapeParams.y が持つ。
    math::Vector4 surfaceFlowA[8];
    /// @note x = 流速 [m/s] (Vortex は回る向きの符号つき), y = 距離減衰の指数, z = 型 (FlowFieldType),
    /// @note w = 質感へ回す強さ [0,1]。
    math::Vector4 surfaceFlowB[8];
    /// @note xy = Uniform の XZ 向き (正規化), z = 速度場アトラスのタイル番号 (-1 で無効),
    /// @note w = 焼いた値の復号係数 (maxMagnitude)。
    math::Vector4 surfaceFlowC[8];
    /// @note Baked の逆回転クォータニオン (x, y, z, w)。
    math::Vector4 surfaceFlowD[8];
    /// @note xyz = Baked の箱の半径 [m], w = 水面の基準面 Y − 場の中心 Y [m]。
    math::Vector4 surfaceFlowE[8];
    /// @note x=近景格子の有効フラグ、y=近景の頂点間隔 [m]、zw=元格子の X/Z 分割数。
    math::Vector4 gridParams;
    /// @note xy/zw は水域全体に対するパッチの UV 最小/最大。patchCellSize.z=0 は旧格子。
    math::Vector4 patchRect{};
    math::Vector4 patchCellSize{};
    /// @note MIN_X/MAX_X/MIN_Z/MAX_Z の世界セル幅。角は incident patch の最大幅を使う。
    math::Vector4 patchEdgeCellSize[4]{};
    math::Vector4 patchCornerCellSize[4]{};
    /// @note x/y=正の波高比による白波の開始/遷移幅、z=強度、w=泡の減衰時間 [s]。
    math::Vector4 crestFoamParams{};
    /// @note xyz=泡の線形アルベド、w=泡の粗さ。
    math::Vector4 foamColorRoughness{};
    /// @note x=Horizon 有効、y=Horizon パッチ、z=局所波紋の減衰距離 [m]、w=媒体 owner ID。
    math::Vector4 farOceanParams{};
    /// @note x=地形情報有効、y=符号付き水深の復号範囲 [m]、zw=情報テクスチャの寸法。
    math::Vector4 terrainInfoParams{};
    /// @note 16基波の初期位相 [rad]。各Vector4に4基波を格納する。
    math::Vector4 wavePhasePacked[4]{};
    /// @note x=有効基波数、yz=さざ波の方向上書き (0 で基流)、w=明示count。
    math::Vector4 waveControls{};
    math::Vector4 absorptionCoefficients{};
    math::Vector4 scatteringCoefficients{};
    /// @note x=係数光学有効、y=Henyey–Greenstein非対称係数。
    math::Vector4 opticalParams{};
    math::Vector4 patchMorphView{};
    math::Vector4 patchMorphForward{};
    math::Vector4 patchMorphMetric{};
    math::Vector4 patchMorphParams{};
    math::Vector4 patchMorphCellSize{};
    /// @note x=浅水波の減衰開始深度 [m]、y=水深場有効、z=範囲外フェード幅 [m]、w=矩形水域の基流の符号付き速度 [m/s]。
    math::Vector4 waveDepthParams{};
    /// @note xy=パッチ全域の local XZ 最小値、zw=local 寸法。0 寸法は従来の有限矩形。
    math::Vector4 horizonPatchDomain{};
    /// @note xy=Terrain 域の中心、zw=寸法。Water 軸へ投影した world m。0 寸法は著者設定の矩形。
    math::Vector4 terrainDomain{};
    /// @note 河口の xy はワールド XZ、z はブレンド半径 [m]、w は接続先の海面高 [m]。半径が 0 なら無効。
    math::Vector4 riverHorizonCaps[2]{};
    /// @note xy はワールド XZ、z は平坦部の半径 [m]、w は外側の減衰半径 [m]。先頭要素の w が負なら水面全体を固定する。
    std::array<math::Vector4, 4> waterfallSeams{};
    /// @note xy は端点の XZ、zw は両端で共通の平坦部と減衰範囲の半径 [m]。
    math::Vector4 materialBlendMouth{};
    std::array<math::Vector4, 4> horizonWaveSeams{};
    math::Vector4 horizonLinkedRiverMedia{};
    WaterMaterialBlendTarget materialBlendTarget{};
    /// @note x は基本波の周期 [s]、y は詰め込んだ岩の個数、zw は基本波と短波の代表波長 [m]。
    math::Vector4 riverWaveParams{};
    /// @note 2 行 1 組で、先頭行は中心 XYZ と半径 [m]、次の行の x は高さの半分 [m]。
    std::array<math::Vector4, 2u * WATER_RIVER_WAVE_ROCK_COUNT> riverWaveRocks{};
};
static_assert(sizeof(WaterCB) == 2656, "WaterCB size mismatch");

/// @note WaterEffectParams — Water.hlsl の MaterialConstants (b2) の C++ ミラー。
struct WaterEffectParams {
    float rimGlowStrength    = 0.40f; ///< 水面の縁を明るく見せる効果の強さ。
    float minShallowAlpha    = 0.65f; ///< 浅瀬を合成するときの不透明度の下限。
    float specularStrength   = 0.75f; ///< 水面に出る鏡面ハイライトの強さ。
    /// @note 旧 specularExponent。ハイライトの鋭さは smoothness から導出するため廃止した枠。
    float _pad0              = 0.0f;
    float skyReflectTint[3]  = { 0.45f, 0.82f, 1.0f }; ///< 空の反射光に掛ける RGB 色。
    /// @note 旧 envMapBlend。空反射の混合率は skyReflection が持つため廃止した枠。
    float _pad1              = 0.0f;
    float rippleRingColor[3] = { 0.88f, 0.97f, 1.0f }; ///< 波紋の輪に使う RGB 色。
    float rippleRingStrength = 0.72f; ///< 波紋の輪を水面に重ねる強さ。
};
static_assert(sizeof(WaterEffectParams) == 48, "WaterEffectParams layout mismatch with MaterialConstants");

}
