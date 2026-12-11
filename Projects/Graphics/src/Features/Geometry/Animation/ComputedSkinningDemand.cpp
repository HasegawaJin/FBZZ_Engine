/// @file    ComputedSkinningDemand.cpp
/// @brief   色の可視判定と実 ShadowPass の共有判定から需要を合成する。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#include <Graphics/Features/Geometry/Animation/ComputedSkinningDemand.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "../Lighting/ShadowCasterVisibility.hpp"
#include <algorithm>
#include <cmath>

namespace fbzz::renderer {

bool RequiresComputedSkinning(const ViewVisibility& visibility, const RenderSelectionState& selection,
    const ShadowSettings& shadow, const VolumetricLightSettings& volumetricLight, const RenderObject& object, bool unknownConsumers)
{
    // コンピュートスキニング (骨の動きを GPU で頂点へ反映する処理) を、このオブジェクトについて今フレーム実行する必要があるかを返す。
    // スキニングの出力は色描画と影描画の両方が読むので、「画面に見える」か「影として見える」のどちらかなら真にする。
    // フレームの描画準備で、スキンド描画物ごとに 1 回呼ばれる。
    // ここは「省いてはいけない理由」を先にまとめて判定する。省いて出力が無いと、後段が古い頂点を読んでしまうため。
    // 画面外から出力を読む拡張 (レイトレーシングなど) が求めたときは、可視判定で省かない。
    const RenderPassInputs& inputs = visibility.core.PassInputs();
    const bool extensionReadsOffscreen = inputs.extensionDemands.keepsAllSkinningOutputs;
    if (unknownConsumers || extensionReadsOffscreen || selection.objectMaskEnabled
        || (selection.selectionOutlineEnabled && object.selected)) {
        return true;
    }
    // カリング (見えない物を描画対象から外す処理) に使う、ワールド空間の境界球を取る。
    const auto bounds = RenderBounds(visibility.culling, object);
    // 境界球が NaN や無限大・半径 0 以下だと可視判定が正しくできないので、安全側に倒して実行する。
    if (!std::isfinite(bounds.center.x) || !std::isfinite(bounds.center.y)
        || !std::isfinite(bounds.center.z) || !std::isfinite(bounds.radius)
        || bounds.radius <= 0.0f) {
        return true;
    }
    // このオブジェクトが現在の描画ビュー (レイヤーやカメラの対象) に属さないなら、色も影も使われないので省く。
    if (!MatchesView(visibility.core.CullingMask(), object)) {
        return false;
    }

    // 色の描画側で見えるかを視錐台との判定で調べる。見えるなら必ず実行する。
    // Skinning 時点では材質を同期しないため、可視な色候補の route は狭めない。
    const auto query = MakeVisibilityQuery(visibility);
    const float drawDistance = DrawDistance(visibility.culling, object);
    if (EvaluateVisibility(query, { bounds.center, bounds.radius, drawDistance }) == VisibilityResult::VISIBLE) {
        return true;
    }
    // 画面には映らなくても、影として映る可能性がある。影が無効、またはこの物体が影を落とさないなら省ける。
    if (!shadow.enabled || !object.castShadows) {
        return false;
    }
    // 影の描画にも描画距離の上限がある。距離外なら影も描かれないので省く。
    if (!IsWithinDrawDistance(query, { bounds.center, bounds.radius, drawDistance })) {
        return false;
    }
    // 太陽などの平行光源 (カスケードシャドウマップ: 視点からの距離で分けた複数枚の影) に映り込むかを調べる。
    const RenderLightingInput& lighting = inputs.Lighting();
    const bool directional = lighting.shadowStrength > 0.0f || volumetricLight.enabled;
    if (directional && shadow_visibility_detail::ComputeCascadeMask(lighting,
            shadow_visibility_detail::DirectionalUpdateMask(lighting), bounds, true) != 0) {
        return true;
    }
    // 点光源・スポット光源の影 (アトラスと呼ぶ 1 枚の大きなテクスチャへまとめて描く) に映り込むかを最後に調べる。
    // atlas や shader の実体未確認時も候補を残し、通常 shadow 準備を先取りしない。
    return shadow_visibility_detail::ComputePunctualMask(lighting, bounds, true) != 0;
}

}
