/// @file    FiberRenderPass.hpp
/// @brief   抽出済み繊維の色・影・速度・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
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


/// @brief 繊維 (毛・草) を HDR へ描くパス。RenderPassWith で書いた。
/// @note 計画 (IsEnabled・Setup) は、描く繊維があるか (ビューを組む側が数えた fibersPresent) と、水・画面空間の読み取りの見込みだけを読む。
class FiberRenderPass final : public RenderPassWith<FiberRenderPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderFiberState& fibers; ///< 描く繊維があるか (fibersPresent)。
        const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
        const RenderScreenSpaceState& screenSpace; ///< 画面空間の AO を読む見込みか (ssaoEnabled・gtaoActive)。
        const ContactShadowSettings& contactShadow; ///< 接触影の結果を読む見込みか (enabled)。
    };
    using Inputs = GeometryPassInputs;

    std::string_view Name() const override { return "FiberForward"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(FiberRenderPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer

static_assert(sizeof(fbzz::renderer::FiberFrameCB) == 80);
static_assert(sizeof(fbzz::renderer::FiberContactCB) == 4112);
