/// @file    DeferredOpaqueDepthPass.hpp
/// @brief   GBuffer と Forward の不透明物を合わせた深度を、読み取り用に写すパス。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
namespace fbzz::renderer {

/// @brief HDR の深度 (GBuffer の写しに Forward の不透明物を重ねたもの) を OPAQUE_DEPTH へ写すパス。
/// @note 接触影・ライティング・屈折が読む。ライティングと半透明は HDR の深度を束縛したまま描くので、同じ深度を直接は読めずコピーが要る。
/// @note RenderPassWith で書いたパス。読む部品は Inputs の宣言に並ぶものだけ。Setup は部品を読まないので Plan は無い。
class DeferredOpaqueDepthPass final : public RenderPassWith<DeferredOpaqueDepthPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・申告した資源の取得。
        const CommonRenderResources& common; ///< 深度複写のシェーダーと PSO。
    };

    std::string_view Name() const override { return passname::DEFERRED_OPAQUE_DEPTH; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DeferredOpaqueDepthPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
