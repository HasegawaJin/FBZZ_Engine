/// @file    TerrainGpuSelection.hpp
/// @brief   地形パッチの GPU 間接描画 (LOD と視錐台の GPU 選択) の準備と、描画呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Effects/Surfaces/RenderTerrainInput.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Visibility/GpuGeometrySelection.hpp>
#include <Math/Geometry/Frustum.hpp>

namespace fbzz::renderer {

struct ComputeCall;
struct RenderPassContext;

/// @brief 色・影の描画が GPU 間接描画の経路を使う設定か。色と影は同じカメラ駆動の LOD 方針を、別の視錐台で使う。
/// @param[in] ctx カリングと描画モードの設定を持つパスの文脈。
[[nodiscard]] bool UsesGpuIndirectTerrain(const RenderPassContext& ctx);

/// @brief 地形 1 枚の GPU 選択を準備し、間接描画の引数を作る。
/// @param[in,out] ctx 描画の文脈。LOD は描画しているカメラで決め、可視判定だけ frustum を使う。
/// @param[in] input 選択の対象の地形。
/// @param[in] frustum 可視判定に使う視錐台 (ワールド空間)。
/// @param[out] output 間接描画の引数の場所。成功したときだけ書く。
/// @param[in] selection 真なら LOD を選ばず最も細かい LOD だけを候補にする。
/// @param[in,out] deferred 非 null なら選択を即時には実行せず、この ComputeCall へ記録する。
/// @return 準備できたなら true。GPU 経路を使えない設定や資源のときは false で、呼び出し側が CPU の描画へ戻す。
[[nodiscard]] bool PrepareTerrainGpu(RenderPassContext& ctx, const RenderTerrainInput& input,
    const math::Frustum& frustum, GpuGeometryDispatch& output, bool selection = false, ComputeCall* deferred = nullptr);

/// @brief GPU 選択の結果 (間接描画の引数) をパッチの描画呼び出しへ束縛する。
/// @param[in,out] call 書き換える描画呼び出し。
/// @param[in] input パッチを持つ地形。共有の高さ格子・パッチ表・索引を束縛する。
/// @param[in] dispatch PrepareTerrainGpu が作った間接描画の引数。
/// @param[in] patchIndex input.patches 内のパッチの添字。
/// @param[in] shader GPU 間接描画のシェーダー。
void BindTerrainGpu(DrawCall& call, const RenderTerrainInput& input,
    const GpuGeometryDispatch& dispatch, size_t patchIndex, ResourceHandle<ShaderTag> shader);

} // namespace fbzz::renderer
