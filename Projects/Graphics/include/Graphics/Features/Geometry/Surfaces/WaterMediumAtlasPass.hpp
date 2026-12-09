/// @file    WaterMediumAtlasPass.hpp
/// @brief   水面の波と深度の共通データを、ビュー専用のアトラスへ書き込むパス (WaterMediumAtlasPass)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 水面パスごとに 1 ヘッダーへ分け、ファイル名と中身を一致させる。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
/// @note 水面の波と深度の共通データを、ビュー専用の RGBA32F アトラスに書き込む。
class WaterMediumAtlasPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterMediumAtlas"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

} // namespace fbzz::renderer
