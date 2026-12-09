/// @file    RenderDecalExtractor.hpp
/// @brief   デカールの寿命更新と描画入力の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::scene {

struct RenderViewInputs;
/// @brief デカールの寿命を進め、期限切れを破棄して、見えるデカールの描画入力を output へ追加する。
/// @param[in,out] context ビューの実行文脈。Scene と資源の更新を伴う。
/// @param[out] output 描画入力の追加先。
FBZZ_ENGINE_API void CollectDecalInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output);

/// @brief アセットセッション終了時にデカールの材質キャッシュを空にする。
FBZZ_ENGINE_API void ReleaseDecalMaterialCache();

} // namespace fbzz::scene
