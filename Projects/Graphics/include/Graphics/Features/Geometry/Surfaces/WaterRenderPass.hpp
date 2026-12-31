/// @file    WaterRenderPass.hpp
/// @brief   抽出済み水面の描画 (WaterRenderPass)・水平線の範囲の解決・選択マスク。
/// @author  Hasegawa Jin
/// @date    2026-09-21
/// @note 共有ノイズ・水中資源・水中アトラス・境界のパスは WaterDetailNoise.hpp / WaterMediumResources.hpp / WaterMediumAtlasPass.hpp / WaterInterfacePass.hpp に分けた。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
namespace fbzz::renderer {
struct GeometryDrawParts;
struct RenderViewResources;
struct RenderWaterInput;
/// @return Horizon の水面と水中アトラスが共有する local XZ 範囲。無効設定なら false。
/// @note カメラの far clip とカメラ周辺の光路を包む。
/// @see Docs/design/water-surface-quality.md Horizon の水面と水中領域。
[[nodiscard]] FBZZ_GRAPHICS_API bool ResolveWaterHorizonRectangle(const RenderWaterInput& input, const Camera& camera,
    math::Vector2& outMin, math::Vector2& outMax);

/// @brief 選択された水面を、選択マスクへ描く。
/// @param[in] parts 描画の束 (共通部分・可視性・ビューごとの資源・資源の申告)。
/// @param[in] water 水の計画 (媒質を使う見込みか)。切り取り領域を持つ水面の描画に使う。
/// @param[in] ssr SSR の設定。水面のカメラ定数へ有効フラグを渡す。
/// @param[in,out] out 統計と提出数の書き込み先。
/// @note 選択の輪郭を描くビューかどうか (selectionOutlineEnabled) は、呼び出し側が確かめてから呼ぶ。
FBZZ_GRAPHICS_API void WaterSelectionMaskSystem(const GeometryDrawParts& parts, const RenderWaterState& water, const SSRSettings& ssr,
    RenderPassOutputs& out);

/// @brief 抽出済みの水面を HDR へ描くパス。
/// @note RenderPassWith で書いたパス。RenderPipeline::`AddPass<WaterRenderPass>()` で登録する。
class WaterRenderPass final : public RenderPassWith<WaterRenderPass> {
public:
    /// @brief 計画 (Setup) が読む部品。
    struct Plan {
        const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
    };
    /// @brief 記録 (Run) が読む部品。可視性・描画方式・ワイヤーフレームの判定は core.Visibility() から読む。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源・カメラ・描画を許すレイヤー・シーン入力。
        RenderViewResources& view; ///< このビューの資源。屈折用のシーン色・深度の作業 RT を確保して書く。
        const RenderEnvironmentState& environment; ///< IBL (空反射) とライトプローブ。
        const RenderPassResourceAccess& access; ///< パス資源への経路 (水の媒質の失敗の記録)。
        const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
        const RenderWaterState& water; ///< 水の媒質を使うか。
        const SSRSettings& ssr; ///< 水面のカメラ定数へ渡す SSR の有効フラグ。
    };

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(WaterRenderPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
