/// @file    DeferredPassInternal.hpp
/// @brief   Deferred 系パス (GBuffer・Forward) が共有する、描画待ちのメッシュ項目の記録。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "RenderScenePassHelpers.hpp"

#include <array>
#include <cstdint>

namespace fbzz::renderer::deferred_detail {

/// @brief 描画待ちのメッシュ 1 項目の記録。描画順を決めるための並べ替えに使う。
struct MeshEntry {
    const renderer::RenderObject* object;  ///< 描画するオブジェクト。
    const renderer::RenderMeshItem* item;  ///< 描画するメッシュ項目。
    float distanceSquared;  ///< カメラからの距離の 2 乗。描画順の整列に使う。
    std::array<uint8_t, 96> params{};  ///< G-Buffer 用に詰めた材質パラメーター (96 バイト)。
};

} // namespace fbzz::renderer::deferred_detail

namespace fbzz::renderer {

/// @brief 透明な物を HDR へ描く。毎回、カメラ・ライト・影の定数を最新にしてから提出する。waterfalls が true なら滝だけを描く。
void ExecuteForwardTransparency(const RenderViewInputs& ctx, RenderPassOutputs& out, bool waterfalls);

} // namespace fbzz::renderer
