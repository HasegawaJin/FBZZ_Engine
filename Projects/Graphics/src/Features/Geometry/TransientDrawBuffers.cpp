/// @file    TransientDrawBuffers.cpp
/// @brief   ビュー間で共用する貸出バッファの一時的な増加分をフレーム境界で回収する。
/// @author  Hasegawa Jin
/// @date    2026-12-13
#include <Graphics/Features/Geometry/TransientDrawBuffers.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include "Instancing/InstanceResidentSet.hpp"
#include "Animation/SkinningComputeInternal.hpp"

namespace fbzz::renderer {
namespace {
/// @brief 使っていない描画機能を初期化せず、今あるプールだけを対象にする。
template<class Visit>
void VisitDrawPools(ResourceManager& resources, Visit visit)
{
    auto& lifetime = resources.Lifetime();
    if (auto* instances = lifetime.TryGetOwnedSystem<instancing::InstanceResources>()) {
        visit(instances->views);
        visit(instances->partLods);
        visit(instances->cpuIds);
        visit(instances->occlusion);
        visit(instances->ids);
        visit(instances->arguments);
    }
    if (auto* particles = lifetime.TryGetOwnedSystem<ParticleResources>()) {
        visit(particles->particleCpuInstancePool);
        visit(particles->particleVertexPool);
        visit(particles->particleTrailVertexPool);
    }
}
} // namespace

void BeginTransientDrawBuffers(ResourceManager& resources)
{
    VisitDrawPools(resources, [](auto& pool) { pool.MarkCapacity(); });
    skinning_detail::UpdateTransientSkinningPools(resources, false);
}

void EndTransientDrawBuffers(ResourceManager& resources)
{
    VisitDrawPools(resources, [&](auto& pool) { pool.RestoreCapacity(resources); });
    skinning_detail::UpdateTransientSkinningPools(resources, true);
}
} // namespace fbzz::renderer
