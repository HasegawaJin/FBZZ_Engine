/// @file    ScriptEffectsProxies.cpp
/// @brief   Effects 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptMeshTrailProxy.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptParticleProxy.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptTrailProxy.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptVFXProxy.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/Fields/FlowField.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <limits>
#include <type_traits>
#include <string_view>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;

void ScriptParticleProxy::SetEmitRate(float rate) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.emitRate = rate;
    }
}


void ScriptParticleProxy::SetEmitPosition(const math::Vector3& position) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.emitPosition = position;
    }
}


void ScriptParticleProxy::SetEmitVelocity(const math::Vector3& velocity) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.emitVelocity = velocity;
    }
}


void ScriptParticleProxy::SetVelocitySpread(float spread) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.velocitySpread = (std::max)(spread, 0.0f);
    }
}


void ScriptParticleProxy::SetEnabled(bool enabled) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.enabled = enabled;
    }
}


void ScriptParticleProxy::Play(bool restart) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->Play(restart);
    }
}


void ScriptParticleProxy::Stop(bool clear) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->Stop(clear);
    }
}


void ScriptParticleProxy::Burst(int count) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->Burst(count);
    }
}


void ScriptParticleProxy::Clear() const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->ClearParticles();
    }
}


void ScriptParticleProxy::SetGravity(const math::Vector3& gravity) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.SetGravityAcceleration(gravity);
    }
}


void ScriptParticleProxy::SetColor(const math::Vector4& start, const math::Vector4& end) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.colorStart = start;
        p->settings.colorEnd = end;
    }
}


void ScriptParticleProxy::SetSize(float start, float end) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.sizeStart = (std::max)(start, 0.0f);
        p->settings.sizeEnd = (std::max)(end, 0.0f);
    }
}


void ScriptParticleProxy::SetLifetime(float seconds) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.lifetime = (std::max)(seconds, 0.01f);
    }
}


void ScriptParticleProxy::SetMaxParticles(int maxParticles) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        const int clamped = (std::max)(maxParticles, 1);
        if (p->settings.maxParticles != clamped) {
            p->settings.maxParticles = clamped;
            p->runtime.gpuInitialized = false;
            p->runtime.gpuCapacity = 0;
        }
    }
}


void ScriptParticleProxy::SetPlayback(bool loop, float duration, bool clearOnStop) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.loop = loop;
        p->settings.duration = (std::max)(duration, 0.0f);
        p->settings.clearOnStop = clearOnStop;
    }
}


void ScriptParticleProxy::SetShape(ParticleEmitterShape shape) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.shape = shape;
    }
}


void ScriptParticleProxy::SetSphereShape(float radius) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.shape = ParticleEmitterShape::Sphere;
        p->settings.sphereRadius = (std::max)(radius, 0.0f);
    }
}


void ScriptParticleProxy::SetConeShape(float radius, float angleDegrees) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.shape = ParticleEmitterShape::Cone;
        p->settings.coneRadius = (std::max)(radius, 0.0f);
        p->settings.coneAngleDegrees = (std::max)(angleDegrees, 0.0f);
    }
}


void ScriptParticleProxy::SetBoxShape(const math::Vector3& extents) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.shape = ParticleEmitterShape::Box;
        p->settings.boxExtents = {
            (std::max)(extents.x, 0.0f),
            (std::max)(extents.y, 0.0f),
            (std::max)(extents.z, 0.0f)
        };
    }
}


void ScriptParticleProxy::SetMeshShape(std::string_view modelPath, int meshIndex, float scale,
                                       bool followSkinnedAnimation, float normalVelocity) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.shape = ParticleEmitterShape::MeshSurface;
        p->settings.meshShapePath = std::string(modelPath);
        p->settings.meshShapeIndex = meshIndex;
        p->settings.meshShapeScale = (std::max)(scale, 0.0001f);
        p->settings.meshShapeFollowSkinnedAnimation = followSkinnedAnimation;
        p->settings.meshShapeNormalVelocity = normalVelocity;
        // パス・サブメッシュ変更時は次のスポーンでFBX頂点を再構築する。
        p->runtime.loadedMeshShapePath.clear();
        p->runtime.loadedMeshShapeIndex = -2;
        p->runtime.meshShapeVertices.clear();
        p->runtime.meshShapeTriangles.clear();
    }
}


void ScriptParticleProxy::SetMeshShapeNormalVelocity(float normalVelocity) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.meshShapeNormalVelocity = normalVelocity;
    }
}


