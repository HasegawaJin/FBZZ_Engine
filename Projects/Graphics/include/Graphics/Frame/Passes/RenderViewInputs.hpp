/// @file    RenderViewInputs.hpp
/// @brief   RenderGraph 注入パスと各描画パスが共有する実行コンテキスト。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <array>
#include <memory>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassInputs.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassBinding.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderShadowState.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderDebugDrawState.hpp>
namespace fbzz::renderer {

/// @brief RenderGraph 注入パスと各描画パスが 1 ビュー分だけ共有する入力 (実行の前提)。
/// @note パスが実行中に書く結果 (描画統計・スキニングの受領票・静的影キャッシュの結果) は含めない。RenderPassOutputs が持ち、Execute の引数で別に渡す。
/// @note 機能別の基底型を 1 ビュー分に束ねる。基底型は集成体の初期化順どおりに並ぶ。
/// @note 作り方: RenderViewInputs{ {}, { device, resources, camera, settings, outputRT, cullingMask } }。
/// @note 先頭の {} は RenderPassInputs、2 つ目が RenderPassBinding で、残りは既定値で始まる。
/// @note デバイスは IRenderer 全体ではなく、commands (記録)・info (問い合わせ)・resourceOps (資源操作) の 3 つの窓口として持つ。
/// @note IRenderer 全体 (フレーム制御・GPU 計測) が要る組み立て側は、文脈とは別に IRenderer を受け取る。
/// @note パスや補助関数が一部だけを
/// @note 必要とするときは、対応する基底型 (例: const RenderCullingState&) で受けられる。
/// @note Scene / physics::World / Component / Asset Model は含めない。Engine 側は派生型で持つ。
/// @see Docs/design/graphics-library.md
struct RenderViewInputs :
    RenderPassInputs,
    RenderPassBinding,
    RenderPassResourceAccess,
    RenderViewLayout,
    RenderCullingState,
    RenderOcclusionState,
    RenderScreenSpaceState,
    RenderSelectionState,
    RenderWaterState,
    RenderFiberState,
    RenderShadowState,
    RenderEnvironmentState,
    RenderDebugDrawState {};

/// @brief 撮影 (キューブマップ・面撮影) 用に、別カメラの視点で描くための入力を主ビューの入力から作る際の選択。
struct CaptureInputsOptions
{
    bool inheritTargets = false; ///< true なら出力 RT と論理名の対応表も引き継ぐ。false なら撮影側で空から始める。
    bool inheritSurfaceCaptureCB = false; ///< true なら面撮影の材質が読む b8 も引き継ぐ。
};

/// @brief 主ビューの入力から、別カメラで撮影するための入力を 1 つ作る。
/// @param[in] src 主ビューの入力。ライティング・設定・カリング・シーン入力・時刻は写す。
/// @param[in] camera 撮影のカメラ。
/// @param[in] options 出力 RT や b8 を引き継ぐかどうか。
/// @return 撮影用の入力。画面の大きさは src のままなので、解像度が違う撮影は呼び出し側で width / height を直す。
/// @note 撮影の出力 (統計など) は主ビューへ足さない。撮影ごとに使い捨ての RenderPassOutputs を渡すこと。
[[nodiscard]] inline RenderViewInputs MakeCaptureInputs(const RenderViewInputs& src, const Camera& camera,
                                                          const CaptureInputsOptions& options = {})
{
    RenderViewInputs capture{{src.lighting},
        {src, camera, src.settings, options.inheritTargets ? src.outputRT : ResourceHandle<RenderTargetTag>{}, src.cullingMask}};
    capture.renderInputs = src.renderInputs;
    capture.viewResources = src.viewResources;
    // 撮影は主ビューと同じ環境の照明 (IBL・ライトプローブ) を引き継ぐ。
    capture.InheritLightingTextures(src);
    capture.time = src.time;
    capture.frameStamp = src.frameStamp;
    // 撮影の見えるかの判定は撮影のカメラで行う。撮影は TAA のジッターを掛けず、検証用の別カメラも引き継がない。
    capture.cullingView = MakeRenderCullingView(camera, nullptr, 0.0f, 0.0f);
    if (options.inheritTargets) {
        capture.resourceRegistry = src.resourceRegistry;
    }
    if (options.inheritSurfaceCaptureCB) {
        capture.surfaceCaptureAdvancedCB = src.surfaceCaptureAdvancedCB;
    }
    return capture;
}

/// @brief Execute 中に、水域の媒質 (テーブルと世界 XZ アトラス) を使えるかどうか。
/// @param[in] water 水の計画 (媒質を使う見込みか)。
/// @param[in] access 実行中のパスの申告済みアクセス (失敗の記録を引く)。
/// @return 計画で使える見込みで、かつ WaterMediumAtlasPass が失敗を記録していなければ true。
/// @note 計画時 (Setup) は ctx.waterMediumPlanned を直接読むこと。失敗の記録は申告したパスだけが読める。
/// @note 失敗の記録を申告していないパスは、計画の値をそのまま使う。
[[nodiscard]] inline bool IsWaterMediumActive(const RenderWaterState& water, const RenderPassResourceAccess& access)
{
    if (!water.waterMediumPlanned) {
        return false;
    }
    if (access.passResources && !access.passResources->IsBlackboardDeclared(bbkey::WATER_MEDIUM_INVALIDATED.name)) {
        return true;
    }
    return !access.Res().Blackboard(bbkey::WATER_MEDIUM_INVALIDATED);
}

/// @copydoc IsWaterMediumActive(const RenderWaterState&, const RenderPassResourceAccess&)
/// @param[in] ctx 当該ビューの文脈。
[[nodiscard]] inline bool IsWaterMediumActive(const RenderViewInputs& ctx)
{
    return IsWaterMediumActive(ctx, ctx);
}

/// @brief Execute 中に、水面界面マスクを使えるかどうか。
/// @param[in] water 水の計画状態。
/// @param[in] access パス資源への経路 (失敗の記録を読む)。
/// @return 計画で生成する見込みで、かつ媒質アトラスと界面マスクの失敗が記録されていなければ true。
/// @note 失敗の記録を申告していないパスは、計画の値をそのまま使う。
[[nodiscard]] inline bool IsWaterInterfaceActive(const RenderWaterState& water, const RenderPassResourceAccess& access)
{
    if (!water.waterInterfacePlanned) {
        return false;
    }
    if (access.passResources && !access.passResources->IsBlackboardDeclared(bbkey::WATER_INTERFACE_INVALIDATED.name)) {
        return true;
    }
    return !access.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED);
}

/// @copydoc IsWaterInterfaceActive(const RenderWaterState&, const RenderPassResourceAccess&)
/// @param[in] ctx 当該ビューの文脈。
[[nodiscard]] inline bool IsWaterInterfaceActive(const RenderViewInputs& ctx)
{
    return IsWaterInterfaceActive(ctx, ctx);
}

}
