/// @file    DeferredForwardOpaquePass.hpp
/// @brief   Deferred ビューの不透明 Forward 描画を HDR に合成するパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
namespace fbzz::renderer {

/// @brief Deferred ビューの不透明 Forward 描画を HDR に合成する。Forward に振り分けられた不透明メッシュを既存の HDR に描く。
/// @note RenderPassWith で書いたパス。計画 (Setup) は GPU 遮蔽と水の媒質を読む見込みだけを読む。
class DeferredForwardOpaquePass final : public RenderPassWith<DeferredForwardOpaquePass> {
public:
    /// @brief 計画 (Setup) が読む部品。
    struct Plan {
        const RenderGpuOcclusionPlan& gpuOcclusion; ///< GPU 遮蔽を使う見込みか (間接引数を読む申告に要る)。
        const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
    };
    using Inputs = GeometryPassInputs;

    std::string_view Name() const override { return passname::DEFERRED_FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DeferredForwardOpaquePass, FBZZ_GRAPHICS_TEMPLATE_API);
}
