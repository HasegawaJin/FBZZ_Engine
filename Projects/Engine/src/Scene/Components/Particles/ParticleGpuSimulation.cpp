/// @file    ParticleGpuSimulation.cpp
/// @brief   GPU シミュレーション可否とその縮退理由の判定。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>

#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>

namespace fbzz::scene {

ParticleGpuFallbackReason GetParticleGpuFallbackReason(const ParticleEmitterSettings& emitter,
                                                      const asset::ParticleMaterialSettings* material)
{
    if (emitter.simulationMode != ParticleSimulationMode::Gpu) {
        return ParticleGpuFallbackReason::NotRequested;
    }

    // 判定順は「事故になりやすい順」。Trail や SubEmitter は狙って設定したつもりで
    //       GPU を落としている代表格なので、複数該当したときはこちらを先に名指しする。
    // sortMode はここに無い。GPU 側で bitonic sort を回すようになったため、半透明の
    //       前後関係を保ったまま GPU シミュレーションを使える
    //       (ParticleGpuSortKeys / ParticleGpuSortStep / ParticleGpuSortLocal)。
    if (emitter.simulationSpace != ParticleSimulationSpace::World) {
        return ParticleGpuFallbackReason::LocalSpace;
    }
    if (emitter.collisionMode != ParticleCollisionMode::None
        && emitter.collisionMode != ParticleCollisionMode::Depth) {
        return ParticleGpuFallbackReason::Collision;
    }
    if (emitter.trail.trailEnabled) {
        return ParticleGpuFallbackReason::Trail;
    }
    // meshParticlePath はここに無い。ParticleGpuMesh.hlsl のインスタンス描画で
    //       GPU 経路でもメッシュパーティクルを出せるようになったため。
    if (emitter.prewarm) {
        return ParticleGpuFallbackReason::Prewarm;
    }
    // Frame Blending / Motion Vector はここに無い。CS が次のコマと補間率を書き、
    //       ParticleGPU.hlsl が CPU 経路と同じ式で 2 コマを混ぜるようになったため。
    if (!emitter.birthSubEmitter.empty() || !emitter.deathSubEmitter.empty()
        || !emitter.collisionSubEmitter.empty()) {
        return ParticleGpuFallbackReason::SubEmitter;
    }
    // 自己影の密度パスは CPU が組んだ頂点バッファを光源視点で描き直す方式のため、
    //       GPU 経路 (頂点バッファを持たない) では測れない。
    if (material != nullptr && material->selfShadowStrength > 0.0f) {
        return ParticleGpuFallbackReason::SelfShadow;
    }
    // 速さで見た目を変えるモジュールは CPU 側にしかない (理由は enum の宣言を参照)。
    if (emitter.useSpeedSizeCurve || emitter.useSpeedColorGradient) {
        return ParticleGpuFallbackReason::SpeedModule;
    }
    // 粒子を点光源にするには CPU 側に位置が要る。«入れたのに光らない» を黙って通すより、
    //       CPU へ縮退して光らせる (光が要らないなら Lights を切れば GPU に戻る)。
    if (emitter.light.lightEnabled) {
        return ParticleGpuFallbackReason::Light;
    }
    return ParticleGpuFallbackReason::None;
}

bool CanUseGpuSimulation(const ParticleEmitterSettings& emitter,
                         const asset::ParticleMaterialSettings* material)
{
    return GetParticleGpuFallbackReason(emitter, material) == ParticleGpuFallbackReason::None;
}

const char* ParticleGpuFallbackFieldName(ParticleGpuFallbackReason reason)
{
    switch (reason) {
    case ParticleGpuFallbackReason::None:
        return "";
    case ParticleGpuFallbackReason::NotRequested:
        return "simulationMode";
    case ParticleGpuFallbackReason::LocalSpace:
        return "simulationSpace";
    case ParticleGpuFallbackReason::Collision:
        return "collisionMode";
    case ParticleGpuFallbackReason::Prewarm:
        return "prewarm";
    case ParticleGpuFallbackReason::FlipbookFrameBlending:
        return "flipbookFrameBlending";
    case ParticleGpuFallbackReason::MotionVectorFlipbook:
        return "motionVectorFlipbook";
    case ParticleGpuFallbackReason::Trail:
        return "trailEnabled";
    case ParticleGpuFallbackReason::SubEmitter:
        return "subEmitter";
    case ParticleGpuFallbackReason::SelfShadow:
        return "selfShadowStrength";
    case ParticleGpuFallbackReason::SpeedModule:
        return "useSpeedSizeCurve";
    case ParticleGpuFallbackReason::ReservedVectorField:
        return "";
    case ParticleGpuFallbackReason::Light:
        return "lightEnabled";
    }
    return "";
}

const char* ParticleGpuFallbackDescription(ParticleGpuFallbackReason reason)
{
    switch (reason) {
    case ParticleGpuFallbackReason::None:
        return "Runs as a GPU simulation.";
    case ParticleGpuFallbackReason::NotRequested:
        return "simulationMode is Cpu (this is not a fallback). "
               "Consider Gpu if you exceed 10,000 particles.";
    case ParticleGpuFallbackReason::LocalSpace:
        return "Runs on the CPU because simulationSpace = Local. "
               "The GPU path only integrates in world space. "
               "If particles do not need to follow the emitter, set World to run on the GPU.";
    case ParticleGpuFallbackReason::Collision:
        return "Runs on the CPU because collisionMode tests against scene geometry. "
               "If on-screen appearance is enough, set Depth (depth-buffer collision) to run on the GPU.";
    case ParticleGpuFallbackReason::Prewarm:
        return "Runs on the CPU because of prewarm. "
               "The GPU incremental integration cannot produce particles that already exist in a steady state at start.";
    // 予約値を維持する。GPU 経路でも補間・Motion Vector を描けるので返らない。
    case ParticleGpuFallbackReason::FlipbookFrameBlending:
    case ParticleGpuFallbackReason::MotionVectorFlipbook:
        return "Runs as a GPU simulation.";
    case ParticleGpuFallbackReason::Trail:
        return "Runs on the CPU because of trailEnabled. "
               "GPU particles cannot keep a position history. "
               "If you only need a thick ribbon, add a Trail node and keep the particles themselves on the GPU.";
    case ParticleGpuFallbackReason::SubEmitter:
        return "Runs on the CPU because a birth / death / collision SubEmitter is set. "
               "Trigger detection exists only on the CPU.";
    case ParticleGpuFallbackReason::SelfShadow:
        return "Runs on the CPU because the .mat has selfShadowStrength > 0. "
               "Self-shadowing measures density by redrawing the vertex buffer built on the CPU from the light, "
               "so it cannot be measured on the GPU path, which has no vertex buffer. "
               "Set selfShadowStrength to 0 when particle count matters more than thickness.";
    case ParticleGpuFallbackReason::SpeedModule:
        return "Runs on the CPU because of useSpeedSizeCurve / useSpeedColorGradient. "
               "Changing size and color by speed exists only on the CPU. "
               "When particle count matters, first try whether the lifetime curves (useSizeCurve / useColorGradient) "
               "can produce a similar look.";
    case ParticleGpuFallbackReason::ReservedVectorField:
        return "";
    case ParticleGpuFallbackReason::Light:
        return "Runs on the CPU because of the Lights module (lightEnabled). "
               "Turning particles into point lights needs their positions on the CPU, but GPU particle positions exist only on the GPU. "
               "When particle count matters, turn Lights off and place one LightComponent "
               "to light the whole effect instead.";
    }
    return "";
}

} // namespace fbzz::scene
