/// @file    LightCookiePass.hpp
/// @brief   ライト Cookie をアトラスへ焼くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ReleaseLightCookieCache();

/// @brief ライト Cookie (ライトの前に置く模様入りのマスク画像) をアトラスのタイルへ焼くパス。
/// @note RenderPassWith で書いたパス。Setup はアトラスへ書くことを宣言するだけで、読む部品が無いので計画 (Plan) は空。
/// @note 空の計画は毎フレーム同じなので、計画 (IsEnabled・Setup) は 2 フレーム目から省かれる。
class LightCookiePass final : public RenderPassWith<LightCookiePass> {
public:
    /// @brief 計画 (Setup) が読む部品。Setup は固定の宣言だけなので何も読まない。
    struct Plan {};
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderPassInputs& passInputs; ///< 焼く Cookie の一覧 (lightCookieViews)。
        const ShadowResources& shadow; ///< 転写用のシェーダーと定数バッファー。
        const CommonRenderResources& common; ///< 転写に使う PSO (postprocPSO)。
    };

    std::string_view Name() const override { return "LightCookie"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(LightCookiePass, FBZZ_GRAPHICS_API);
}
