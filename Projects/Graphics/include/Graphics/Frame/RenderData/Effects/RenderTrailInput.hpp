/// @file    RenderTrailInput.hpp
/// @brief   解決済みトレイルの制御点と描画設定。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <vector>
namespace fbzz::renderer {
/// @brief トレイルを構成する制御点 1 個分のワールド座標と生成時刻。
/// @note 点列だけを保存し、リボン幅・色・UV は描画時に再計算することでパラメータ変更を即時反映する。
struct TrailPoint {
    math::Vector3 position = math::Vector3::ZERO;  ///< 軌跡点の位置 (ワールド空間 [m])。
    float         timestamp = 0.0f;  ///< 点を記録した時刻 [s]。
};

/// @brief リボン断面をどの基準方向に向けるかを表す。
/// @note CameraFacing は剣閃など常に見やすいエフェクト、WorldUp はタイヤ跡など地面基準の帯に使う。
enum class TrailAlignment : uint8_t {
    CameraFacing = 0,
    WorldUp      = 1,
};

/// @brief U 座標をトレイル全体へ正規化するか、ワールド長でタイルするかを選ぶ。
/// @note Stretch は剣閃の一枚絵、Tile は長い軌跡へ繰り返し模様を流す用途に使う。
enum class TrailUVMode : uint8_t {
    Stretch = 0,
    Tile    = 1,
};

/// @brief 古い点から新しい点へ幅を補間するときの曲線。
/// @note 線形だけでは先端だけ鋭く細る軌跡や、根元を長く太く残す演出を作りにくい。
enum class TrailWidthEasing : uint8_t {
    Linear    = 0,
    EaseIn    = 1,
    EaseOut   = 2,
    EaseInOut = 3,
};


struct RenderTrailInput {
    uint32_t layer = 0;  ///< 描画レイヤー。
    std::vector<TrailPoint> points;  ///< 軌跡を作る点の列。
    float duration = 1.0f;  ///< 軌跡が残る時間 [s]。
    float widthStart = 0.2f;  ///< 幅の補間の始点側の値 [m]。
    float widthEnd = 0.02f;  ///< 幅の補間の終点側の値 [m]。
    bool widthCurveEnabled = false;  ///< 幅をカーブで決めるか。false なら widthStart から widthEnd へ補間する。
    ParticleCurve widthCurve;  ///< 幅のカーブ。
    bool colorGradientEnabled = false;  ///< 色をグラデーションで決めるか。
    ParticleGradient colorGradient;  ///< 色のグラデーション。
    TrailWidthEasing widthEasing = TrailWidthEasing::Linear;  ///< 幅の補間のイージング。
    math::Vector4 colorStart{1,1,1,1};  ///< 色の補間の始点側の値 (RGBA)。
    math::Vector4 colorEnd{1,1,1,0};  ///< 色の補間の終点側の値 (RGBA)。
    TrailAlignment alignment = TrailAlignment::CameraFacing;  ///< 帯の向きの揃え方。
    int smoothSubdivisions = 0;  ///< 曲線補間で点の間に挿入する分割数。
    TrailUVMode uvMode = TrailUVMode::Stretch;  ///< UV の割り当て方。
    float uvScrollSpeed = 0;  ///< UV のスクロール速度。
    float uvTiling = 1;  ///< UV のタイリング回数。
    bool srgbTexture = true;  ///< テクスチャが sRGB か。
    ResourceHandle<TextureTag> texture;  ///< 帯に貼るテクスチャ。
    ResourceHandle<ConstantBufferTag> trailCB;  ///< トレイル用の定数バッファ。
};
inline bool TrailUsesColorGradient(const RenderTrailInput& trail) { return trail.colorGradientEnabled && trail.colorGradient.keyCount >= 2; }
inline float TrailWidthAt(const RenderTrailInput& trail, float age, float easedAge) {
    if (trail.widthCurveEnabled && trail.widthCurve.keyCount >= 2) {
        return trail.widthStart * trail.widthCurve.Evaluate(age);
    }
    return trail.widthEnd + (trail.widthStart - trail.widthEnd) * easedAge;
}
}
