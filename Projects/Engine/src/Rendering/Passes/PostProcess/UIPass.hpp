/// @file    UIPass.hpp
/// @brief   Scene の UI を最終出力へ合成する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once

#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>

namespace fbzz::scene {

struct RenderPassContext;

/// @brief 当該ビューの最終出力に Scene の UI を合成する。
class UIPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "UIPass"; }
    void Setup(renderer::PassBuilder& builder, const RenderPassContext&) const override
    {
        builder.ReadWrite(renderer::resname::OUTPUT);
        builder.Read(renderer::resname::HDR);
    }
    void Execute(renderer::PassResources&, RenderPassContext& context) override;
};

} // namespace fbzz::scene
