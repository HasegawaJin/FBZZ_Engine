/// @file    SunMoonPass.hpp
/// @brief   太陽と月のパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
namespace fbzz::renderer {
struct CommonRenderResources;
struct SkyResources;
/// @brief 太陽・月・星を空へ加算ブレンドで重ねて描く。
/// @note 設定を読まず、いつでもグラフへ載る (太陽・月の設定が無ければ Run が何もしない)。Plan を持たず毎フレーム Setup が呼ばれる。
class SunMoonPass final : public RenderPassWith<SunMoonPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・統計の加算。
        const RenderPassInputs& passInputs; ///< 太陽・月と空の設定 (環境)。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファ。
        const SkyResources& skyResources; ///< スカイドームのメッシュ・太陽と月のシェーダー・パイプライン状態・大気の定数バッファ。
    };

    std::string_view Name() const override { return "SunMoon"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(SunMoonPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
