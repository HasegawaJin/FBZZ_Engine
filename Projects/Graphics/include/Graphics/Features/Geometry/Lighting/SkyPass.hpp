/// @file    SkyPass.hpp
/// @brief   空のパス。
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
struct PostProcessResources;
struct SkyResources;
/// @brief スカイドーム (空を描いた半球) を、不透明物が描かれていない画素へ描く。
/// @note 設定を読まず、いつでもグラフへ載る (空の設定が無ければ Run が何もしない)。Plan を持たず毎フレーム Setup が呼ばれる。
class SkyPass final : public RenderPassWith<SkyPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・統計の加算。
        const RenderPassInputs& passInputs; ///< 空の設定 (環境) と時刻。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファ。
        const PostProcessResources& postProcessResources; ///< ポストプロセス定数バッファ。
        const SkyResources& skyResources; ///< スカイドームのメッシュ・シェーダー・パイプライン状態・大気の定数バッファ。
    };

    std::string_view Name() const override { return "Sky"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(SkyPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
