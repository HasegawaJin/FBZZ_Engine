/// @file    DecalDepthCopyPass.hpp
/// @brief   デカールが読む深度のコピーパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {

/// @brief デカールが読むために、シーンの深度を別のテクスチャへコピーするパス。
/// @note RenderPassWith で書いたパス。読む部品は Plan (計画) と Inputs (記録) の宣言に並ぶものだけ。
class DecalDepthCopyPass final : public RenderPassWith<DecalDepthCopyPass> {
public:
    /// @brief 計画 (Setup) が読む部品。
    /// @note layout はジッター (毎フレーム変わりうる値) を含むので、TAA が有効なあいだは計画を省けない。省けないだけで結果は変わらない。
    struct Plan {
        const RenderViewLayout& layout; ///< 不透明描画が GBuffer を使うか (isDeferred)。コピー元の選択に使う。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< 不透明描画が GBuffer を使うか (isDeferred)。
        const CommonRenderResources& common; ///< 深度コピーのシェーダーと、通常の描画に使う PSO。
    };

    std::string_view Name() const override { return "DecalDepthCopy"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DecalDepthCopyPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
