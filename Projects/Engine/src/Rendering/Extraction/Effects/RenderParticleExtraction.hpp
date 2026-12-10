/// @file    RenderParticleExtraction.hpp
/// @brief   パーティクルの材質・描画定数・GPU シミュレーションの抽出境界。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Graphics/Frame/RenderData/Effects/RenderParticleInput.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene {
class Scene;
struct ParticleEmitter;
struct AnimatorComponent;
struct Transform;
struct ActiveFlowField;
struct MeshRenderer;
struct RenderViewInputs;
}

namespace fbzz::scene::particle_extraction_detail {

struct ParticleMaterialCache;
ParticleMaterialCache& BeginParticleMaterialPass(Scene& scene, renderer::ResourceManager& resources);

void PrepareParticleAppearance(ParticleEmitter& emitter, renderer::ResourceManager& resources, ParticleMaterialCache& cache);
renderer::ParticleRenderCB BuildParticleRenderConstants(ParticleEmitter& emitter, renderer::ResourceManager& resources,
    int maxParticles, uint32_t screenWidth, uint32_t screenHeight, bool gpuSortEnabled = false);
/// @brief GPU エミッターの準備に渡す、エミッター 1 つ分の入力。
struct GpuEmitterRequest {
    ParticleEmitter& emitter;                       ///< 準備するエミッター。
    const Transform& transform;                     ///< エミッターを持つオブジェクトの Transform。
    const AnimatorComponent* animator;              ///< スキニング位置から発生させるときのアニメーター (無ければ nullptr)。
    float deltaTime;                                ///< このエミッターの経過時間。
    float time;                                     ///< シミュレーション時刻。
    bool canEmit;                                   ///< 今フレームに新規発生してよいか。
    const std::vector<ActiveFlowField>& flowFields; ///< シーン上の有効な流れ場。
    const MeshRenderer* meshParticleRenderer;       ///< メッシュ粒子の描画元 (無ければ nullptr)。
    uint32_t sortCapacity;                          ///< GPU ソートの容量 (0 でソートなし)。
};

void PrepareGpuEmitter(const GpuEmitterRequest& request, const RenderViewInputs& context,
    renderer::RenderParticleInput& input);

} // namespace fbzz::scene::particle_extraction_detail
