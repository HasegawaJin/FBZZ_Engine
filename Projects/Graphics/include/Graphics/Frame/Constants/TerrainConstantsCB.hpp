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
    std::uint32_t layerCount       = 0;
    std::uint32_t splatColumns     = 1;
    std::uint32_t splatRows        = 1;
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
    std::uint32_t diffuseIndex     = 0;
    std::uint32_t normalIndex      = 0;
    std::uint32_t aoRoughnessIndex = 0;
    std::uint32_t heightIndex      = 0;
    float tilingX            = 8.0f;
    float tilingZ            = 8.0f;
    float normalStrength     = 1.0f;
    float roughness          = 0.8f;
    float ambientOcclusion   = 1.0f;
    float hasAoRoughness     = 0.0f;
    float hasHeight          = 0.0f;
    float heightBlend        = 0.0f;
    float autoMinHeight      = -10000.0f;
    float autoMaxHeight      = 10000.0f;
    float autoHeightFade     = 1.0f;
    float autoBlendEnabled   = 0.0f;
    float autoMinSlope       = 0.0f;
    float autoMaxSlope       = 1.0f;
    float autoSlopeFade      = 0.1f;
    float autoBlendStrength  = 1.0f;
    float triplanar          = 0.0f;
    float triplanarSharpness = 4.0f;
    float macroScale         = 0.1f;
    float macroStrength      = 0.0f;
};
static_assert(sizeof(TerrainLayerGpu) == 96, "TerrainLayerGpu size mismatch");

}
