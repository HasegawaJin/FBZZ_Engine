/// @file    ViewTransients.hpp
/// @brief   ビューの中間資源 (HDR・LDR・マスク・ブルーム・AO など) を、レンダーグラフの一時資源として申告する関数。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#pragma once
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/RHI/Resources/Format.hpp>

#include <cstdint>

namespace fbzz::renderer {
struct RenderViewInputs;
}

namespace fbzz::renderer::view_pipeline_detail {

/// @brief 描画先 1 枚ぶんの一時資源の記述を、画素数と描画先の記述から作る。
/// @param[in] width 幅 [px]。
/// @param[in] height 高さ [px]。
/// @param[in] target 色面の数・形式・深度・ステンシルを表す描画先の記述。
/// @return DeclareTransientTarget へ渡せる記述。
[[nodiscard]] RenderGraphResourceDesc TransientTargetDesc(uint32_t width, uint32_t height, const RenderTargetDesc& target);

/// @brief Compute 用テクスチャ 1 枚ぶんの一時資源の記述を作る。形式は RGBA16F。
/// @param[in] width 幅 [px]。
/// @param[in] height 高さ [px]。
/// @param[in] allowAliasing 他の資源と同じメモリ領域を共有してよいか。非同期コンピュートで使う資源は false。
/// @return DeclareTransientTexture へ渡せる記述。
[[nodiscard]] RenderGraphResourceDesc TransientTextureDesc(uint32_t width, uint32_t height, bool allowAliasing = true);

/// @brief ビューの中間資源をすべて一時資源として申告する。
/// @param[in,out] pipeline 申告先のグラフ。
/// @param[in] context このビューの描画文脈。設定と、どの効果が有効かを読む。
/// @param[in] view このビューの資源。内部解像度 (width / height) と、LDR・HDR の形を読む。
/// @param[in] screenSpaceReady 画面空間の入力 (深度・法線) が揃っているか。
/// @note 申告しただけでは確保しない。実行されるパスが触る資源だけが、計画の結果として確保される。
void DeclareViewTransients(RenderPipeline& pipeline, const RenderViewInputs& context,
    const RenderViewResources& view, bool screenSpaceReady);

} // namespace fbzz::renderer::view_pipeline_detail
