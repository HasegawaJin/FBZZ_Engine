/// @file    RenderDirectLightmaps.hpp
/// @brief   ビューに有効な静的直接照度の描画入力を公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#pragma once

namespace fbzz::renderer { struct RenderScene; }
namespace fbzz::scene {
struct RenderPassContext;

/// @brief 受光メッシュ・静的遮蔽物・ライトを照合し、このビューへ利用できる組だけを登録する。
/// @param[in,out] context 対象シーンと GPU 資源管理器。
/// @param[in,out] output 抽出済みのビュー描画スナップショット。
void ExtractDirectLightmaps(RenderPassContext& context, renderer::RenderScene& output);
}
