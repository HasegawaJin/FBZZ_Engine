/// @file    ParticleDrawOrder.hpp
/// @brief   CPU 粒子をビューから見た遠い順に並べ、描画予算の分だけ選ぶ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <span>
#include <vector>

namespace fbzz::renderer {

/// @brief 描画順を求めるときの作業領域。呼び出しをまたいで確保済みの容量を再利用する。
struct ParticleOrderScratch {
    std::vector<std::size_t> order; ///< 現ビューで並べ替えた粒子の添字。
    std::vector<float> distanceSquared; ///< 粒子の元の添字ごとのカメラ距離の二乗 [m²]。
};

/// @brief 描画予算にかかる粒子を、カメラから遠い順 (奥から手前) に選ぶ。
/// @param[in] particles 候補の粒子。ワールド座標の位置を持つ。
/// @param[in] drawCount 描画予算 (粒子数)。粒子数を超えたら粒子数に切り詰める。
/// @param[in] sortMode BackToFront 以外なら並べ替えず、入力順の先頭から予算分を返す。
/// @param[in] cameraPosition ビューのカメラのワールド座標 [m]。
/// @param[in,out] scratch 作業領域。返す範囲の添字列はこの領域を指すので、次の呼び出しまで保持すること。
/// @return 予算を適用する前の全候補を並べ替えてから、先頭 drawCount 個を選んだ範囲。
[[nodiscard]] FBZZ_GRAPHICS_API ParticleDrawRange OrderParticlesForDraw(std::span<const Particle> particles,
    std::size_t drawCount, ParticleSortMode sortMode, const math::Vector3& cameraPosition,
    ParticleOrderScratch& scratch);

} // namespace fbzz::renderer
