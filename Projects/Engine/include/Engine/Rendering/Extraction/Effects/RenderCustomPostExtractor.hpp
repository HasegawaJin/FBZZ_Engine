/// @file    RenderCustomPostExtractor.hpp
/// @brief   カスタムポスト処理の解決済み入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::scene {

struct RenderViewInputs;

/// @brief カスタムポスト処理が使う材質とシェーダーを描画入力へ反映する。
/// @param[in,out] context このビューの設定と描画資源。材質の GPU 資源を更新する。
/// @param[in,out] output カスタムポスト処理の入力先。
FBZZ_ENGINE_API void CollectCustomPostInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output);

/// @brief アセットセッション終了時にカスタムポスト処理の材質キャッシュを空にする。
FBZZ_ENGINE_API void ReleaseCustomPassMaterialCache();

} // namespace fbzz::scene
