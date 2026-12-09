/// @file    UIPass.hpp
/// @brief   Scene の UI を最終出力へ合成する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once

#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {

struct RenderViewInputs;

/// @brief 当該ビューの最終出力に Scene の UI を合成する。
class UIPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "UIPass"; }
    void Setup(renderer::PassBuilder& builder, const RenderViewInputs&) const override
    {
        builder.ReadWrite(renderer::resname::OUTPUT);
        builder.Read(renderer::resname::HDR);
    }
    void Execute(renderer::PassResources&, const RenderViewInputs& context, renderer::RenderPassOutputs&) override;
};

} // namespace fbzz::scene
