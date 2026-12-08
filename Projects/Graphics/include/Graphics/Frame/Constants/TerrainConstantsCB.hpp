/// @file    TerrainConstantsCB.hpp
/// @brief   地形の定数バッファ (TerrainObjectCB) と層ごとの GPU パラメーター。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @brief Terrain シェーダーの b1。
/// @note LAYOUT: Assets/Shaders/Terrain/TerrainSurface.hlsli の TerrainCB と完全に一致させること。
/// @note 層ごとの値は StructuredBuffer (TerrainLayerGpu) へ移した。CB の固定長配列では層数に上限が残る。
/// @see Docs/design/terrain-layers.md
struct TerrainObjectCB {
    math::Matrix4 worldMatrix; ///< モデルのローカル座標からワールド座標への変換行列。
    math::Matrix4 wvpMatrix; ///< ローカル座標を描画先のクリップ座標に変換する合成行列。
    /// @brief 天候 (x=wetness, y=darkening, z=puddleAmount) と材質 LOD の到達距離 (w, world m, 0 で無効)。
    /// @note 地形シェーダーは b1 を TerrainCB に使うため b8 を宣言できず、値はここで手渡す。
    math::Vector4 weather;
    /// @brief x=ローカル幅 X [m], y=ローカル奥行 Z [m], z=heightBlendDepth, w=自動ブレンドを持つ層があるか (0/1)。
    math::Vector4 terrainParams;
    std::uint32_t layerBufferIndex = 0xFFFFFFFFu; ///< TerrainLayerGpu 配列の bindless 添字
    std::uint32_t layerCount       = 0;  ///< 有効な地形層の数。
    std::uint32_t splatColumns     = 1;  ///< スプラットマップの列数。
    std::uint32_t splatRows        = 1;  ///< スプラットマップの行数。
    /// @note 非一様スケールと親からの shear に対応する法線の変換。
    math::Matrix4 worldInvTranspose = math::Matrix4::Identity(); ///< 非一様スケールを含むワールド変換に合わせて法線を変換する逆転置行列。
    math::Vector4 grassGroundColor{}; ///< RGB は線形、W は地表に混ぜる強度。
    math::Vector4 grassGroundLod{}; ///< 開始距離と最大寄与距離 [world m]、塗り層番号、層しきい値。
    math::Vector4 grassGroundWaterClip{}; ///< x は最低の world Y [m]、y は Horizon によるクリップの有効フラグ。
};
static_assert(sizeof(TerrainObjectCB) == 288, "TerrainObjectCB size mismatch");

/// @brief 地形 1 層ぶんの GPU パラメーター (StructuredBuffer の 1 要素)。
/// @note LAYOUT: TerrainSurface.hlsli の TerrainLayer と一致させること。テクスチャ添字に無効値を入れない。
struct TerrainLayerGpu {
    std::uint32_t diffuseIndex     = 0;  ///< ディフューズテクスチャの bindless 添字。
    std::uint32_t normalIndex      = 0;  ///< 法線テクスチャの bindless 添字。
    std::uint32_t aoRoughnessIndex = 0;  ///< AO・ラフネステクスチャの bindless 添字。
    std::uint32_t heightIndex      = 0;  ///< 高さテクスチャの bindless 添字。
    float tilingX            = 8.0f;  ///< X 方向のタイリング回数。
    float tilingZ            = 8.0f;  ///< Z 方向のタイリング回数。
    float normalStrength     = 1.0f;  ///< 法線マップの強さ。
    float roughness          = 0.8f;  ///< AO・ラフネスのテクスチャが無いときに使うラフネス。
    float ambientOcclusion   = 1.0f;  ///< AO・ラフネスのテクスチャが無いときに使う AO。
    float hasAoRoughness     = 0.0f;  ///< AO・ラフネステクスチャを持つなら 1、無ければ 0。
    float hasHeight          = 0.0f;  ///< 高さテクスチャを持つなら 1、無ければ 0。
    float heightBlend        = 0.0f;  ///< 高さに基づく層間ブレンドの強さ。
    float autoMinHeight      = -10000.0f;  ///< 自動ブレンドが効く最小高度 [m]。
    float autoMaxHeight      = 10000.0f;  ///< 自動ブレンドが効く最大高度 [m]。
    float autoHeightFade     = 1.0f;  ///< 高度の境界でフェードする幅。
    float autoBlendEnabled   = 0.0f;  ///< この層が自動ブレンドを持つなら 1、持たなければ 0。
    float autoMinSlope       = 0.0f;  ///< 自動ブレンドが効く最小傾斜。
    float autoMaxSlope       = 1.0f;  ///< 自動ブレンドが効く最大傾斜。
    float autoSlopeFade      = 0.1f;  ///< 傾斜の境界でフェードする幅。
    float autoBlendStrength  = 1.0f;  ///< 自動ブレンドの重みの強さ。
    float triplanar          = 0.0f;  ///< トライプラナー投影を使うなら 1、使わなければ 0。
    float triplanarSharpness = 4.0f;  ///< トライプラナー投影の軸ブレンドの鋭さ。
    float macroScale         = 0.1f;  ///< 遠景の大きな模様 (マクロ) のタイリングスケール。
    float macroStrength      = 0.0f;  ///< マクロ模様を重ねる強さ。
};
static_assert(sizeof(TerrainLayerGpu) == 96, "TerrainLayerGpu size mismatch");

}
