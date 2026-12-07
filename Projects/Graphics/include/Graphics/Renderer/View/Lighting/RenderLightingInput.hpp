/// @file    RenderLightingInput.hpp
/// @brief   ライト・影・Cookie の抽出入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Pipeline/Resources/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Renderer/View/Lighting/LightSystem.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <vector>
#include <Graphics/RayTracing/Scene/RayLightInput.hpp>
#include <array>
namespace fbzz::renderer {
inline constexpr int STENCIL_SHADOW_INDEX = -2; ///< アトラスの代わりにステンシルで評価する点光源。
inline constexpr uint32_t PUNCTUAL_SHADOW_TILES_PER_SIDE = 4; ///< 局所光源の影アトラスの一辺に並ぶタイル数。
static_assert(PUNCTUAL_SHADOW_TILES_PER_SIDE * PUNCTUAL_SHADOW_TILES_PER_SIDE == kMaxPunctualShadows);

/// @brief 一つのビューで直前に選ばれた固定 Spot の物理タイルを保持する。
struct PunctualShadowTileHistory {
    uint64_t sceneGeneration = 0; ///< ライトの識別子が属するシーン世代。
    std::array<uint64_t, kMaxPunctualShadows> cachedSpotOwners{}; ///< 物理タイル順のライト識別子。0 は未使用。
};

struct RenderLightingInput {
    math::Vector4 stencilLight{}; ///< xyz はワールド光源位置、w は影の強さ。0 で無効。
    float stencilLightRange = 0.0f; ///< この点光源の影を計算する半径 [m]。
    renderer::LightConstantsCB lightData;
    /// @note punctualLights は b3 の固定長配列 (点 8 / スポット 4) と並行して構築される。
    /// @note b3 は 20 以上のシェーダーが directional・ambient を読むために使っているので消せない。
    /// @note 点光源とスポットだけをこちらへ逃がし、対応済みのパスから順に切り替える。
    std::vector<PunctualLightGPU> punctualLights;
    ClusterLightMode              clusterLightMode = ClusterLightMode::Legacy;
    bool                          clusterDebugHeatmap = false;
    math::Matrix4               lightVP;
    math::Matrix4               lightView;
    math::Vector3               lightEyePos;
    float                       shadowBiasNDC  = 0.0f;
    float                       shadowStrength = 1.0f;  ///< LightComponent から流れてくる影の濃さ
    ShadowCascade               shadowCascades[renderer::kMaxShadowCascades];
    /// @note 有効なのは先頭 shadowCascadeCount 本。1 のときは従来の単一シャドウマップと等価
    /// @note (カスケード 0 がアトラス全面を占める) なので、パス側に分岐は要らない。
    int                         shadowCascadeCount = 1;
    PunctualShadowView          punctualShadowViews[kMaxPunctualShadows];
    /// @note 有効なのは先頭 punctualShadowViewCount 枚。Spot / Area は 1 枚、
    /// @note Point / Sphere / Tube は論理配列で連続する 6 面を占める。物理タイル座標は各要素が持つ。
    /// @note 0 のとき ShadowPass はアトラスをクリアするだけで戻る。
    int                         punctualShadowViewCount = 0;
    uint32_t                    punctualShadowResolution = 0;
    int legacyShadowSlots[kMaxLegacyPunctualLights] =
        { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    int legacyCookieSlots[kMaxLegacyPunctualLights] =
        { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    LightCookieView             lightCookieViews[kMaxLightCookies];
    /// @note 有効なのは先頭 lightCookieViewCount 枚。LightCookiePass が焼き、
    /// @note GeometryPassHelpers が PunctualShadowConstantsCB へ転送する。
    int                         lightCookieViewCount = 0;
    PunctualLightGPU            legacyShapedLights[kMaxLegacyShapedLights];
    int                         legacyShapedLightCount = 0;
    float                       legacySourceRadius[kMaxLegacyPunctualLights] = {};
    float                       cloudShadowStrength = 0.0f; ///< 0=無効
    float                       cloudShadowCoverage = 0.5f;
    float                       cloudShadowScale    = 0.02f;
    float                       cloudShadowSpeed    = 1.0f;
    float                       cloudShadowWindX    = 1.0f;
    float                       cloudShadowWindZ    = 0.3f;
    float                       cloudShadowTime     = 0.0f; ///< RenderSystem が Time::time を設定
    /// @note Raster の上限と atlas 準備状態に依存しない全光源。false は供給の完全性を証明できない。
    std::vector<RayLightInput> rayLights;
    bool rayLightsComplete = false;
};
}
