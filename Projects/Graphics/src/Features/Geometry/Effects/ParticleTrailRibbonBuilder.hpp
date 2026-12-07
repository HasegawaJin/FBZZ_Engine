/// @file    ParticleTrailRibbonBuilder.hpp
/// @brief   パーティクルごとの Trail を、連続した帯 (リボン) の頂点列へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <vector>

namespace fbzz::renderer {

/// @brief 粒子の履歴点をポリラインとみなし、Trail ノードと同じマイター接合で帯の頂点を作る。
/// @note 作業用の配列を保持して再利用するので、フレームをまたいで 1 つ使い回す。GPU 資源には触れない。
class ParticleTrailRibbonBuilder {
public:
    /// @brief 1 回の構築で帯にする粒子数の上限。頂点バッファが数十 MB へ膨れるのを防ぐ。
    static constexpr int MAX_RIBBON_PARTICLES = 2048;

    /// @brief 粒子の履歴から帯の頂点列を作る。
    /// @param[in] particles 描画順の粒子。先頭から MAX_RIBBON_PARTICLES 個までが対象。
    /// @param[in] trail 履歴の使用点数・帯の幅・尾の幅の倍率。
    /// @param[in] cameraPosition 帯の幅方向をカメラへ正対させる基準のワールド座標 [m]。
    /// @return 1 線分あたり 6 頂点 (三角形 2 枚) の頂点列。履歴を持つ粒子が無ければ空。次の Build まで有効。
    /// @note age は粒子本体側が 1、尾の先端が 0。履歴が 1 点も無い粒子は帯を持たない。
    FBZZ_GRAPHICS_API const std::vector<TrailVertex>& Build(
        ParticleDrawRange particles, const ParticleTrailSettings& trail, const math::Vector3& cameraPosition);

private:
    std::vector<TrailVertex> m_vertices; ///< 構築結果の頂点列。
    std::vector<math::Vector3> m_polyline; ///< 粒子 1 つぶんの履歴点を組み直すスクラッチ。
    std::vector<math::Vector3> m_normals; ///< m_polyline の各点の幅方向。
};

} // namespace fbzz::renderer
