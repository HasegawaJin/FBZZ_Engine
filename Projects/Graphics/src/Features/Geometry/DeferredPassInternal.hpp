/// @file    DeferredPassInternal.hpp
/// @brief   Deferred 系パス (GBuffer・Forward) が共有する、描画待ちのメッシュ項目の記録。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "RenderScenePassHelpers.hpp"

#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>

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
/// @param[in] in 透明パス (ForwardTransparentPass・DeferredForwardTransparentPass・WaterfallSurfacesPass) が記録で読む部品。
/// @param[in,out] out 統計と提出数の書き込み先。
/// @param[in] waterfalls true なら滝だけを描く。
void RecordForwardTransparency(const ForwardTransparentInputs& in, RenderPassOutputs& out, bool waterfalls);

/// @brief Deferred の流れの中で、GBuffer では描けない不透明物を HDR へ Forward 描画する (インスタンシングの物も含む)。
/// @param[in] parts 描画の束 (可視性・ビューの資源・環境・資源への経路)。
/// @param[in,out] out 統計と提出数の書き込み先。
void RecordDeferredForwardOpaque(const GeometryDrawParts& parts, RenderPassOutputs& out);

/// @brief GBuffer へ不透明メッシュを描く (Deferred 本体と、Forward のプリパスで共通)。
/// @param[in] in GBuffer 系のパスが記録で読む部品。
/// @param[in,out] out 統計と提出数の書き込み先。
void RecordGBufferPass(const GBufferPassInputs& in, RenderPassOutputs& out);

} // namespace fbzz::renderer
