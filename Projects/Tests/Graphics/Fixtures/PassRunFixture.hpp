/// @file    PassRunFixture.hpp
/// @brief   RenderPassWith のパスを、レンダーグラフを通さずに 1 回だけ記録するテスト用の補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::renderer_test {

/// @brief パスの記録 (Execute) だけを呼ぶ。Setup は呼ばず、申告した資源の確認もしない。
/// @tparam Pass パスの型。`Execute(PassResources&, const Ctx&, RenderPassOutputs&)` を持つこと (Graphics の IRenderPass も Engine の IRenderPass も可)。
/// @tparam Ctx 入力の型 (renderer::RenderViewInputs か scene::RenderViewInputs)。`Res()` を持つこと。
/// @param[in,out] pass 記録するパス。
/// @param[in] ctx 当該ビューの入力。
/// @param[in,out] out 統計と提出数の書き込み先。
/// @note 以前の `ExecuteXxx(ctx, out)` と同じく、ctx.passResources が空のままでも ctx.Res() の取得器で記録する。
template <class Pass, class Ctx>
void ExecutePassOutsideGraph(Pass& pass, const Ctx& ctx, renderer::RenderPassOutputs& out)
{
    auto resources = ctx.Res();
    pass.Execute(resources, ctx, out);
}

} // namespace fbzz::renderer_test
