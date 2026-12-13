/// @file    StaticShadowCache.hpp
/// @brief   影の静的深度キャッシュ (方向光カスケード・Spot / Point タイル) を更新する関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 影パス内部のヘッダー。公開 API ではない。
#pragma once
#include "ShadowCaster.hpp"
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Passes/Context/RenderShadowState.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <span>
#include <vector>

namespace fbzz::renderer::shadow_detail {

/// @brief 静的な方向光の深度を、内容が変わったカスケードだけ描き直す。
/// @param[in] visibility 可視性の束 (コマンド・資源・照明の入力)。
/// @param[in] state 静的影キャッシュの状態 (前回の署名と再利用マスク)。
/// @param[in,out] out 今回の更新マスク・署名・準備済みマスクの書き込み先。
/// @param[in] casters 光源に近い順に並んだ caster。
/// @param[in] cacheAtlas 静的深度を持つアトラス。
/// @param[in] cascadeCount 方向光のカスケード数。
/// @note out.staticShadowCache.cascadeMask (ShadowPass が入力の値から決めた、このフレームに使うカスケード) が 0 なら何もしない。
using CachedInstanceIndices = std::array<std::vector<uint32_t>, kMaxShadowCascades>;
void UpdateStaticDirectionalShadowDepth(const ShadowViewParts& parts, RenderPassOutputs& out, const std::vector<ShadowCaster>& casters,
    ResourceHandle<RenderTargetTag> cacheAtlas, int cascadeCount, CachedInstanceIndices& cachedInstances);

/// @brief 同じライト投影・同じ静的形状が入っているタイルだけを再利用する。
/// @param[in] visibility 可視性の束 (コマンド・資源)。
/// @param[in] state 固定 Spot の静的影キャッシュの状態。
/// @param[in,out] out 今回の準備結果の書き込み先。
/// @param[in] views Spot / Point のビュー。
/// @param[in,out] casters caster。バッファ版が取れない形状は punctualCache を落とす。
/// @return 静的深度のテクスチャ。キャッシュを使えないときは無効なハンドル。
ResourceHandle<TextureTag> PrepareStaticPunctualDepth(const ViewVisibility& visibility, const RenderShadowState& state, RenderPassOutputs& out,
    std::span<const PunctualShadowView> views, std::vector<ShadowCaster>& casters);

} // namespace fbzz::renderer::shadow_detail
