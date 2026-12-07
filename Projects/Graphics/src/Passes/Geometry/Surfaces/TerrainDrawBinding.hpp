/// @file    TerrainDrawBinding.hpp
/// @brief   地形パッチの描画呼び出しに共通する束縛と、色・GBuffer 描画のシェーダー・PSO の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Effects/Surfaces/RenderTerrainInput.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassContext;
struct TerrainRasterResources;

/// @brief バッファが生存しているかを登録簿の世代だけで確かめる。描画の記録の完了は待たない。
/// @param[in,out] resources バッファの登録簿を持つ ResourceManager。
/// @param[in] handle 確かめるバッファ。
/// @return 生存していれば true。
[[nodiscard]] bool HasTerrainBuffer(ResourceManager& resources, ResourceHandle<BufferTag> handle);

/// @brief 最も細かい LOD をトライアングルストリップで描く設定のとき、描画呼び出しをストリップへ書き換える。
/// @param[in] ctx 描画設定 (rasterGeometryMode) を持つパスの文脈。
/// @param[in] patch ストリップ用の索引を持つパッチ。
/// @param[in] lod 選んだ LOD。0 以外では何もしない。
/// @param[in,out] call 書き換える描画呼び出し。ストリップを使えない場合は変えない。
void BindTerrainStrip(const RenderPassContext& ctx, const RenderTerrainPatch& patch, int lod, DrawCall& call);

/// @brief 地形の色・GBuffer 描画が引くシェーダーと PSO 記述を Shared 資源へ揃える。Execute と PSO の要求が同じ資源を使う。
/// @param[in,out] resources 資源の作成先。
/// @param[in,out] terrainRaster 地形の描画資源の持ち主。足りないものだけ作る。
void PrepareTerrainColorPipelines(ResourceManager& resources, TerrainRasterResources& terrainRaster);

} // namespace fbzz::renderer
