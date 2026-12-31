/// @file    ClusterLightCullPass.hpp
/// @brief   クラスターライトの振り分けパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {

/// @brief ライトをクラスター (視錐台を小さく分けた箱) へ振り分けるパス。
/// @note RenderPassWith で書いたパス。Setup はグラフへ何も宣言しない (結果は外部のバッファへ書く) ので、計画 (Plan) は持たない。
class ClusterLightCullPass final : public RenderPassWith<ClusterLightCullPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const RenderPassInputs& passInputs; ///< ライトの供給方式 (clusterLightMode)。
        const RenderViewLayout& layout; ///< カメラ定数に加える TAA ジッター。
        const ClusterLightResources& cluster; ///< 振り分けのシェーダーと、クラスター用のバッファ。
        const CommonRenderResources& common; ///< カメラの定数バッファ。
        const RenderViewResources& view; ///< このビューのライト配列のバッファ。
    };

    std::string_view Name() const override { return "ClusterLightCull"; }
    void Setup(PassBuilder&) const {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ClusterLightCullPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
