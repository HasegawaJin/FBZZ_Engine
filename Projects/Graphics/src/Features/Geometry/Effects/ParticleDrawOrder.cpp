/// @file    ParticleDrawOrder.cpp
/// @brief   CPU 粒子をビューから見た遠い順に並べ、描画予算の分だけ選ぶ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawOrder.hpp"
#include <algorithm>
#include <numeric>

namespace fbzz::renderer {

ParticleDrawRange OrderParticlesForDraw(std::span<const Particle> particles, std::size_t drawCount,
    ParticleSortMode sortMode, const math::Vector3& cameraPosition, ParticleOrderScratch& scratch)
{
    const auto count = (std::min)(drawCount, particles.size());
    if (count == 0 || sortMode != ParticleSortMode::BackToFront || particles.size() <= 1) {
        return {particles.first(count), {}};
    }

    // 予算を適用する前に、このカメラから見た全候補の描画順を求める。
    auto& order = scratch.order;
    auto& distanceSquared = scratch.distanceSquared;
    order.resize(particles.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    distanceSquared.resize(particles.size());
    std::transform(particles.begin(), particles.end(), distanceSquared.begin(),
        [cameraPosition](const Particle& particle) { return (particle.position - cameraPosition).LengthSq(); });
    std::sort(order.begin(), order.end(), [&distanceSquared](std::size_t left, std::size_t right) {
        return distanceSquared[left] > distanceSquared[right];
    });
    return {particles, std::span<const std::size_t>{order}.first(count)};
}

} // namespace fbzz::renderer
