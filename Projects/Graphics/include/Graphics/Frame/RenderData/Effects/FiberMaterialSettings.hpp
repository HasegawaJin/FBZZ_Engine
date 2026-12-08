/// @file    FiberMaterialSettings.hpp
/// @brief   繊維材質の GPU レイアウト。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
namespace fbzz::renderer {
/// @note FiberCommon.hlsli の MaterialConstants と同じ順序。色は線形 RGB。
struct FiberMaterialSettings {
    math::Vector4 m_rootColor = { 0.16f, 0.07f, 0.025f, 1.0f };  ///< 根元の色 (リニア RGBA)。
    math::Vector4 m_tipColor = { 0.65f, 0.4f, 0.18f, 1.0f };  ///< 先端の色 (リニア RGBA)。
    float m_length = 0.08f;  ///< 繊維の長さ [m]。
    float m_density = 0.85f;  ///< 繊維の密度。
    float m_thickness = 0.32f;  ///< 根元の太さ。
    float m_taper = 0.85f;  ///< 先端へ向かう細り具合。
    float m_frequency = 100.0f;  ///< 繊維の揺れの周波数。
    float m_windResponse = 0.025f;  ///< 風への応答の強さ。
    float m_maxBend = 0.04f;  ///< 曲がりの最大量。
    float m_gravityBend = 0.01f;  ///< 重力による曲がりの量。
    float m_roughness = 0.5f;  ///< ラフネス。
    float m_specular = 0.25f;  ///< 鏡面の強さ。
    float m_transmission = 0.0f;  ///< 透過の強さ。
    float m_rootOcclusion = 0.65f;  ///< 根元の遮蔽の強さ。
    /// @note 0 は繊維の異方性照明、1 は平面の Lambert 照明と裏面透過。用途ではなく照明モデルを選ぶ。
    float m_planarShading = 0.0f;
    float m_worldMapping = 0.0f;  ///< ワールド座標でテクスチャをマッピングする割合。
    float m_finWidth = 0.35f;  ///< フィン (板状ポリゴン) の幅。
    /// @note 以下の毛皮の質感は既定 0 (無効)。Inspector が欠けたキーを 0 で埋めるのと揃える。
    float m_specularShift = 0.0f;
    float m_secondarySpecular = 0.0f;  ///< 二次鏡面の強さ。
    float m_colorVariation = 0.0f;  ///< 色のばらつきの強さ。
    float m_clumping = 0.0f;  ///< 繊維が束になる (クランプする) 強さ。
    float m_clumpTwist = 0.0f;  ///< 束のねじれの量。
    /// @note fiberMask (.mat の tex5) の bindless 添字。ResolveFiberMaterial は書かず、描画側が毎フレーム書く。
    /// @see scene::ResolveFiberMaskTexture
    std::uint32_t m_maskIndex = 0xFFFFFFFFu;
    float m_padding[3]{};  ///< HLSL の定数配置に合わせる詰め物。
};
static_assert(sizeof(FiberMaterialSettings) == 128);

}
