/// @file    ShadowPass.hpp
/// @brief   カスケード・点光源の影を描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderShadowState.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/GeometrySettings.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {

struct RenderViewResources;

/// @brief 影パスが計画 (Setup) で読む部品。
struct ShadowPlan {
    const RenderShadowState& shadowState; ///< 静的影キャッシュのアトラスが有るか (有れば読み書きを申告する)。
};

/// @brief 影パスが記録 (Run) で読む部品。
struct ShadowInputs {
    const ViewCore& core; ///< 描画の記録・資源・カメラ・照明 (影のカスケードと点光源の面)・シーン入力。
    const RenderViewResources& view; ///< このビューの資源 (影の描画が読む定数バッファ)。
    const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
    const RenderPassResourceAccess& access; ///< パス資源への経路。
    const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
    const RenderShadowState& shadowState; ///< 静的影キャッシュとベイク済みの方向光深度の状態。
    const ShadowSettings& shadow; ///< 影の有効・アトラスの解像度。
    const VolumetricLightSettings& volumetricLight; ///< 光芒が有効なときは、影の濃さが 0 でも方向光の影を描く。
    const GeometrySettings& geometry; ///< 描画方式・GPU インスタンス化 (方向光の影のバッチを作るかの判定)。
};

/// @brief 方向光のカスケードと点光源・スポットの影を、1 つのパスで描く。
/// @note RenderPassWith で書いたパス。caster の収集とソートを両者で共有するので、2 つのパスには分けない。
class ShadowPass final : public RenderPassWith<ShadowPass> {
public:
    using Plan = ShadowPlan;
    using Inputs = ShadowInputs;

    std::string_view Name() const override { return "Shadow"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ShadowPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
