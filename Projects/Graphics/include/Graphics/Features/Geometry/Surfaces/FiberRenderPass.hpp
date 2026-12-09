/// @file    FiberRenderPass.hpp
/// @brief   抽出済み繊維の色・影・速度・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderFiberInput.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>
#include <span>
namespace fbzz::renderer {
/// @note Forward は不透明と半透明が同じパスなので、その間から同じ描画関数を呼ぶ。
/// @see Docs/design/fiber-rendering.md
FBZZ_GRAPHICS_API void ExecuteFiberPass(const RenderViewInputs& ctx, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteFiberGBufferPass(const RenderViewInputs& ctx, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteFiberVelocityPass(const RenderViewInputs& ctx, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteFiberSelectionMask(const RenderViewInputs& ctx, RenderPassOutputs& out);
/// @note 呼び出し元の深度 RT とアトラス viewport を維持する。光源のビューで Fin の輪郭を評価する。
FBZZ_GRAPHICS_API void SubmitFiberShadowCasters(const RenderViewInputs& ctx, RenderPassOutputs& out, const PerFrameCB& lightFrame,
                             const math::Frustum& lightFrustum);

/// @brief ExecuteFiberGBufferPass が引く PSO (殻・ひれ・葉の GBuffer シェーダー) を GBuffer へ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿。繊維が無ければ何もしない。
FBZZ_GRAPHICS_API void RequestFiberGBufferPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx);
/// @brief ExecuteFiberPass が引く PSO を HDR へ要求する。Deferred は深度を読み取り専用にする専用の PSO 記述を使う。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿。
FBZZ_GRAPHICS_API void RequestFiberColorPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx);
/// @brief ExecuteFiberVelocityPass が引く PSO を速度バッファへ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿。
FBZZ_GRAPHICS_API void RequestFiberVelocityPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx);
/// @brief SubmitFiberShadowCasters が引く PSO を、影の描画先すべてへ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿。
/// @param[in] targets 影の描画先。無効なハンドルは読み飛ばす。
FBZZ_GRAPHICS_API void RequestFiberShadowPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
                                                   std::span<const ResourceHandle<RenderTargetTag>> targets);

class FiberRenderPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "FiberForward"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    void Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out) override { ExecuteFiberPass(ctx, out); }
};

} // namespace fbzz::renderer

static_assert(sizeof(fbzz::renderer::FiberFrameCB) == 80);
static_assert(sizeof(fbzz::renderer::FiberContactCB) == 4112);
