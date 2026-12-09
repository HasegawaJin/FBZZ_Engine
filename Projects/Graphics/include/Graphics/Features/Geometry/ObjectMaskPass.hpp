/// @file    ObjectMaskPass.hpp
/// @brief   選択物のマスクを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
class ObjectMaskPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ObjectMask"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
private:
    int m_loggedLive = -1; ///< 最後にログへ出した live マスク申告数。内訳が変わったときだけ 1 行出すための記録。
    int m_loggedResolved = -1; ///< 最後にログへ出した解決済みグループ数。
    int m_loggedDraws = -1; ///< 最後にログへ出した描画メッシュ数。
};
}
