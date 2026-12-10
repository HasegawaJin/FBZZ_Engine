/// @file    RayTracingRenderExtension.hpp
/// @brief   RayTracing / PathTracing を IRenderExtension として通常経路へ差し込む拡張の生成口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 開発保留中の実験機能。登録しなければ RT のパス・計画値・準備は一切走らない。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderExtensionDemands.hpp>
#include <Graphics/Features/Pipeline/View/IRenderExtension.hpp>
#include <memory>

namespace fbzz::renderer {

struct RenderSettings;

/// @brief RT・PathTracing の拡張が、通常経路の処理へ求める要求を、描画方式・設定・実験機能の許可から決める。
/// @note 拡張の ContributeDemands がこの関数を呼ぶ。単体で呼べるのはテストのため。
/// @param[in] experimentalFeaturesEnabled ホストが当該セッションで実験機能を許可したか。
/// @param[in] settings 描画方式 (modeRequest) と表示モード (plan.viewMode) を持つ描画設定。
/// @return 実験機能が許可されていなければ何も求めない。RASTER 以外または診断表示ならスキニングの出力を残し、HYBRID ならプローブ捕捉を絞る。
[[nodiscard]] FBZZ_GRAPHICS_API RenderExtensionDemands RayTracingExtensionDemands(
    bool experimentalFeaturesEnabled, const RenderSettings& settings);

/// @brief RT・PathTracing の拡張を作る。ホストが登録する側へ渡す。
/// @return 拡張の所有。同じインスタンスを複数のビューで共有してよい (描画スレッド専用)。
[[nodiscard]] FBZZ_GRAPHICS_API std::shared_ptr<IRenderExtension> MakeRayTracingRenderExtension();

} // namespace fbzz::renderer
