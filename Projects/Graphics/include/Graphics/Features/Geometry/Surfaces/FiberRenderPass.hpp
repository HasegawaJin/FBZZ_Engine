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
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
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


class FiberRenderPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "FiberForward"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    void Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out) override { ExecuteFiberPass(ctx, out); }
};

} // namespace fbzz::renderer

static_assert(sizeof(fbzz::renderer::FiberFrameCB) == 80);
static_assert(sizeof(fbzz::renderer::FiberContactCB) == 4112);
