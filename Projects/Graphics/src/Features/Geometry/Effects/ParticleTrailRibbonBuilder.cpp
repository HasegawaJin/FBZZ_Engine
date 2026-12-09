/// @file    ParticleTrailRibbonBuilder.cpp
/// @brief   パーティクルごとの Trail を、連続した帯 (リボン) の頂点列へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note ビルボードを履歴点へ並べる方式は太くすると粒の連なりが露見するので、履歴点を
/// @note ポリラインとみなして Trail ノードと同じマイター接合で帯を張る。
#include "ParticleTrailRibbonBuilder.hpp"
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>

namespace fbzz::renderer {

const std::vector<TrailVertex>& ParticleTrailRibbonBuilder::Build(
    ParticleDrawRange particles, const ParticleTrailSettings& trail, const math::Vector3& cameraPosition)
{
    // 粒子ごとの履歴の点 (動いた跡) を、連続した帯 (リボン) を描くための頂点の並びへ変換する関数。1 本の帯は、粒子本体の位置から履歴の点へ続く折れ線を、幅を持たせた四角形 (三角形 2 つ = 6 頂点) の連なりにしたもの。
    // 戻り値は内部の配列への参照で、次に Build を呼ぶまで有効。
    m_vertices.clear();
    const int historyPoints = std::clamp(trail.trailPointCount, 1, kMaxParticleTrailPoints);
    // 帯 1 本 = 本体 + 履歴点。線分は historyPoints 本で、各線分が 6 頂点。
    const int segmentsPerParticle = historyPoints;
    // 上限を切った先は「尾が付かない粒子」として静かに落とす。
    const int ribbonParticles = static_cast<int>((std::min)(particles.Size(), static_cast<std::size_t>(MAX_RIBBON_PARTICLES)));
    if (ribbonParticles <= 0 || segmentsPerParticle <= 0) {
        return m_vertices;
    }

    // 必要な頂点数を先に計算して、メモリを一度に確保する。
    const std::uint32_t neededVertices =
        static_cast<std::uint32_t>(ribbonParticles) * static_cast<std::uint32_t>(segmentsPerParticle) * 6u;
    m_vertices.reserve(neededVertices);

    // 粒子を 1 つずつ見て、帯の頂点を作る。
    for (int index = 0; index < ribbonParticles; ++index) {
        const Particle& particle = particles[static_cast<std::size_t>(index)];
        const int used = (std::min)(static_cast<int>(particle.trailCount), historyPoints);
        // 線分を張るには最低 2 点要る。履歴が溜まる前の粒子は帯を持たない。
        if (used < 1) {
            continue;
        }

        // 粒子の位置と、履歴の点を順に並べて折れ線 (ポリライン) にする。
        m_polyline.clear();
        m_polyline.push_back(particle.position);
        for (int point = 0; point < used; ++point) {
            const math::Vector3& raw = particle.trailPoints[static_cast<std::size_t>(point)];
            m_polyline.push_back(raw);
        }
        if (m_polyline.size() < 2) {
            continue;
        }

        // 各点の幅方向。マイター接合そのものは Trail ノードと共通で、粒子リボンは
        // 幅方向を常にカメラ正対で決める。
        // 折れ線の各点で、帯の幅方向 (折れ線に直交する向き) を求める。つなぎ目 (マイター接合) で帯が欠けたり重なったりしないよう、前後の線分の向きから決める。
        BuildRibbonMiterNormals(m_polyline,
            [&](const math::Vector3& direction, const math::Vector3& point) {
                return ComputeCameraFacingRibbonNormal(direction, cameraPosition, point);
            },
            m_normals);

        // 幅。trailRibbonWidth が 0 以下なら粒子サイズを流用する。
        const float baseWidth = trail.trailRibbonWidth > 0.0f
            ? trail.trailRibbonWidth : particle.size;
        const float tailDenominator = static_cast<float>(m_polyline.size() - 1u);
        // 線分ごとに、四角形 (三角形 2 つ) を作る。age は粒子本体側が 1、尾の先端が 0。幅は age に応じて、trailWidthScale (先端の幅の割合) から 1 まで補間する。
        // u は帯の長さ方向のテクスチャ座標。
        for (std::size_t segment = 0; segment + 1u < m_polyline.size(); ++segment) {
            // age は 1 = 粒子本体側 (新しい) / 0 = 尾の先端 (古い)。Trail.hlsl が
            // colorEnd → colorStart の補間に使う。
            const float age0 = 1.0f - static_cast<float>(segment) / tailDenominator;
            const float age1 = 1.0f - static_cast<float>(segment + 1u) / tailDenominator;
            const float half0 = baseWidth
                * math::Lerp(trail.trailWidthScale, 1.0f, age0) * 0.5f;
            const float half1 = baseWidth
                * math::Lerp(trail.trailWidthScale, 1.0f, age1) * 0.5f;
            const float u0 = static_cast<float>(segment) / tailDenominator;
            const float u1 = static_cast<float>(segment + 1u) / tailDenominator;

            const TrailVertex topLeft{ m_polyline[segment] + m_normals[segment] * half0, age0, 0.0f, u0 };
            const TrailVertex bottomLeft{ m_polyline[segment] - m_normals[segment] * half0, age0, 1.0f, u0 };
            const TrailVertex topRight{ m_polyline[segment + 1u] + m_normals[segment + 1u] * half1, age1, 0.0f, u1 };
            const TrailVertex bottomRight{ m_polyline[segment + 1u] - m_normals[segment + 1u] * half1, age1, 1.0f, u1 };
            m_vertices.insert(m_vertices.end(),
                { topLeft, topRight, bottomLeft, bottomLeft, topRight, bottomRight });
        }
    }
    return m_vertices;
}

} // namespace fbzz::renderer
