/// @file    SceneGeometryPasses.hpp
/// @brief   反射プローブ・鏡面・ライトプローブが、Scene の形状を別の視点から撮影する処理の入口。
/// @author  Hasegawa Jin
/// @date    2026-06-18
/// @note 描画グラフのパスではない。ビューのグラフを組む前の準備で呼ぶ。
#pragma once
#include "../../Extraction/MaterialSlotSync.hpp"
#include <Engine/Api.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::scene {

class GameObject;
struct LightProbeVolumeComponent;
struct ReflectionProbeComponent;

/// @note ReflectionProbe の動的キューブマップを更新し、メインカメラに最も近い有効プローブを返す。
/// @note 戻り値が nullptr の場合は既存のグローバル IBL をそのまま使う。
FBZZ_ENGINE_API ReflectionProbeComponent* ExecuteReflectionProbeCapturePass(const RenderViewInputs& context);

/// @brief 有効な鏡面ごとの 2D ターゲットをシーン材質の同期前に slot 0 の albedo へ設定する。
FBZZ_ENGINE_API void PrepareSurfaceCaptureMaterials(const RenderViewInputs& context);

/// @brief 有効な鏡面のみ所有者のワールド姿勢から描画する。主シーンの IBL は変更しない。
/// @param[in,out] context 撮影するビューの文脈。撮影の間だけ surfaceCaptureAdvancedCB を載せ、戻る前に空へ戻す。
/// @param[in] viewShading 主ビューがこのフレームに確定した b8。材質は主ビューと同じ IBL・天候・Light Probe Volume で
///                        照らされる。null なら IBL を使わずに照らす。
FBZZ_ENGINE_API void ExecuteSurfaceCapturePass(RenderViewInputs& context,
    const renderer::AdvancedGraphicsCB* viewShading = nullptr);

/// @brief このフレームのライティングが引く Light Probe Volume (最大 2 つ)。
struct LightProbeVolumeSelection {
    struct Entry {
        const GameObject*                owner  = nullptr;
        const LightProbeVolumeComponent* volume = nullptr;
    };
    Entry inner; ///< 小さい箱。外側の上に重なる (t22)
    Entry outer; ///< 大きい箱 (t21)
};

/// @brief 焼きが要るボリュームを probesPerFrame 個ぶん進め、描画に使うボリュームを最大 2 つ選ぶ。
/// @param[in] mainData このフレームの b8。捕捉で描く面にも同じ IBL・天候を効かせるために写す。
/// @return 焼き上がったボリュームのうちカメラに近い 2 つ (箱の中なら距離 0)。小さい方が inner。
/// @note グラフの外で呼ぶ (描画先が RenderGraph 管理外の RT とボリュームのため)。影マップは前フレームの中身を読む。
FBZZ_ENGINE_API LightProbeVolumeSelection ExecuteLightProbeBakePass(const RenderViewInputs& ctx, const renderer::AdvancedGraphicsCB& mainData);

/// @brief ボリュームの箱と格子を b8 の probeVolumes[i] へ書く。
FBZZ_ENGINE_API void FillLightProbeVolumeConstants(const GameObject& owner, const LightProbeVolumeComponent& volume,
                                   renderer::ProbeVolumeParamsCB& data);

} // namespace fbzz::scene
