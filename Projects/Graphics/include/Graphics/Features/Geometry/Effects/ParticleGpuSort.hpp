/// @file    ParticleGpuSort.hpp
/// @brief   GPU 粒子のソートに必要なバッファ容量とシェーダー定数。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp>
#include <cstddef>

namespace fbzz::renderer {

struct RenderPassHandles;

/// @brief GPU 粒子のソート段へ渡す定数。
/// @note Rendering/ParticleSortCommon.hlsli の GpuParticleSortCB と配置を揃える。
struct GpuParticleSortCB {
    math::Vector3 cameraPos{}; ///< ビューのカメラのワールド座標 [m]。
    uint32_t aliveCount = 0; ///< 粒子プールの要素数。それ以降の添字はパディングを指す。
    uint32_t paddedCount = 0; ///< パディングを含むソート対象の要素数。
    uint32_t backToFront = 0; ///< カメラから遠い順に並べる場合は 1。
    uint32_t stageK = 0; ///< このソート段で整列する範囲の要素数。
    uint32_t stageJ = 0; ///< このソート段で比較する 2 要素の添字の差。
};
/// @brief HLSL 側で定数バッファが占めるサイズ [bytes]。
inline constexpr std::size_t PARTICLE_SORT_CONSTANT_BYTES = 32;
static_assert(sizeof(GpuParticleSortCB) == PARTICLE_SORT_CONSTANT_BYTES);

/// @note 1 スレッドグループで処理する要素数。ParticleSortCommon.hlsli の PARTICLE_SORT_BLOCK と揃える。
inline constexpr std::uint32_t PARTICLE_SORT_BLOCK = 256u;

/// @brief GPU 粒子のソートに必要なバッファの要素数を求める。
/// @param[in] mode ビューに対する並べ替え設定。
/// @param[in] particleCapacity GPU 粒子プールの要素数。
/// @param[in] handles このビューで利用できるソートシェーダーのハンドル。
/// @return ソート無効、粒子なし、またはシェーダー不足なら 0。それ以外は 1 グループ以上で 2 のべき乗。
[[nodiscard]] FBZZ_GRAPHICS_API uint32_t GetGpuParticleSortCapacity(
    ParticleSortMode mode, int particleCapacity, const RenderPassHandles& handles);

} // namespace fbzz::renderer