void ScriptParticleProxy::SetSortMode(ParticleSortMode sortMode) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.sortMode = sortMode;
    }
}


void ScriptParticleProxy::SetSimulationMode(ParticleSimulationMode simulationMode) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        if (p->settings.simulationMode != simulationMode) {
            p->runtime.gpuClearPending = true;
        }
        p->settings.simulationMode = simulationMode;
    }
}


void ScriptParticleProxy::SetSimulationSpace(ParticleSimulationSpace space) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.simulationSpace = space;
        if (space == ParticleSimulationSpace::Local) {
            p->settings.simulationMode = ParticleSimulationMode::Cpu;
        }
    }
}


void ScriptParticleProxy::SetRenderMode(ParticleRenderMode mode, float stretchScale) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.renderMode = mode;
        p->settings.stretchedVelocityScale = (std::max)(stretchScale, 0.0f);
    }
}


void ScriptParticleProxy::SetCollision(ParticleCollisionMode mode,
                                       ParticleCollisionResponse response,
                                       float radius, float bounciness) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.collisionMode = mode;
        p->settings.collisionResponse = response;
        p->settings.collisionRadius = (std::max)(radius, 0.0f);
        p->settings.collisionBounciness = (std::max)(0.0f, (std::min)(bounciness, 1.0f));
        if (mode == ParticleCollisionMode::Physics) {
            p->settings.simulationMode = ParticleSimulationMode::Cpu;
        }
    }
}


int ScriptParticleProxy::GetCollisionCount() const
{
    if (const auto* p = SelfComponent<ParticleEmitter>(script)) {
        return p->runtime.collisionCountThisFrame;
    }
    return 0;
}


void ScriptParticleProxy::SetRateOverDistance(float particlesPerMeter) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.rateOverDistance = (std::max)(particlesPerMeter, 0.0f);
    }
}


void ScriptParticleProxy::SetPrewarm(bool enabled) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.prewarm = enabled;
        p->runtime.prewarmed = false;
        p->runtime.prewarmSpawnPending = 0;
    }
}


void ScriptParticleProxy::SetSubEmitters(std::string_view birthEmitter,
                                         std::string_view deathEmitter,
                                         std::string_view collisionEmitter,
                                         int burstCount) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.birthSubEmitter = std::string(birthEmitter);
        p->settings.deathSubEmitter = std::string(deathEmitter);
        p->settings.collisionSubEmitter = std::string(collisionEmitter);
        p->settings.subEmitterBurstCount = (std::max)(burstCount, 1);
    }
}


void ScriptParticleProxy::SetVelocityDamping(float damping) const
{
    // 旧 API 名のまま。減衰は «流れへ寄る速さ» になったので flowCoupling を触る。
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.flowCoupling = (std::max)(damping, 0.0f);
    }
}


void ScriptParticleProxy::SetAngularVelocity(float minValue, float maxValue) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.angularVelocityMin = minValue;
        p->settings.angularVelocityMax = maxValue;
    }
}


void ScriptParticleProxy::SetNoise(float strength, float frequency, float speed) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        FlowFieldSettings& curl = p->settings.EnsureLocalForce(FlowFieldType::Curl);
        curl.strength       = (std::max)(strength, 0.0f);
        curl.noiseFrequency = (std::max)(frequency, 0.0001f);
        curl.noiseSpeed     = speed;
    }
}


void ScriptParticleProxy::SetReceiveFlowFields(bool receive) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.receiveFlowFields = receive;
    }
}


void ScriptParticleProxy::SetFlowFieldChannels(uint32_t channels) const
{
    if (auto* p = SelfComponent<ParticleEmitter>(script)) {
        p->settings.flowFieldChannels = channels;
    }
}


bool ScriptParticleProxy::IsEnabled() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p && p->settings.enabled;
}


bool ScriptParticleProxy::IsPlaying() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p && p->settings.playing;
}


int ScriptParticleProxy::GetParticleCount() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? static_cast<int>(p->runtime.particles.size()) : 0;
}


float ScriptParticleProxy::GetEmitRate() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? p->settings.emitRate : 0.0f;
}


int ScriptParticleProxy::GetMaxParticles() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? p->settings.maxParticles : 0;
}


float ScriptParticleProxy::GetLifetime() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? p->settings.lifetime : 0.0f;
}


uint32_t ScriptParticleProxy::GetFlowFieldChannels() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? p->settings.flowFieldChannels : 0u;
}


