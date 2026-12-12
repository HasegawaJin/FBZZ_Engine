/// @file    RayViewParts.hpp
/// @brief   RT の効果 (反射・パストレース) のビューの計画が読む部品への const 参照の束。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note 効果の計画はビューの入力全体 (RenderViewInputs) を受け取らず、この束と、書く先の部品 (RenderScreenSpaceState& など) だけを受ける。
#pragma once
#include <Graphics/Frame/Passes/PartReader.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {

/// @brief RT の効果のビューの計画 (被覆の判定・資源の準備・グラフへの宣言) が読む部品への const 参照の束。
/// @note 値は持たず、ビューの入力が持つ部品を指すだけ。入力のほうが束より長く生きること。
/// @note 書く部品 (計画値の RenderScreenSpaceState・ビューの資源) は束に入れず、関数の引数で非 const の参照として受ける。
/// @see Docs/design/graphics-library.md
struct RayViewParts {
    /// @tparam Window 部品を読む窓口 (主ビューの PartReader)。
    /// @param[in] window 窓口。窓口が指す入力は束より長く生きること (窓口そのものは先に消えてよい)。
    template<PartWindow Window>
    explicit RayViewParts(const Window& window)
        : core(window.Core()), environment(window.template Part<RenderEnvironmentState>()),
          modeRequest(window.template Part<RenderModeRequest>()), plan(window.template Part<RenderPlanSettings>()),
          graph(window.template Part<RenderGraphSettings>()), hybridQuality(window.template Part<HybridQualitySettings>()),
          postProcess(window.template Part<PostProcessSettings>()), froxelFog(window.template Part<FroxelFogSettings>()),
          volumetricLight(window.template Part<VolumetricLightSettings>()), ibl(window.template Part<IBLSettings>()) {}

    ViewCore core; ///< 資源・カメラ・解像度・描画を許すレイヤー・シーン入力・照明と環境の入力。
    const RenderEnvironmentState& environment; ///< IBL・ライトプローブのテクスチャと、天候が材質を変えるか。
    const RenderModeRequest& modeRequest; ///< 保存された描画方式の要求 (HYBRID の反射・パストレースのプロファイル)。
    const RenderPlanSettings& plan; ///< 表示モード (Unlit・ワイヤーフレーム・交差診断) と動画出力のサンプル数。
    const RenderGraphSettings& graph; ///< パス単位の上書き (RT のパスが無効にされていないか) と実行順の方針。
    const HybridQualitySettings& hybridQuality; ///< Hybrid の反射の解像度・履歴・空間フィルターの品質。
    const PostProcessSettings& postProcess; ///< 高さフォグとブルームが有効か。
    const FroxelFogSettings& froxelFog; ///< Froxel フォグが有効か (有効ならレイの被覆から外す)。
    const VolumetricLightSettings& volumetricLight; ///< 体積光が有効か (有効ならレイの被覆から外す)。
    const IBLSettings& ibl; ///< IBL が有効か (パストレースは環境光の入力が無い IBL を扱えない)。
};

} // namespace fbzz::renderer
