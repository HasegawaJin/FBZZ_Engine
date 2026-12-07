/// @file    WaterInterfacePass.hpp
/// @brief   画素ごとに手前の可視水面を記録するパス (WaterInterfacePass)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 以前は WaterRenderPass.hpp にまとめて宣言していた。名前と中身を合わせるために分けた。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
/// @note WaterForward と同じメッシュとビュー定数を使い、画素ごとに手前の可視水面を記録する。
class WaterInterfacePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterInterface"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

} // namespace fbzz::renderer
