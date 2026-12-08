/// @file    WaterConstantsCB.hpp
/// @brief   水面の定数バッファ (WaterCB・WaterEffectParams)。頂点 (WaterVertex) は RHI/Geometry/WaterVertex.hpp。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Geometry/WaterVertex.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstdint>


namespace fbzz::renderer {


/// @brief 別の水域の質感へ混合するときの混合先パラメーター。WaterCB の materialBlendTarget に入る。
/// @note LAYOUT: Assets/Shaders/Water/WaterSurface.hlsli の WaterMaterialBlendTarget と完全に一致させること。
struct WaterMaterialBlendTarget {
    math::Vector4 shallowColorDepth{};  ///< 浅瀬の色 (rgb) と浅瀬深度 (a)。
    math::Vector4 deepColorDepth{};  ///< 深部の色 (rgb) と深部深度 (a)。
    math::Vector4 surface{};  ///< 水面の不透明度・反射率・フレネルの bias と power。
    math::Vector4 normalReflectionRefraction{};  ///< x=法線の強さ、y=空反射の混合率、z=屈折の強さ。
    math::Vector4 detail{};  ///< x=ディテールのスケール、y=速さ、z=強さ、w=滑らかさ。
    math::Vector4 foam{};  ///< 泡の閾値・フェード・強さ・ノイズスケール。
    math::Vector4 crestFoam{};  ///< 波頭の泡の開始・幅・強度・履歴の減衰時間 [s]。
    math::Vector4 foamColorRoughness{};  ///< 泡の線形アルベド (rgb) と粗さ (a)。
    math::Vector4 absorptionPhase{};  ///< xyz=吸収係数、w=Henyey–Greenstein 位相の非対称係数。
    math::Vector4 scatteringMode{};  ///< xyz=散乱係数、w=係数による光学計算の有効フラグ。
    math::Vector4 sss{};  ///< 透過光 (SSS) の色 (rgb) と強度 (a)。
    math::Vector4 effects{};  ///< x=縁の発光、y=浅瀬の不透明度の下限、z=鏡面の強さ、w=波紋の輪の強さ。
    math::Vector4 skyTint{};  ///< 空の反射光に掛ける色。
    math::Vector4 rippleColor{};  ///< 波紋の輪に使う色。
};
static_assert(sizeof(WaterMaterialBlendTarget) == 224);

inline constexpr uint32_t WATER_RIVER_WAVE_ROCK_COUNT = 8;

/// @brief Water シェーダーの定数バッファー (b1 = CB_WATER_SLOT)。
/// @note LAYOUT: Assets/Shaders/Water/WaterSurface.hlsli の cbuffer WaterCB と完全に一致させること。
struct WaterCB {
    math::Matrix4 worldMatrix; ///< モデルのローカル座標からワールド座標への変換行列。
    math::Matrix4 wvpMatrix; ///< ローカル座標を描画先のクリップ座標に変換する合成行列。
    math::Vector4 shallowColorDepth;  ///< 浅瀬の色 (xyz) と浅瀬深度 (w)。
    math::Vector4 deepColorDepth;  ///< 深部の色 (xyz) と深部深度 (w)。
    math::Vector4 surfaceParams;  ///< x=不透明度、y=反射率、z=フレネル bias、w=フレネル power。
    math::Vector4 normalParams;  ///< xy=水面のワールド実寸 [m]、z=さざ波タイルの勾配復号係数、w=法線の強さ。
    math::Vector4 timeParams;  ///< xy=頂点グリッド 1 セルの実寸 [m]、z=1/タイルのセル数、w=時刻。
    math::Vector4 foamParams;  ///< x=泡の閾値、y=フェード、z=強さ、w=泡ノイズのスケール。
    math::Vector4 refractionFlowParams;  ///< x=屈折の強さ、y=流れの速さ、zw=外周フェード幅 (UV 単位、0 で無効)。
    math::Vector4 waveDir[16];  ///< 各基波の xy=進行方向、z=急峻さ、w=有効フラグ。
    math::Vector4 waveParams[16];  ///< 各基波の x=振幅、y=波長、z=角周波数 ω、w=波数 k。
    math::Vector4 detailParams;  ///< x=ディテールのスケール、y=速さ、z=強さ、w=滑らかさ。
    math::Vector4 sssParams;  ///< xyz=透過光 (SSS) の色、w=強度。
    math::Vector4 reflectParams;  ///< x=空反射の混合率 (0 で無効)、y=波の群の深さ、z=水面基準 Y、w=波高合計。
    math::Vector4 flowParams;  ///< xy=流れ方向 (正規化)、z=さざ波の異方比、w=うねり追従ワープ幅 [m]。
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
    /// @note xy/zw は水域全体に対するパッチの UV 最小/最大。patchCellSize.z=0 は共有パッチを使わない描画 (z=2 は束ねたインスタンス描画)。
    math::Vector4 patchRect{};
    math::Vector4 patchCellSize{};  ///< xy=ワールド空間のセル幅 [m]、z=共有パッチの有効フラグ、w=分割数。
    /// @note MIN_X/MAX_X/MIN_Z/MAX_Z の世界セル幅。角は incident patch の最大幅を使う。
    math::Vector4 patchEdgeCellSize[4]{};
    math::Vector4 patchCornerCellSize[4]{};  ///< 4 つの角のワールドセル幅。角は接するパッチの最大幅を使う。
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
    math::Vector4 absorptionCoefficients{};  ///< xyz=吸収係数 (媒体の光学パラメーター)。
    math::Vector4 scatteringCoefficients{};  ///< xyz=散乱係数 (媒体の光学パラメーター)。
    /// @note x=係数光学有効、y=Henyey–Greenstein非対称係数。
    math::Vector4 opticalParams{};
    math::Vector4 patchMorphView{};  ///< xyz=モーフ判定に使うカメラ位置、w=投影スケール [pixel]。
    math::Vector4 patchMorphForward{};  ///< xyz=カメラ前方、w=正射影なら 1。
    math::Vector4 patchMorphMetric{};  ///< x=最小投影距離、y=目標セルの画面サイズ [pixel]、z=近景距離、w=近景セル幅。
    math::Vector4 patchMorphParams{};  ///< x=モーフ有効、y=遷移幅、z=パッチの分割深さ、w=モーフ軸マスク。
    math::Vector4 patchMorphCellSize{};  ///< xy=モーフ先のセル幅。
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
    std::array<math::Vector4, 4> horizonWaveSeams{};  ///< Horizon と接続する海面の継ぎ目 (xy=ワールド XZ、zw=平坦部と減衰の半径 [m])。
    math::Vector4 horizonLinkedRiverMedia{};  ///< Horizon に連結した河川の媒体情報。
    WaterMaterialBlendTarget materialBlendTarget{};  ///< 別の水域の質感へ混合するときの混合先パラメーター。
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
    /// @note 16 バイト境界合わせの詰め物 (HLSL の _pad0)。ハイライトの鋭さは smoothness から導出する。
    float _pad0              = 0.0f;
    float skyReflectTint[3]  = { 0.45f, 0.82f, 1.0f }; ///< 空の反射光に掛ける RGB 色。
    /// @note 16 バイト境界合わせの詰め物 (HLSL の _pad1)。空反射の混合率は skyReflection が持つ。
    float _pad1              = 0.0f;
    float rippleRingColor[3] = { 0.88f, 0.97f, 1.0f }; ///< 波紋の輪に使う RGB 色。
    float rippleRingStrength = 0.72f; ///< 波紋の輪を水面に重ねる強さ。
};
static_assert(sizeof(WaterEffectParams) == 48, "WaterEffectParams layout mismatch with MaterialConstants");

}
