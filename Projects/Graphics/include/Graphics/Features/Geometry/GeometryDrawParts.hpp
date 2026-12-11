/// @file    GeometryDrawParts.hpp
/// @brief   メッシュ・配置物・地形・繊維を描く補助関数が読む部品への参照の束 (可視性の束 + ビューの資源 + 環境の状態)。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 値は持たず、ビューの入力 (RenderViewInputs) がすでに持つ部品への参照だけを持つ。同じ項目を別に保存しない。
/// @note 可視性だけでよい関数は ViewVisibility、影の関数は ShadowViewParts (中にこの束を持つ) を受ける。この束は「描画コールを組み立てる」関数が受ける。
/// @note 読む部品: 可視性の束 (共通部分・カリング・遮蔽・水の計画・設定の節)・ビューごとの資源・環境の状態 (IBL・ライトプローブ・面撮影の b8)・パス資源への経路。
/// @note 資源の持ち主 (CommonRenderResources・ShadowResources など) は `visibility.core.Owner<T>()`、照明の入力は `visibility.core.PassInputs().Lighting()` で読む。
/// @note RenderPassWith のパスは Inputs に 5 つの部品を書いて `GeometryDrawParts{in.core, in.view, in.environment, in.access, in.screenSpace}` と作る。
/// @note 古い形のコード (テスト・撮影) は `GeometryDrawParts{ctx}` と書いて、関数の先頭で 1 回だけ作る。
#pragma once
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/CaptureView.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>

namespace fbzz::renderer {

/// @brief 描画コールを組み立てる補助関数が読む部品への const 参照の束。
/// @note 参照先は ctx (RenderViewInputs) が持つ部品そのもの。束より長く生きること。
/// @see Docs/design/graphics-library.md
struct GeometryDrawParts {
    /// @param[in] ctx このビューの入力。GeometryDrawParts より長く生きること。
    /// @note viewResources が null (ViewPipeline を通らない単体テスト) のときは、何も用意していない空の資源を指す。
    explicit GeometryDrawParts(const RenderViewInputs& ctx)
        : visibility(ctx), view(ReadPart<RenderViewResources>(ctx)), environment(ctx), access(ctx), screenSpace(ctx) {}

    /// @param[in] capture 撮影 (入れ子のビュー) の窓口。GeometryDrawParts より長く生きること。
    /// @note 撮影の中で配置物などを描く関数 (ExecuteInstanceCapture) が、撮影の入力の部品から束を作る。
    explicit GeometryDrawParts(const CaptureView& capture)
        : GeometryDrawParts(capture.Core(), capture.Part<RenderViewResources>(), capture.Part<RenderEnvironmentState>(),
              capture.Part<RenderPassResourceAccess>(), capture.Part<RenderScreenSpaceState>()) {}

    /// @param[in] core このビューの共通部分。
    /// @param[in] viewResources このビューの資源。
    /// @param[in] environmentState 環境の状態。
    /// @param[in] resourceAccess パス資源への経路。
    /// @param[in] screenSpaceState 画面空間 AO・接触影の出力と、GBuffer の深度の状態。
    GeometryDrawParts(const ViewCore& core, const RenderViewResources& viewResources,
        const RenderEnvironmentState& environmentState, const RenderPassResourceAccess& resourceAccess,
        const RenderScreenSpaceState& screenSpaceState)
        : visibility(core.Visibility()), view(viewResources), environment(environmentState), access(resourceAccess),
          screenSpace(screenSpaceState) {}

    ViewVisibility visibility; ///< 可視性の束 (共通部分・カリング・遮蔽・水の計画・設定の節)。
    const RenderViewResources& view; ///< このビューの資源 (拡張グラフィックスの定数バッファ・水の媒質の表・粒子の退避先など)。
    const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
    const RenderPassResourceAccess& access; ///< パス資源への経路 (水の媒質・界面の失敗の記録を引く)。
    const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力 (前方描画の束縛 t23/t24 が読む)。
};

/// @brief RenderPassWith のパスが Inputs に書く、描画の束の 5 つの部品。`using Inputs = GeometryPassInputs;` と書いて使う。
/// @note Run の先頭で `in.Parts()` を呼ぶと GeometryDrawParts になる。部品が増えるパスは、この 5 つを持つ自前の Inputs を書く。
struct GeometryPassInputs {
    const ViewCore& core; ///< 描画の記録・資源・カメラ・描画を許すレイヤー・シーン入力。
    const RenderViewResources& view; ///< このビューの資源。
    const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
    const RenderPassResourceAccess& access; ///< パス資源への経路。
    const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力。

    /// @return 5 つの部品から作った描画の束。
    [[nodiscard]] GeometryDrawParts Parts() const { return GeometryDrawParts{core, view, environment, access, screenSpace}; }
};

} // namespace fbzz::renderer
