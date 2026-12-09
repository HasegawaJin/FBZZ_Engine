/// @file    WaterInterfacePass.hpp
/// @brief   画素ごとに手前の可視水面を記録するパス (WaterInterfacePass)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 水面パスごとに 1 ヘッダーへ分け、ファイル名と中身を一致させる。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
/// @note WaterForward と同じメッシュとビュー定数を使い、画素ごとに手前の可視水面を記録する。
class WaterInterfacePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterInterface"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

} // namespace fbzz::renderer
