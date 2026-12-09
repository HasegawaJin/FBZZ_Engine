/// @file    WaterDepthField.hpp
/// @brief   Terrain 深度から作る不変の浅水波減衰 snapshot。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::scene {
class Scene;
struct Transform;
struct WaterComponent;
struct WaterTerrainInfoAtlas;

/// @brief 水域 UV と world XZ を結ぶ値だけの写像。
struct WaterDepthWorldMapping {
    math::Vector3 worldPosition = math::Vector3::ZERO; ///< 水域原点のワールド位置 [m]。
    math::Quaternion worldToLocalRotation = math::Quaternion::Identity(); ///< ワールドから水域ローカルへの回転。
    float signedScaleX = 1.0f; ///< 水域ローカル X 軸の符号付きスケール。負なら反転する。
    float signedScaleZ = 1.0f; ///< 水域ローカル Z 軸の符号付きスケール。負なら反転する。
    float extentX = 1.0f; ///< 水域の X 方向の寸法 [ローカル m]。
    float extentZ = 1.0f; ///< 水域の Z 方向の寸法 [ローカル m]。
};

/// @brief 4 texel の復号後係数と world XZ 勾配。
struct WaterDepthSample {
    float factor = 1.0f; ///< 水深から求めた減衰係数 (0..1)。
    math::Vector2 gradient = math::Vector2::ZERO; ///< 係数の world XZ 方向の勾配 [1/m]。
};

enum class WaterDepthAxis { HORIZONTAL, VERTICAL };

/// @brief Scene・Terrain・RHI を参照しない RGBA8 水深 snapshot。
struct WaterDepthField {
    uint32_t width = 0; ///< テクスチャの幅 [texel]。
    uint32_t height = 0; ///< テクスチャの高さ [texel]。
    float depthRange = 0.0f; ///< 水深を符号化した範囲 [world m]。
    float attenuationDepth = 0.0f; ///< 光の減衰を測る水深 [world m]。
    float outsideFadeWidth = 1.0f; ///< 水域の外はこの距離 [world m] で境界係数から1へ滑らかに戻す。
    uint64_t signature = 0; ///< 内容の識別用ハッシュ。
    float maximumAttenuationGradient = 0.0f; ///< 減衰係数の勾配の最大値 [1/m]。
    WaterDepthWorldMapping mapping; ///< テクスチャと world XZ の写像。
    std::vector<uint8_t> rgba; ///< RGBA8 の texel 列 (行優先)。
    math::Vector4 domain{}; ///< 水域の中心と寸法。xy が中心、zw が寸法 (world m)。
};

/// @brief 地形水深アトラスから、水面の減衰と水深照会に使うスナップショットを構築する。
/// @param[in] atlas 水域に対応する RGBA8 の地形水深アトラス。
/// @param[in] water 減衰深度と水面の形状を取得する水域。
/// @param[in] transform 水域のローカル空間をワールド空間へ変換する姿勢。
/// @param[out] out 検証した深度フィールド。失敗時は変更しない。
/// @param[in] view 水面設定と形状を読むときの参照先。
FBZZ_ENGINE_API bool TryBuildWaterDepthField(const WaterTerrainInfoAtlas& atlas, const WaterComponent& water,
    const Transform& transform, WaterDepthField& out,
    WaterSurfaceReadView view = WaterSurfaceReadView::LIVE_QUERY);

/// @return world XZ の bilinear attenuation factor と解析勾配。失敗時は out 未変更。
FBZZ_ENGINE_API bool TrySampleWaterDepthField(const WaterDepthField& field, math::Vector2 worldXZ, WaterDepthSample& out);

/// @note Horizon の垂直係数は基準水面より上の低い岸でも波高を残す。水平係数は逆写像用。
FBZZ_ENGINE_API bool TrySampleWaterDepthField(const WaterDepthField& field, math::Vector2 worldXZ,
    WaterDepthSample& out, WaterDepthAxis axis);

/// @return 有効な Terrain の基準水深 [world m]。底が不明なら false、out 未変更。
/// @note WaterMediumAtlas と同じ有効 texel の重みで、変位後の world XZ を照会する。
FBZZ_ENGINE_API bool TrySampleWaterTerrainColumn(const WaterDepthField& field, math::Vector2 worldXZ, float& out);

/// @note 物理snapshotと描画なし照会のために、現在のSceneの全Waterへ不変fieldを準備する。
FBZZ_ENGINE_API void PrepareWaterDepthFields(Scene& scene,
    WaterSurfaceReadView view = WaterSurfaceReadView::LIVE_QUERY);
} // namespace fbzz::scene

