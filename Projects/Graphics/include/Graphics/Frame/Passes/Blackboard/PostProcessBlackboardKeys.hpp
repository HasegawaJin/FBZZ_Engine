/// @file    PostProcessBlackboardKeys.hpp
/// @brief   ポストプロセスのチェーンが「直前の結果」を後段へ渡すブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

namespace fbzz::renderer::bbkey {

/// @note 書き手は CompositePass・TaaPass・LDR のカスタム効果・選択輪郭 (今のチェーンの出力を書いたパス)。登録順に直列化される。
/// @note 読み手は PostProcessOutputPass (FXAA とコピー)。書き手が載らないフレームは無効ハンドルとして読める。
inline constexpr BlackboardKey<ResourceHandle<TextureTag>> FXAA_INPUT{ "fxaaInput" }; ///< FXAA またはコピーが読む、直前までのポストプロセス結果のテクスチャ。
/// @note 書き手は CompositePass・TaaPass・LDR のカスタム効果。読み手は次の LDR のカスタム効果と選択輪郭で、無効ハンドルなら LDR の資源を読む。
inline constexpr BlackboardKey<ResourceHandle<TextureTag>> POST_PROCESS_INPUT{ "postProcessInput" }; ///< ポストプロセス段が読む、直前の結果のテクスチャ。

}