float ScriptParticleProxy::GetPlayTime() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? p->runtime.playTime : 0.0f;
}


ParticleSimulationMode ScriptParticleProxy::GetSimulationMode() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    return p ? p->settings.simulationMode : ParticleSimulationMode::Cpu;
}


ParticleGpuFallbackReason ScriptParticleProxy::GetGpuFallbackReason() const
{
    const auto* p = SelfComponent<ParticleEmitter>(script);
    if (!p) {
        return ParticleGpuFallbackReason::NotRequested;
    }
    // ParticlePass と同じ引数で呼ぶ。runtime.material を渡さないと .mat 由来の 3 条件
    // (フリップブック補間・モーションベクター・自己影) が判定から抜け、
    // 実際は CPU で回っているのに「GPU で回る」と答えてしまう。
    return GetParticleGpuFallbackReason(p->settings, &p->runtime.material);
}


bool ScriptParticleProxy::IsGpuSimulated() const
{
    return GetGpuFallbackReason() == ParticleGpuFallbackReason::None;
}


const char* ScriptParticleProxy::GetGpuFallbackField() const
{
    return ParticleGpuFallbackFieldName(GetGpuFallbackReason());
}


const char* ScriptParticleProxy::GetGpuFallbackDescription() const
{
    return ParticleGpuFallbackDescription(GetGpuFallbackReason());
}


void ScriptVFXProxy::Play(bool restart) const
{
    if (auto* vfx = SelfComponent<VFXComponent>(script)) {
        if (restart) {
            vfx->Restart();
        }
        else {
            vfx->Resume();
        }
    }
}


void ScriptVFXProxy::Pause() const
{
    if (auto* vfx = SelfComponent<VFXComponent>(script)) {
        vfx->Pause();
    }
}


void ScriptVFXProxy::Stop() const
{
    if (auto* vfx = SelfComponent<VFXComponent>(script)) {
        vfx->Stop();
    }
}


void ScriptVFXProxy::SetSpeed(float speed) const
{
    if (auto* vfx = SelfComponent<VFXComponent>(script)) {
        vfx->speed = (std::max)(speed, 0.0f);
    }
}


bool ScriptVFXProxy::Trigger(std::string_view name) const
{
    if (name.empty()) {
        return false;
    }
    auto* vfx = SelfComponent<VFXComponent>(script);
    if (vfx == nullptr) {
        return false;
    }
    vfx->Trigger(name);
    return true;
}


bool ScriptVFXProxy::IsPlaying() const
{
    const auto* vfx = SelfComponent<VFXComponent>(script);
    return vfx != nullptr && vfx->playing;
}


float ScriptVFXProxy::GetTime() const
{
    const auto* vfx = SelfComponent<VFXComponent>(script);
    return vfx != nullptr ? vfx->time : 0.0f;
}


float ScriptVFXProxy::GetDuration() const
{
    const auto* vfx = SelfComponent<VFXComponent>(script);
    if (vfx == nullptr) {
        return 0.0f;
    }
    // duration が 0 のときは配下から算出した実効尺が正。
    return vfx->duration > 0.0f ? vfx->duration : vfx->resolvedDuration;
}


float ScriptVFXProxy::GetSpeed() const
{
    const auto* vfx = SelfComponent<VFXComponent>(script);
    return vfx != nullptr ? vfx->speed : 1.0f;
}


void ScriptTrailProxy::SetEnabled(bool enabled, bool clearWhenDisabled) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->enabled = enabled;
        t->clearOnDisable = clearWhenDisabled;
        if (!enabled && clearWhenDisabled) {
            Clear();
        }
    }
}


void ScriptTrailProxy::Clear() const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->ringHead = 0;
        t->ringTail = 0;
        t->ringCount = 0;
        t->lastSampleTime = -1.0f;
    }
}


void ScriptTrailProxy::SetDuration(float seconds) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->duration = (std::max)(seconds, 0.01f);
    }
}


void ScriptTrailProxy::SetMaxPoints(int maxPoints) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->maxPoints = (std::max)(maxPoints, 2);
    }
}


void ScriptTrailProxy::SetSampling(float sampleInterval, float minVertexDist) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->sampleInterval = (std::max)(sampleInterval, 0.0f);
        t->minVertexDist = (std::max)(minVertexDist, 0.0f);
    }
}


void ScriptTrailProxy::SetWidth(float start, float end) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->widthStart = (std::max)(start, 0.0f);
        t->widthEnd = (std::max)(end, 0.0f);
    }
}


