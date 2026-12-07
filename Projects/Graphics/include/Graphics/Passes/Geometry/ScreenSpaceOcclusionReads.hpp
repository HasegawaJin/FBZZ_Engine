/// @file    ScreenSpaceOcclusionReads.hpp
/// @brief   画面空間の遮蔽結果の読み取り宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
namespace fbzz::renderer {
inline void DeclareScreenSpaceOcclusionReads(PassBuilder& builder, const RenderPassContext& ctx)
{
    if (ctx.ssaoEnabled) {
        builder.Read(resname::SSAO);
    }
    if (ctx.settings.IsGtaoActive()) {
        builder.Read(resname::GTAO_RESULT);
    }
    if (ctx.settings.contactShadow.enabled) {
        builder.Read(resname::CONTACT_SHADOW_RESULT);
    }
}
}
