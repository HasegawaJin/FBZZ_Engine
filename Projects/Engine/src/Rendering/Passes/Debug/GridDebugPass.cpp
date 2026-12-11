/// @file    GridDebugPass.cpp
/// @brief   世界原点を中心とした XZ グリッドを HDR バッファへ描画する IRenderPass 実装。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "DebugPasses.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::scene {

std::string_view GridDebugPass::Name() const
{
    return "GridDebug";
}

void GridDebugPass::Setup(renderer::PassBuilder& builder) const
{
    // 描き先の束縛はフレームワークが行う (SetAutoTarget)。
    builder.ReadWrite(renderer::resname::HDR).SetAutoTarget(renderer::resname::HDR);
}

bool GridDebugPass::IsEnabled(const Inputs& in) const
{
    return in.view.debugView.showGrid;
}

void GridDebugPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    constexpr float         kCellSize   = 1.0f;
    constexpr int           kHalfCount  = 20;
    constexpr math::Vector4 kGridColor  = { 0.28f, 0.28f, 0.28f, 1.0f };
    constexpr math::Vector4 kAxisColorX = { 0.60f, 0.18f, 0.18f, 1.0f };
    constexpr math::Vector4 kAxisColorZ = { 0.18f, 0.18f, 0.60f, 1.0f };

    // TAA 前の HDR 深度と同じ射影で比較し、モデルとの重なりを位相ごとにずらさない。
    /// @see Graphics/Frame/Constants/CameraConstantsCB.hpp の MakeJitteredViewProjection。
    const auto viewProjection = renderer::MakeJitteredViewProjection(in.core.GetCamera(), in.core.Layout().taaJitterNdcX, in.core.Layout().taaJitterNdcY);
    in.Draw().BeginFrame(in.core.Commands(), in.core.Resources(), viewProjection);
    const float extent = static_cast<float>(kHalfCount) * kCellSize;
    for (int i = -kHalfCount; i <= kHalfCount; ++i) {
        const float offset = static_cast<float>(i) * kCellSize;
        // グリッドは世界の床に置かれた線のため、深度テストなしで描くとメッシュの手前へ浮いて見え前後関係が壊れる。LineDepthTested でシーンジオメトリに遮蔽させる (ギズモ類は深度なしの Line のまま)。
        in.Draw().LineDepthTested({ offset, 0.0f, -extent }, { offset, 0.0f, extent },
            (i == 0) ? kAxisColorX : kGridColor);
        in.Draw().LineDepthTested({ -extent, 0.0f, offset }, { extent, 0.0f, offset },
            (i == 0) ? kAxisColorZ : kGridColor);
    }
    in.Draw().Flush();
}

} // namespace fbzz::scene
