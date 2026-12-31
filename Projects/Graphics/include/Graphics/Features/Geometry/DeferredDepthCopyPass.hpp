/// @file    DeferredDepthCopyPass.hpp
/// @brief   Deferred の GBuffer の深度を HDR へ写すパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
namespace fbzz::renderer {

/// @brief GBuffer が持つ深度を HDR の深度へ複写する (HDR の色と深度は先にクリアする)。
/// @param[in] core 描画パスの共通部分。描画器・資源の管理器・カメラ・申告済みの HDR / GBuffer を使う。
/// @param[in] common 深度複写のシェーダーと PSO を持つ共通資源。
/// @note パスの Run と、パスを通さずに 1 回だけ複写したいテストが同じ関数を使う。
FBZZ_GRAPHICS_API void ExecuteDeferredDepthCopyPass(const ViewCore& core, const CommonRenderResources& common);

/// @brief Deferred の GBuffer の深度を HDR へ写すパス。
/// @note RenderPassWith で書いたパス。読む部品は Inputs の宣言に並ぶものだけ。Setup は部品を読まないので Plan は無い。
class DeferredDepthCopyPass final : public RenderPassWith<DeferredDepthCopyPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・カメラ・申告した資源の取得。
        const CommonRenderResources& common; ///< 深度複写のシェーダーと PSO。
    };

    std::string_view Name() const override { return passname::DEFERRED_DEPTH_COPY; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::DEFERRED_DEPTH_COPY; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DeferredDepthCopyPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
