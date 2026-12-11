/// @file    FiberRenderPass.hpp
/// @brief   抽出済み繊維の色・影・速度・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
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
FBZZ_GRAPHICS_API void ExecuteFiberPass(const GeometryDrawParts& parts, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteFiberGBufferPass(const GeometryDrawParts& parts, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteFiberVelocityPass(const GeometryDrawParts& parts, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteFiberSelectionMask(const GeometryDrawParts& parts, RenderPassOutputs& out);
/// @note 呼び出し元の深度 RT とアトラス viewport を維持する。光源のビューで Fin の輪郭を評価する。
FBZZ_GRAPHICS_API void SubmitFiberShadowCasters(const GeometryDrawParts& parts, RenderPassOutputs& out, const PerFrameCB& lightFrame,
                             const math::Frustum& lightFrustum);


class FiberRenderPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "FiberForward"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    void Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out) override { ExecuteFiberPass(GeometryDrawParts{ctx}, out); }
};

} // namespace fbzz::renderer

static_assert(sizeof(fbzz::renderer::FiberFrameCB) == 80);
static_assert(sizeof(fbzz::renderer::FiberContactCB) == 4112);
