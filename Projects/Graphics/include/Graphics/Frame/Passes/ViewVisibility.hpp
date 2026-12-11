/// @file    ViewVisibility.hpp
/// @brief   「このビューで物を描くか」を決める判定 (レイヤー・視錐台・距離・遮蔽) と、描画の束ねが読む部品への参照の束。
/// @author  Hasegawa Jin
/// @date    2026-12-11

/// @note 値は持たず、ビューの入力 (RenderViewInputs) がすでに持つ部品への参照だけを持つ。同じ項目を別に保存しない。
/// @note 読む部品: 共通部分 (ViewCore: カメラ・資源・レイヤー・配置)・カリング設定・遮蔽の状態・水の計画・設定の節 3 つ (計画・ジオメトリ・グラフ)。
/// @note IsViewOccluded・IsViewAabbOccluded・IsViewOcclusionCurrent・IsRenderObjectVisible・InstanceBatcher がこの束を受ける。
/// @note RenderPassWith のパスは Inputs に `const ViewCore& core` を書き、`core.Visibility()` で受け取る。
/// @note 古い形のパスは `const ViewVisibility visibility{ctx};` と書いて関数の先頭で 1 回だけ作る (参照 7 つの束で、作る費用は無視できる)。
#pragma once
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/Settings/GeometrySettings.hpp>
#include <Graphics/Frame/View/Settings/RenderGraphSettings.hpp>
#include <Graphics/Frame/View/Settings/RenderPlanSettings.hpp>

namespace fbzz::renderer {

/// @brief 可視性の判定と描画の束ねが読む部品への const 参照の束。
/// @note 参照先は ctx (RenderViewInputs) が持つ部品そのもの。束より長く生きること。
/// @see Docs/design/graphics-library.md
struct ViewVisibility {
    /// @param[in] ctx このビューの入力。ViewVisibility より長く生きること。
    explicit ViewVisibility(const RenderViewInputs& ctx)
        : core(ctx), culling(ctx), occlusion(ctx), water(ctx),
          plan(ReadPart<RenderPlanSettings>(ctx)), geometry(ReadPart<GeometrySettings>(ctx)), graph(ReadPart<RenderGraphSettings>(ctx)) {}

    ViewCore core; ///< 共通部分。カメラ・資源の管理器・描画を許すレイヤー・ビューの配置 (解像度・視錐台)・シーン入力を読む窓口。
    const RenderCullingState& culling; ///< 視錐台・距離・極小物のカリング設定。
    const RenderOcclusionState& occlusion; ///< 遮蔽器と、遮蔽の準備をしたときの条件の記録。
    const RenderWaterState& water; ///< 水の計画 (遮蔽の準備の照合に、媒質を使う見込みかを含める)。
    const RenderPlanSettings& plan; ///< 描画パイプラインと表示モード (遮蔽の準備の照合に含める)。
    const GeometrySettings& geometry; ///< 描画方式・GPU インスタンス化 (遮蔽の準備の照合と、描画の束ねが読む)。
    const RenderGraphSettings& graph; ///< パスごとの上書き (遮蔽の準備の照合に含める)。
};

/// @brief ViewCore から ViewVisibility を作る (RenderPassWith のパスが `in.core.Visibility()` と書く入口)。
/// @return core と同じ入力を指す参照の束。
inline ViewVisibility ViewCore::Visibility() const
{
    return ViewVisibility{m_ctx};
}

}
