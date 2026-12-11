/// @file    UIPass.hpp
/// @brief   Scene の UI を最終出力へ合成する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once

#include <Engine/Rendering/Passes/RenderPassWith.hpp>
#include <Engine/Rendering/Passes/SceneViewState.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {

/// @brief 当該ビューの最終出力に Scene の UI を合成する。
/// @note 登録するかどうか (UI が有効なビューか) は登録側 (MakeViewPipelineExtensions) が決めるので、IsEnabled は書かない。
class UIPass final : public RenderPassWith<UIPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const renderer::ViewCore& core; ///< 描画の記録・出力先・カメラ・出力解像度・フレーム時刻。
        const SceneViewState& view; ///< Scene・UI 設定・フレーム数・診断表示 (UI の矩形)。
    };

    std::string_view Name() const override { return "UIPass"; }
    void Setup(renderer::PassBuilder& builder) const
    {
        builder.ReadWrite(renderer::resname::OUTPUT);
        builder.Read(renderer::resname::HDR);
    }
    void Run(renderer::PassResources& resources, const Inputs& in, renderer::RenderPassOutputs& out);
};

} // namespace fbzz::scene
