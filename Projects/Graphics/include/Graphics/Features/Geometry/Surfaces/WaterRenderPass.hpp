/// @file    WaterRenderPass.hpp
/// @brief   抽出済み水面の描画 (WaterRenderPass)・水平線の範囲の解決・選択マスク。
/// @author  Hasegawa Jin
/// @date    2026-09-21
/// @note 共有ノイズ・水中資源・水中アトラス・境界のパスは WaterDetailNoise.hpp / WaterMediumResources.hpp / WaterMediumAtlasPass.hpp / WaterInterfacePass.hpp に分けた。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
namespace fbzz::renderer {
struct RenderWaterInput;
/// @return Horizon の水面と水中アトラスが共有する local XZ 範囲。無効設定なら false。
/// @note カメラの far clip とカメラ周辺の光路を包む。
/// @see Docs/design/water-surface-quality.md Horizon の水面と水中領域。
[[nodiscard]] FBZZ_GRAPHICS_API bool ResolveWaterHorizonRectangle(const RenderWaterInput& input, const Camera& camera,
    math::Vector2& outMin, math::Vector2& outMax);

FBZZ_GRAPHICS_API void WaterSelectionMaskSystem(const RenderViewInputs& ctx, RenderPassOutputs& out);

/// @note IRenderPass 実装 — RenderPipeline::`AddPass<WaterRenderPass>()` で登録する。
class WaterRenderPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

} // namespace fbzz::renderer
