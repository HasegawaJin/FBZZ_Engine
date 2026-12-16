/// @file    RenderLightingInput.hpp
/// @brief   ライト・影・Cookie の抽出入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/LightConstantsCB.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <vector>
#include <Graphics/RHI/Materials/RenderExtensionPayloads.hpp>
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
    renderer::LightConstantsCB lightData;  ///< 定数バッファへ送るライトデータ。
    /// @note punctualLights は b3 の固定長配列 (点 8 / スポット 4) と並行して構築される。
    /// @note b3 は 20 以上のシェーダーが directional・ambient を読むために使っているので消せない。
    /// @note 点光源とスポットだけをこちらへ逃がし、対応済みのパスから順に切り替える。
    std::vector<PunctualLightGPU> punctualLights;
    ClusterLightMode              clusterLightMode = ClusterLightMode::Legacy;  ///< クラスタードライティングの経路。
    bool                          clusterDebugHeatmap = false;  ///< クラスタごとのライト数をヒートマップ表示するか。
    math::Matrix4               lightVP;  ///< ライト視点の射影行列。
    math::Matrix4               lightView;  ///< ライト視点のビュー行列。
    math::Vector3               lightEyePos;  ///< ライト視点の位置 (ワールド空間 [m])。
    float                       shadowBiasNDC  = 0.0f;  ///< 影の NDC 深度バイアス。
    float                       shadowStrength = 1.0f;  ///< LightComponent から流れてくる影の濃さ
    ShadowCascade               shadowCascades[renderer::kMaxShadowCascades];  ///< カスケード影の各カスケード。
    /// @note 有効なのは先頭 shadowCascadeCount 本。1 のときは従来の単一シャドウマップと等価
    /// @note (カスケード 0 がアトラス全面を占める) なので、パス側に分岐は要らない。
    int                         shadowCascadeCount = 1;
    PunctualShadowView          punctualShadowViews[kMaxPunctualShadows];  ///< 点光源・スポットの影ビュー。
    /// @note 有効なのは先頭 punctualShadowViewCount 枚。Spot / Area は 1 枚、
    /// @note Point / Sphere / Tube は論理配列で連続する 6 面を占める。物理タイル座標は各要素が持つ。
    /// @note 0 のとき ShadowPass はアトラスをクリアするだけで戻る。
    int                         punctualShadowViewCount = 0;
    uint32_t                    punctualShadowResolution = 0;  ///< 点光源・スポットの影タイルの解像度 [px]。
    /// @note 点光源・スポットごとの影スロット番号 (-1 は影なし)。
    int legacyShadowSlots[kMaxLegacyPunctualLights] =
        { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    /// @note 点光源・スポットごとの Cookie スロット番号 (-1 は Cookie なし)。
    int legacyCookieSlots[kMaxLegacyPunctualLights] =
        { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    LightCookieView             lightCookieViews[kMaxLightCookies];  ///< Cookie アトラスの各タイルの描画情報。
    /// @note 有効なのは先頭 lightCookieViewCount 枚。LightCookiePass が焼き、
    /// @note GeometryPassHelpers が PunctualShadowConstantsCB へ転送する。
    int                         lightCookieViewCount = 0;
    PunctualLightGPU            legacyShapedLights[kMaxLegacyShapedLights];  ///< レガシー経路用の、大きさを持つ光源の実体。
    int                         legacyShapedLightCount = 0;  ///< legacyShapedLights の有効な数。
    float                       legacySourceRadius[kMaxLegacyPunctualLights] = {};  ///< レガシー経路の光源ごとの光源半径。
    float                       cloudShadowStrength = 0.0f; ///< 0=無効
    float                       cloudShadowCoverage = 0.5f;  ///< 雲影の被覆率。
    float                       cloudShadowScale    = 0.02f;  ///< 雲影パターンの空間スケール。
    float                       cloudShadowSpeed    = 1.0f;  ///< 雲影パターンが流れる速さ。
    float                       cloudShadowWindX    = 1.0f;  ///< 雲影パターンの風向き X 成分。
    float                       cloudShadowWindZ    = 0.3f;  ///< 雲影パターンの風向き Z 成分。
    float                       cloudShadowTime     = 0.0f; ///< RenderSystem が Time::time を設定
    /// @note 拡張 (レイトレーシングなど) が抽出した光源入力。拡張を登録していなければ空。通常経路は読まない。
    RenderExtensionPayloads extensionPayloads;
};
}
