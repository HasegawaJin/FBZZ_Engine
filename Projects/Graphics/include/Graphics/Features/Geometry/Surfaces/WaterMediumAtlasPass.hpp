/// @file    WaterMediumAtlasPass.hpp
/// @brief   水面の波と深度の共通データを、ビュー専用のアトラスへ書き込むパス (WaterMediumAtlasPass)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 以前は WaterRenderPass.hpp にまとめて宣言していた。名前と中身を合わせるために分けた。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
/// @note 水面の波と深度の共通データを、ビュー専用の RGBA32F アトラスに書き込む。
class WaterMediumAtlasPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterMediumAtlas"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};

} // namespace fbzz::renderer
