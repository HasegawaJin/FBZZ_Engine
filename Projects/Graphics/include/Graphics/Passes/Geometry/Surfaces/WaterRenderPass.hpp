/// @file    WaterRenderPass.hpp
/// @brief   抽出済み水面の描画と共有ノイズ。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
namespace fbzz::renderer {
struct RenderWaterInput;
struct RenderViewResources;
struct WaterDetailNoise {
    renderer::ResourceHandle<renderer::TextureTag> texture;
    /// @note RG を [-1,1] へ戻したあとに掛ける係数。Water.hlsl の g_normalParams.z へ渡す。
    float derivativeScale = 1.0f;
    /// @note 1 / タイル 1 辺のノイズセル数。Water.hlsl の g_timeParams.z へ渡す。
    float invTileCells = 1.0f;
};

/// @note 全水面が共有するさざ波タイルを返す (初回に焼く)。
/// @note マテリアルプレビューも同じタイルを引く。別々に焼くとプレビューと本編で
/// @note さざ波の位相が食い違い、詰めた値がビューポートで再現しない。
/// @see Docs/design/water-waves.md
[[nodiscard]] FBZZ_GRAPHICS_API const WaterDetailNoise& GetWaterDetailNoise(renderer::ResourceManager& resources);

/// @brief ビューのグラフが描画先を宣言する前に、水中アトラスと水面境界のシェーダー資源を用意する。
[[nodiscard]] FBZZ_GRAPHICS_API bool WaterMediumPipelineResourcesReady(renderer::ResourceManager& resources);

/// @pre ビューごとにグラフを作る際、描画先の宣言前に 1 回呼ぶ。
/// @return 現在のビューに水中描画の有効な入力と資源が揃っていれば true。
FBZZ_GRAPHICS_API bool PrepareWaterMediumResources(RenderPassContext& ctx, RenderViewResources& viewTargets);

/// @return Horizon の水面と水中アトラスが共有する local XZ 範囲。無効設定なら false。
/// @note カメラの far clip とカメラ周辺の光路を包む。
/// @see Docs/design/water-surface-quality.md Horizon の水面と水中領域。
[[nodiscard]] FBZZ_GRAPHICS_API bool ResolveWaterHorizonRectangle(const RenderWaterInput& input, const Camera& camera,
    math::Vector2& outMin, math::Vector2& outMax);

FBZZ_GRAPHICS_API void WaterSelectionMaskSystem(RenderPassContext& ctx);

/// @note IRenderPass 実装 — RenderPipeline::`AddPass<WaterRenderPass>()` で登録する。
class WaterRenderPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

/// @note 水面の波と深度の共通データを、ビュー専用の RGBA32F アトラスに書き込む。
class WaterMediumAtlasPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterMediumAtlas"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

/// @note WaterForward と同じメッシュとビュー定数を使い、画素ごとに手前の可視水面を記録する。
class WaterInterfacePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterInterface"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

} // namespace fbzz::renderer
