/// @file    ParticleBillboards.cpp
/// @brief   粒子と履歴点を共有インデックスバッファに対応する描画入力へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-11-22
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>

namespace fbzz::renderer {
namespace {

void AppendParticleBillboard(std::vector<ParticleVertex>& vertices, const math::Vector3& center,
    const math::Vector3& velocity, float size, const math::Vector4& color, const Particle& source)
{
    // 粒子 1 つを、板 (ビルボード: 常にカメラへ向く四角形) の頂点 4 つとして頂点配列へ追加する関数 (頂点バッファー用)。
    // 4 つの頂点は同じ中心・大きさ・色を持ち、UV (テクスチャの座標) の角だけが違う。実際の角の位置はシェーダーが中心から広げて作る。
    // 四角形の 4 つの角の UV 座標。左上、右上、左下、右下の順。
    constexpr float UV_CORNERS[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    ParticleVertex vertex{
        .center = {center.x, center.y, center.z},
        .uv = {},
        .color = {color.x, color.y, color.z, color.w},
        .size = size,
        .rotation = source.rotation,
        .uvRect = {source.uvRect.x, source.uvRect.y, source.uvRect.z, source.uvRect.w},
        .velocity = {velocity.x, velocity.y, velocity.z},
        .nextUvRect = {source.nextUvRect.x, source.nextUvRect.y, source.nextUvRect.z, source.nextUvRect.w},
        .spriteBlend = source.spriteBlend,
    };
    // 同じ内容の頂点を、UV だけ変えて 4 回追加する。
    for (const auto& corner : UV_CORNERS) {
        vertex.uv[0] = corner[0];
        vertex.uv[1] = corner[1];
        vertices.push_back(vertex);
    }
}

void AppendParticleBillboard(std::vector<ParticleBillboardInstance>& instances, const math::Vector3& center,
    const math::Vector3& velocity, float size, const math::Vector4& color, const Particle& source)
{
    // 粒子 1 つを、板 1 枚ぶんのインスタンス (1 レコード) として追加する関数 (インスタンス用)。頂点 4 つを作る代わりにレコード 1 つで済み、GPU へ送るデータが少ない。
    instances.push_back({
        .center = center,
        .size = size,
        .velocity = velocity,
        .rotation = source.rotation,
        .color = color,
        .uvRect = source.uvRect,
        .nextUvRect = source.nextUvRect,
        .spriteBlend = source.spriteBlend,
    });
}

template<bool LOCAL_SPACE, class Output>
int BuildParticleBillboardsInSpace(ParticleDrawRange particles, const ParticleTrailSettings& trail,
    const math::Vector4& trailTint, int trailPoints, Output& output,
    const ParticleBillboardTransform* localToWorld)
{
    // 粒子と、その履歴の点 (トレイル: 動いた跡) を、板のデータへ変換する本体。LOCAL_SPACE が true なら、粒子の位置をエミッターの座標系からワールドへ変換する。
    // 作った板の数を返す。1 度に描ける数の上限 (kMaxParticleDraw) で打ち切る。
    // 位置をワールド空間へ変換する小さな関数 (ラムダ)。ローカル空間なら、拡大縮小 → 回転 → 平行移動の順に変換する。ワールド空間ならそのまま返す。
    const auto transformPoint = [localToWorld](const math::Vector3& point) {
        if constexpr (LOCAL_SPACE) {
            const auto& scale = localToWorld->scale;
            const math::Vector3 scaled{point.x * scale.x, point.y * scale.y, point.z * scale.z};
            return localToWorld->position + localToWorld->rotation * scaled;
        } else {
            return point;
        }
    };
    int quadCount = 0;
    // 粒子を 1 つずつ見て、本体の板と、トレイルの板を追加する。
    for (std::size_t particleIndex = 0; particleIndex < particles.Size() && quadCount < kMaxParticleDraw; ++particleIndex) {
        const auto& particle = particles[particleIndex];
        auto velocity = particle.velocity;
        // ストレッチ用の速度は向きだけを変え、エミッターの拡縮を掛けない。
        if constexpr (LOCAL_SPACE) {
            velocity = localToWorld->rotation * velocity;
        }
        // まず粒子本体の板を追加する。
        AppendParticleBillboard(output, transformPoint(particle.position), velocity, particle.size, particle.color, particle);
        ++quadCount;

        // この粒子が実際に持っているトレイルの点の数 (設定した点数が上限) だけ、トレイルの板を追加する。
        const int usedTrail = (std::min)(static_cast<int>(particle.trailCount), trailPoints);
        for (int index = 0; index < usedTrail && quadCount < kMaxParticleDraw; ++index) {
            // 履歴がまだ満杯でなくても、幅と不透明度は設定した全点数を基準に減衰させる。
            const float fade = 1.0f - static_cast<float>(index + 1) / static_cast<float>(trailPoints + 1);
            // トレイルの幅と不透明度を、最小値 (trailWidthScale / trailAlphaScale) から 1 の間で、古い点ほど小さく (薄く) なるように補間する。
            const float width = trail.trailWidthScale + (1.0f - trail.trailWidthScale) * fade;
            const float alpha = trail.trailAlphaScale + (1.0f - trail.trailAlphaScale) * fade;
            // トレイルの色は、粒子の色にトレイル用の色味 (trailTint) を掛け、アルファに薄さを掛けて作る。
            const math::Vector4 color{
                particle.color.x * trailTint.x, particle.color.y * trailTint.y,
                particle.color.z * trailTint.z, particle.color.w * trailTint.w * alpha,
            };
            AppendParticleBillboard(output, transformPoint(particle.trailPoints[static_cast<std::size_t>(index)]),
                velocity, particle.size * width, color, particle);
            ++quadCount;
        }
    }
    return quadCount;
}

/// @brief リボン用の点は別のパスが描くため、ビルボードへ変換する点だけを数える。
int BillboardTrailPoints(const ParticleTrailSettings& trail)
{
    // 頂点に変換する履歴の点の数を返す。リボンで描く設定のときは、別のパスが描くので 0。点の数は 1 から上限の間に収める。
    return trail.trailEnabled && !trail.trailRibbon
        ? std::clamp(trail.trailPointCount, 1, kMaxParticleTrailPoints) : 0;
}

int BuildParticleBillboardsImpl(ParticleDrawRange particles, const ParticleTrailSettings& trail,
    const math::Vector4& trailTint, std::vector<ParticleVertex>& vertices, const ParticleBillboardTransform* localToWorld)
{
    // 頂点バッファー用の板を作る共通の処理。頂点の配列を空にして、確保し直してから、座標系の指定の有無で変換のある版・無い版を呼び分ける。
    vertices.clear();
    // 1 粒子につき頂点 4 つ。最大数を超えない分だけ先に確保して、追加のたびのメモリ再確保を避ける。
    vertices.reserve((std::min)(particles.Size(), static_cast<std::size_t>(kMaxParticleDraw)) * 4);
    const int trailPoints = BillboardTrailPoints(trail);
    if (localToWorld) {
        return BuildParticleBillboardsInSpace<true>(particles, trail, trailTint, trailPoints, vertices, localToWorld);
    }
    return BuildParticleBillboardsInSpace<false>(particles, trail, trailTint, trailPoints, vertices, nullptr);
}

}

int BuildParticleBillboards(std::span<const Particle> particles, const ParticleTrailSettings& trail,
    const math::Vector4& trailTint, std::vector<ParticleVertex>& vertices, const ParticleBillboardTransform* localToWorld)
{
    // 頂点バッファー用の板を作る入口。座標系の変換を指定できる版 (エミッターのローカル座標をワールドへ変換する)。
    return BuildParticleBillboardsImpl({particles, {}}, trail, trailTint, vertices, localToWorld);
}

int BuildParticleBillboards(ParticleDrawRange particles, const ParticleTrailSettings& trail,
    const math::Vector4& trailTint, std::vector<ParticleVertex>& vertices)
{
    // 頂点バッファー用の板を作る入口。変換なし (ワールド座標の粒子) の版。
    return BuildParticleBillboardsImpl(particles, trail, trailTint, vertices, nullptr);
}

int BuildParticleBillboardInstances(ParticleDrawRange particles, const ParticleTrailSettings& trail,
    const math::Vector4& trailTint, std::vector<ParticleBillboardInstance>& instances)
{
    // インスタンス用の板を作る入口。ワールド空間の粒子として処理する。
    instances.clear();
    instances.reserve((std::min)(particles.Size(), static_cast<std::size_t>(kMaxParticleDraw)));
    return BuildParticleBillboardsInSpace<false>(
        particles, trail, trailTint, BillboardTrailPoints(trail), instances, nullptr);
}

}
