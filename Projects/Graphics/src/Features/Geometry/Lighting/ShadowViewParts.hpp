/// @file    ShadowViewParts.hpp
/// @brief   影の補助関数 (caster の収集・静的キャッシュ・タイル描画) が読む部品への参照の束。
/// @author  Hasegawa Jin
/// @date    2026-12-11

/// @note 値は持たず、ビューの入力 (RenderViewInputs) がすでに持つ部品への参照だけを持つ。同じ項目を別に保存しない。
/// @note 影の補助関数は RenderViewInputs 全体ではなく、この束 (または可視性だけでよいなら ViewVisibility) を受ける。
/// @note 読む部品: 描画の束 (可視性・ビュー別資源・環境・資源の申告)・影の状態 (静的影キャッシュ・ベイク済み深度)。
/// @note 照明の入力は `draw.visibility.core.PassInputs().Lighting()`、資源の持ち主は `draw.visibility.core.Owner<T>()` で読む。
#pragma once
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/Context/RenderShadowState.hpp>

namespace fbzz::renderer {

/// @brief 影の補助関数が読む部品への const 参照の束。
/// @note 参照先は ctx (RenderViewInputs) が持つ部品そのもの。束より長く生きること。
/// @see Docs/design/graphics-library.md
struct ShadowViewParts {
    /// @param[in] ctx このビューの入力 (古い形のパス・テスト用)。ShadowViewParts より長く生きること。
    explicit ShadowViewParts(const RenderViewInputs& ctx) : draw(ctx), state(ctx) {}
    /// @param[in] drawParts 描画の束。
    /// @param[in] shadowState 影の状態。
    ShadowViewParts(const GeometryDrawParts& drawParts, const RenderShadowState& shadowState) : draw(drawParts), state(shadowState) {}

    GeometryDrawParts draw; ///< 描画の束 (可視性・ビュー別資源・環境・資源の申告)。
    const RenderShadowState& state; ///< 静的影キャッシュとベイク済みの方向光深度の状態。
};

} // namespace fbzz::renderer
