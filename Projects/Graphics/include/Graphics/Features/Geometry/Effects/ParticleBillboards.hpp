/// @file    ParticleBillboards.hpp
/// @brief   CPU パーティクルをビルボード用の描画頂点へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-11-22
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <span>
#include <vector>

namespace fbzz::renderer {

struct ParticleVertex;

struct ParticleBillboardTransform {
    math::Vector3 position;  ///< ビルボードの位置。
    math::Quaternion rotation;  ///< ビルボードの向き。
    math::Vector3 scale;  ///< ビルボードのスケール。
};

/// @note 並べ替えが必要なビューは、粒子本体をコピーせずに描画順のインデックスを渡す。
struct ParticleDrawRange {
    std::span<const Particle> particles;  ///< 描画するパーティクル。
    std::span<const std::size_t> order;  ///< particles の描画順 (添字)。

    [[nodiscard]] std::size_t Size() const { return order.empty() ? particles.size() : order.size(); }
    [[nodiscard]] const Particle& operator[](std::size_t index) const
    {
        return particles[order.empty() ? index : order[index]];
    }
};

/// @param[in] localToWorld シミュレーション空間がローカルの場合に渡す。ワールド変換済みの入力には nullptr。
/// @param[in] trailTint 呼び出し先の描画パスに合わせた色空間の色と、不透明度の倍率。
/// @note 入力順で本体の後に最新から古い履歴を積み、共有インデックスバッファの容量で打ち切る。
/// @return vertices を置き換え、書き込んだクワッド数を返す。
[[nodiscard]] FBZZ_GRAPHICS_API int BuildParticleBillboards(std::span<const Particle> particles,
    const ParticleTrailSettings& trail, const math::Vector4& trailTint, std::vector<ParticleVertex>& vertices,
    const ParticleBillboardTransform* localToWorld = nullptr);
[[nodiscard]] FBZZ_GRAPHICS_API int BuildParticleBillboards(ParticleDrawRange particles,
    const ParticleTrailSettings& trail, const math::Vector4& trailTint, std::vector<ParticleVertex>& vertices);

/// @brief ソート済みのワールド空間の粒子から、板 1 枚あたり 1 レコードを作る。
/// @param[in] particles ビューの描画順で参照する粒子とワールド位置の履歴。
/// @param[in] trail 履歴の使用点数、幅と不透明度。リボンは呼び出し元で描く。
/// @param[in] trailTint 履歴の色・不透明度の倍率。
/// @param[out] instances 入力が空なら空にし、有効な板のレコード列で置き換える。
/// @return 共有インデックスバッファの上限以内で書き込んだ板の数。
[[nodiscard]] FBZZ_GRAPHICS_API int BuildParticleBillboardInstances(ParticleDrawRange particles,
    const ParticleTrailSettings& trail, const math::Vector4& trailTint,
    std::vector<ParticleBillboardInstance>& instances);

}