void ScriptTrailProxy::SetWidthEasing(TrailWidthEasing easing) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->widthEasing = easing;
    }
}


void ScriptTrailProxy::SetColor(const math::Vector4& start, const math::Vector4& end) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->colorStart = start;
        t->colorEnd = end;
    }
}


void ScriptTrailProxy::SetMaterial(std::string_view materialPath) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->materialPath = std::string(materialPath);
        t->loadedMaterialPath.clear();
        t->texture = {};
    }
}


void ScriptTrailProxy::SetUVMode(TrailUVMode mode) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->uvMode = mode;
    }
}


void ScriptTrailProxy::SetAlignment(TrailAlignment alignment) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->alignment = alignment;
    }
}


void ScriptTrailProxy::SetCameraFacing() const
{
    SetAlignment(TrailAlignment::CameraFacing);
}


void ScriptTrailProxy::SetWorldUp() const
{
    SetAlignment(TrailAlignment::WorldUp);
}


void ScriptTrailProxy::SetSmoothSubdivisions(int subdivisions) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->smoothSubdivisions = (std::max)(subdivisions, 0);
    }
}


void ScriptTrailProxy::SetAttachBone(std::string_view boneName, const math::Vector3& offset) const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->attachBone = std::string(boneName);
        t->attachOffset = offset;
    }
}


void ScriptTrailProxy::ClearAttachBone() const
{
    if (auto* t = SelfComponent<TrailComponent>(script)) {
        t->attachBone.clear();
        t->attachOffset = math::Vector3::ZERO;
    }
}


bool ScriptTrailProxy::IsEnabled() const
{
    const auto* t = SelfComponent<TrailComponent>(script);
    return t && t->enabled;
}


float ScriptTrailProxy::GetDuration() const
{
    const auto* t = SelfComponent<TrailComponent>(script);
    return t ? t->duration : 0.0f;
}


int ScriptTrailProxy::GetPointCount() const
{
    const auto* t = SelfComponent<TrailComponent>(script);
    return t ? t->ringCount : 0;
}


void ScriptMeshTrailProxy::SetEnabled(bool enabled, bool clearWhenDisabled) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->enabled = enabled;
        t->clearOnDisable = clearWhenDisabled;
        if (!enabled && clearWhenDisabled) {
            Clear();
        }
    }
}


void ScriptMeshTrailProxy::Clear() const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->clearRequested = true;
    }
}


void ScriptMeshTrailProxy::SetDuration(float seconds) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->duration = (std::max)(seconds, 0.01f);
    }
}


void ScriptMeshTrailProxy::SetSampling(float sampleInterval, float minVertexDist) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->sampleInterval = (std::max)(sampleInterval, 0.0f);
        t->minVertexDist = (std::max)(minVertexDist, 0.0f);
    }
}


void ScriptMeshTrailProxy::SetMaxSamples(int maxSamples) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->maxSamples = (std::max)(maxSamples, 1);
    }
}


void ScriptMeshTrailProxy::SetColor(const math::Vector4& start, const math::Vector4& end) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->colorStart = start;
        t->colorEnd = end;
    }
}


void ScriptMeshTrailProxy::SetDoubleSided(bool doubleSided) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->doubleSided = doubleSided;
    }
}


void ScriptMeshTrailProxy::AddExcludedMeshIndex(int meshIndex) const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        if (meshIndex < 0) {
            return;
        }
        if (std::find(t->excludedMeshIndices.begin(), t->excludedMeshIndices.end(), meshIndex) == t->excludedMeshIndices.end()) {
            t->excludedMeshIndices.push_back(meshIndex);
        }
    }
}


void ScriptMeshTrailProxy::ClearExcludedMeshIndices() const
{
    if (auto* t = SelfComponent<MeshTrailComponent>(script)) {
        t->excludedMeshIndices.clear();
    }
}


bool ScriptMeshTrailProxy::IsEnabled() const
{
    const auto* t = SelfComponent<MeshTrailComponent>(script);
    return t && t->enabled;
}


float ScriptMeshTrailProxy::GetDuration() const
{
    const auto* t = SelfComponent<MeshTrailComponent>(script);
    return t ? t->duration : 0.0f;
}


int ScriptMeshTrailProxy::GetSampleCount() const
{
    const auto* t = SelfComponent<MeshTrailComponent>(script);
    return t ? t->sampleCount : 0;
}

} // namespace fbzz::scene
