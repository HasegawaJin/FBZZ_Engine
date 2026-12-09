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
    // 粒子の描画順を決める関数。後ろ (カメラから遠い側) から手前へ描く設定のときは、カメラからの距離の遠い順に並べた番号の表を作る。
    // 透明な粒子は、奥から描かないと色の混ざり方が正しくならないため。drawCount は描く数の予算で、遠い方からその数だけ選ぶ。
    // 並べ替えが不要な場合 (描く数が 0、並べ替え設定でない、粒子が 1 個以下) は、元の順序のまま先頭から count 個を返す。
    const auto count = (std::min)(drawCount, particles.size());
    if (count == 0 || sortMode != ParticleSortMode::BackToFront || particles.size() <= 1) {
        return {particles.first(count), {}};
    }

    // 予算を適用する前に、このカメラから見た全候補の描画順を求める。
    auto& order = scratch.order;
    auto& distanceSquared = scratch.distanceSquared;
    order.resize(particles.size());
    // 番号の表を 0, 1, 2, ... で初期化する。粒子の並びそのものは動かさず、番号だけを並べ替える。
    std::iota(order.begin(), order.end(), std::size_t{0});
    distanceSquared.resize(particles.size());
    // 粒子ごとの、カメラまでの距離の 2 乗を計算する。大小の比較だけなら、平方根を取らない 2 乗のままで足りて速い。
    std::transform(particles.begin(), particles.end(), distanceSquared.begin(),
        [cameraPosition](const Particle& particle) { return (particle.position - cameraPosition).LengthSq(); });
    // 距離の 2 乗が大きい順 (遠い順) に、番号を並べ替える。
    std::sort(order.begin(), order.end(), [&distanceSquared](std::size_t left, std::size_t right) {
        return distanceSquared[left] > distanceSquared[right];
    });
    return {particles, std::span<const std::size_t>{order}.first(count)};
}

} // namespace fbzz::renderer
