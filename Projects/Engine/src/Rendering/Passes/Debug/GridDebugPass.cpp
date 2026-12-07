/// @file    GridDebugPass.cpp
/// @brief   世界原点を中心とした XZ グリッドを HDR バッファへ描画する IRenderPass 実装。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "DebugPasses.hpp"
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>

namespace fbzz::scene {

std::string_view GridDebugPass::Name() const { return "GridDebug"; }

void GridDebugPass::Setup(renderer::PassBuilder& builder, const RenderPassContext&) const
{
    // 描き先の束縛はフレームワークが行う (SetAutoTarget)。
    builder.ReadWrite(renderer::resname::HDR).SetAutoTarget(renderer::resname::HDR);
}

bool GridDebugPass::IsEnabled(const RenderPassContext& ctx) const
{
    return ctx.debugView.showGrid;
}

void GridDebugPass::Execute(renderer::PassResources&, RenderPassContext& ctx)
{
    constexpr float         kCellSize   = 1.0f;
    constexpr int           kHalfCount  = 20;
    constexpr math::Vector4 kGridColor  = { 0.28f, 0.28f, 0.28f, 1.0f };
    constexpr math::Vector4 kAxisColorX = { 0.60f, 0.18f, 0.18f, 1.0f };
    constexpr math::Vector4 kAxisColorZ = { 0.18f, 0.18f, 0.60f, 1.0f };

    // TAA 前の HDR 深度と同じ射影で比較し、モデルとの重なりを位相ごとにずらさない。
    /// @see Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp の MakeJitteredViewProjection。
    const auto viewProjection = renderer::MakeJitteredViewProjection(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    renderer::DebugDraw::BeginFrame(ctx.renderer, ctx.resources, viewProjection);
    const float extent = static_cast<float>(kHalfCount) * kCellSize;
    for (int i = -kHalfCount; i <= kHalfCount; ++i) {
        const float offset = static_cast<float>(i) * kCellSize;
        // グリッドは世界の床に置かれた線のため、深度テストなしで描くとメッシュの手前へ浮いて見え前後関係が壊れる。LineDepthTested でシーンジオメトリに遮蔽させる (ギズモ類は深度なしの Line のまま)。
        renderer::DebugDraw::LineDepthTested(ctx.renderer,
            { offset, 0.0f, -extent }, { offset, 0.0f, extent },
            (i == 0) ? kAxisColorX : kGridColor);
        renderer::DebugDraw::LineDepthTested(ctx.renderer,
            { -extent, 0.0f, offset }, { extent, 0.0f, offset },
            (i == 0) ? kAxisColorZ : kGridColor);
    }
    renderer::DebugDraw::Flush();
}

} // namespace fbzz::scene
