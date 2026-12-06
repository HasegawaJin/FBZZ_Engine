/// @file    ParticleEmitter.cpp
/// @brief   ParticleEmitterSettings / ParticleEmitter の実装 (設定の反映・再生制御・実効グラデーション)。
/// @author  Hasegawa Jin
/// @date    2026-12-06

#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>

#include <algorithm>

namespace fbzz::scene {

void ReflectParticleBursts(IReflector& r, std::vector<ParticleBurst>& bursts)
{
    r.BeginField("bursts", "Bursts");
    const std::size_t count = r.BeginObjectList("Bursts", bursts.size());
    // 要素の中の Field は自分のキーで通す (ReflectFlowFieldList と同じ理由)。
    r.EndField();
    bursts.resize(count);
    for (std::size_t index = 0; index < bursts.size(); ++index) {
        r.BeginObjectElement(index);
        r.Field("time", bursts[index].time);
        r.Field("count", bursts[index].count);
        r.Field("cycles", bursts[index].cycles);
        r.Field("interval", bursts[index].interval);
        r.Field("probability", bursts[index].probability);
        r.EndObjectElement();
    }
    const std::size_t removeIndex = r.EndObjectList();
    if (removeIndex < bursts.size()) {
        bursts.erase(bursts.begin() + static_cast<std::ptrdiff_t>(removeIndex));
    }
    r.EndField();
}

FlowFieldSettings& ParticleEmitterSettings::EnsureLocalForce(FlowFieldType type)
{
    if (FlowFieldSettings* existing = FindLocalForce(type)) {
        return *existing;
    }
    FlowFieldSettings force;
    force.fieldType = type;
    // 内蔵の流れは既定で «エミッター全体に効く»
    force.radius    = 0.0f;
    // 周回と湧き出し・吸い込みはエミッター原点が要る。それ以外は世界の性質なので World。
    force.space = (type == FlowFieldType::Vortex
                || type == FlowFieldType::Source
                || type == FlowFieldType::Sink)
                    ? FlowFieldSpace::Emitter
                    : FlowFieldSpace::World;
    if (type == FlowFieldType::Curl)
        // 足しただけで挙動が変わらないように
        force.strength = 0.0f;
    localForces.push_back(force);
    return localForces.back();
}

void ParticleEmitterSettings::RemoveLocalForce(FlowFieldType type)
{
    localForces.erase(
        std::remove_if(localForces.begin(), localForces.end(),
                       [type](const FlowFieldSettings& f) { return f.fieldType == type; }),
        localForces.end());
}

void ParticleEmitterSettings::Reflect(IReflector& r)
{
    r.Field("enabled", enabled);
    r.Field("emitPosition", emitPosition);
    r.Field("emitVelocity", emitVelocity);
    r.Field("velocitySpread", velocitySpread);
    r.ColorField("colorStart", colorStart);
    r.ColorField("colorEnd", colorEnd);
    r.Field("sizeStart", sizeStart);
    r.Field("sizeEnd", sizeEnd);
    r.Field("lifetime", lifetime);
    r.Field("lifetimeRandom", lifetimeRandom);
    r.Field("emitRate", emitRate);
    r.Field("maxParticles", maxParticles);
    r.Field("playing", playing);
    r.Field("loop", loop);
    r.Field("duration", duration);
    r.Field("startDelay", startDelay);
    r.Field("clearOnStop", clearOnStop);
    // IReflector は uint32_t 非対応のため int 経由で編集・保存する。
    int seed = static_cast<int>(randomSeed);
    r.Field("randomSeed", seed);
    randomSeed = static_cast<uint32_t>(seed < 1 ? 1 : seed);
    r.Field("materialPath", materialPath);
    r.Field("meshParticlePath", meshParticlePath);
    int shapeValue = static_cast<int>(shape);
    r.Field("shape", shapeValue);
    shapeValue = shapeValue < 0 ? 0 : (shapeValue > 4 ? 4 : shapeValue);
    shape = static_cast<ParticleEmitterShape>(shapeValue);
    r.Field("sphereRadius", sphereRadius);
    r.Field("coneAngleDegrees", coneAngleDegrees);
    r.Field("coneRadius", coneRadius);
    r.Field("boxExtents", boxExtents);
    r.Field("meshShapePath", meshShapePath);
    r.Field("meshShapeIndex", meshShapeIndex);
    r.Field("meshShapeScale", meshShapeScale);
    r.Field("meshShapeFollowSkinnedAnimation", meshShapeFollowSkinnedAnimation);
    r.Field("meshShapeNormalVelocity", meshShapeNormalVelocity);

    int sortValue = static_cast<int>(sortMode);
    r.Field("sortMode", sortValue);
    sortValue = sortValue < 0 ? 0 : (sortValue > 1 ? 1 : sortValue);
    sortMode = static_cast<ParticleSortMode>(sortValue);

    int simValue = static_cast<int>(simulationMode);
    r.Field("simulationMode", simValue);
    simValue = simValue < 0 ? 0 : (simValue > 1 ? 1 : simValue);
    simulationMode = static_cast<ParticleSimulationMode>(simValue);

    int simulationSpaceValue = static_cast<int>(simulationSpace);
    r.Field("simulationSpace", simulationSpaceValue);
    simulationSpace = static_cast<ParticleSimulationSpace>(simulationSpaceValue < 0 ? 0 : (simulationSpaceValue > 1 ? 1 : simulationSpaceValue));
    int renderModeValue = static_cast<int>(renderMode);
    r.Field("renderMode", renderModeValue);
    renderMode = static_cast<ParticleRenderMode>(renderModeValue < 0 ? 0 : (renderModeValue > 3 ? 3 : renderModeValue));
    r.Field("stretchedVelocityScale", stretchedVelocityScale);
    r.Field("stretchedLengthScale", stretchedLengthScale);
    r.Field("sizeCurvePower", sizeCurvePower);
    r.Field("colorCurvePower", colorCurvePower);
    r.Field("angularVelocityMin", angularVelocityMin);
    r.Field("angularVelocityMax", angularVelocityMax);
    r.Field("randomStartRotation", randomStartRotation);
    r.Field("renderPriority", renderPriority);
    r.Field("sizeAxisScale", sizeAxisScale);
    r.Field("colorVariation", colorVariation);
    r.Field("inheritVelocity", inheritVelocity);
    r.Field("useSizeCurve", useSizeCurve);
    r.Field("useVelocityCurve", useVelocityCurve);
    r.Field("useColorGradient", useColorGradient);
    r.Field("rateOverDistance", rateOverDistance);
    r.Field("prewarm", prewarm);
    int gradientColorSpaceValue = static_cast<int>(colorGradient.colorSpace);
    r.Field("gradientColorSpace", gradientColorSpaceValue);
    colorGradient.colorSpace = static_cast<ParticleColorSpace>(
        gradientColorSpaceValue < 0 ? 0 : (gradientColorSpaceValue > 2 ? 2 : gradientColorSpaceValue));
    r.Field("cullingEnabled", culling.cullingEnabled);
    r.Field("cullingBoundsPadding", culling.cullingBoundsPadding);
    r.Field("lodEnabled", culling.lodEnabled);
    r.Field("lodNearDistance", culling.lodNearDistance);
    r.Field("lodFarDistance", culling.lodFarDistance);
    r.Field("lodNearRateScale", culling.lodNearRateScale);
    r.Field("lodFarRateScale", culling.lodFarRateScale);
    r.Field("screenCoverageThreshold", culling.screenCoverageThreshold);
    r.Field("pauseWhenCulled", culling.pauseWhenCulled);
    r.Field("receiveFlowFields", receiveFlowFields);
    // IReflector は符号なし整数を扱わない。ビットパターンは int 経由でも保たれる。
    int channelsValue = static_cast<int>(flowFieldChannels);
    r.Field("flowFieldChannels", channelsValue);
    flowFieldChannels = static_cast<uint32_t>(channelsValue);
    // 粒子だけの加速度と、流れへの結合。どちらも «場» から出した値。
    r.Field("gravity", gravity);
    r.Field("flowCoupling", flowCoupling);

    // ここから下は以前 Reflect に無く、コーデックにしか居なかった 44 項目
    // シーン保存はコーデック経由だが、AI バス (EditorBusDispatcher) と汎用 Inspector は
    // Reflect() を使う。片方にしかないと「保存されるが外から読めない」まま気付けない。

    // 速度による見た目
    r.Field("speedRange", speedRange);
    r.Field("useSpeedSizeCurve", useSpeedSizeCurve);
    r.Field("useSpeedColorGradient", useSpeedColorGradient);
    r.Field("useRotationCurve", useRotationCurve);
    r.Field("useDragCurve", useDragCurve);
    r.Field("useEmitRateCurve", useEmitRateCurve);

    // 衝突
    int collisionModeValue = static_cast<int>(collisionMode);
    r.Field("collisionMode", collisionModeValue);
    collisionMode = static_cast<ParticleCollisionMode>(std::clamp(collisionModeValue, 0, 3));
    int collisionResponseValue = static_cast<int>(collisionResponse);
    r.Field("collisionResponse", collisionResponseValue);
    collisionResponse = static_cast<ParticleCollisionResponse>(std::clamp(collisionResponseValue, 0, 2));
    r.Field("collisionRadius", collisionRadius);
    r.Field("collisionBounciness", collisionBounciness);
    r.Field("collisionDamping", collisionDamping);
    r.Field("collisionPlaneY", collisionPlaneY);
    // flowFieldChannels と同じ理由で int 経由 (IReflector は符号なし整数を扱わない)。
    int collisionLayersValue = static_cast<int>(collisionLayerMask);
    r.Field("collisionLayerMask", collisionLayersValue);
    collisionLayerMask = static_cast<uint32_t>(collisionLayersValue);

    // 黒体放射
    r.Field("blackbodyEnabled", blackbodyEnabled);
    r.Field("blackbodyReferenceTemperature", blackbodyReferenceTemperature);
    r.Field("blackbodyIntensity", blackbodyIntensity);

    // per-particle トレイル
    r.Field("trailEnabled", trail.trailEnabled);
    r.Field("trailPointCount", trail.trailPointCount);
    r.Field("trailSampleInterval", trail.trailSampleInterval);
    r.Field("trailWidthScale", trail.trailWidthScale);
    r.Field("trailAlphaScale", trail.trailAlphaScale);
    r.ColorField("trailColorTint", trail.trailColorTint);
    r.Field("trailRibbon", trail.trailRibbon);
    r.Field("trailRibbonWidth", trail.trailRibbonWidth);

    // 粒子を点光源にする
    r.Field("lightEnabled", light.lightEnabled);
    r.Field("lightRatio", light.lightRatio);
    r.Field("lightMaxCount", light.lightMaxCount);
    r.Field("lightRange", light.lightRange);
    r.Field("lightRangeFromSize", light.lightRangeFromSize);
    r.Field("lightIntensity", light.lightIntensity);
    r.Field("lightUseParticleColor", light.lightUseParticleColor);
    r.ColorField("lightColor", light.lightColor);
    r.Field("lightFadeWithAlpha", light.lightFadeWithAlpha);

    // サブエミッター (scopeRoot はランタイム専用なので出さない)
    r.Field("birthSubEmitter", birthSubEmitter);
    r.Field("deathSubEmitter", deathSubEmitter);
    r.Field("collisionSubEmitter", collisionSubEmitter);
    r.Field("subEmitterBurstCount", subEmitterBurstCount);
    r.Field("subEmitterInheritVelocity", subEmitterInheritVelocity);

    // カーブとグラデーション。IReflector は専用の仮想関数を持っているので、
    // コーデックの手書きと同じ形をそのまま表現できる。
    r.BeginField("sizeCurve", "Size over Lifetime");
    r.Field("sizeCurve", sizeCurve);
    r.EndField();
    r.Field("velocityCurve", velocityCurve);
    r.Field("rotationCurve", rotationCurve);
    r.Field("dragCurve", dragCurve);
    r.Field("emitRateCurve", emitRateCurve);
    r.Field("speedSizeCurve", speedSizeCurve);
    r.BeginField("temperatureCurve", "Temperature (K)");
    r.SetFieldMax(3000.0f);
    r.Field("temperatureCurve", temperatureCurve);
    r.EndField();
    r.Field("colorGradient", colorGradient);
    r.Field("speedColorGradient", speedColorGradient);

    ReflectParticleBursts(r, bursts);
    ReflectLocalForces(r, localForces);
}

void RefreshParticleRuntimeGradient(const ParticleEmitterSettings& settings, ParticleRuntime& runtime)
{
    // 黒体の焼き込みはキー 1 点あたり可視域 81 サンプルの積分になる。粒子ごとの
    // 更新から間接的に呼ばれても潰れないよう、入力が変わったときだけ作り直す。
    if (runtime.runtimeGradientValid
        && !settings.blackbodyEnabled == !runtime.runtimeGradientBlackbody
        && runtime.runtimeGradientReference == settings.blackbodyReferenceTemperature
        && runtime.runtimeGradientIntensity == settings.blackbodyIntensity
        && runtime.runtimeGradientSourceKeys == settings.colorGradient.keys
        && runtime.runtimeGradientSourceCount == settings.colorGradient.keyCount
        && runtime.runtimeGradientSourceInterpolation == settings.colorGradient.interpolation
        && runtime.runtimeGradientSourceColorSpace == settings.colorGradient.colorSpace
        && runtime.runtimeGradientTemperatureInterpolation == settings.temperatureCurve.interpolation
        && runtime.runtimeGradientTemperatureKeys == settings.temperatureCurve.keys
        && runtime.runtimeGradientTemperatureCount == settings.temperatureCurve.keyCount) {
        return;
    }
    runtime.runtimeGradientValid = true;
    runtime.runtimeGradientBlackbody = settings.blackbodyEnabled;
    runtime.runtimeGradientReference = settings.blackbodyReferenceTemperature;
    runtime.runtimeGradientIntensity = settings.blackbodyIntensity;
    runtime.runtimeGradientSourceKeys = settings.colorGradient.keys;
    runtime.runtimeGradientSourceCount = settings.colorGradient.keyCount;
    runtime.runtimeGradientSourceInterpolation = settings.colorGradient.interpolation;
    runtime.runtimeGradientSourceColorSpace = settings.colorGradient.colorSpace;
    runtime.runtimeGradientTemperatureInterpolation = settings.temperatureCurve.interpolation;
    runtime.runtimeGradientTemperatureKeys = settings.temperatureCurve.keys;
    runtime.runtimeGradientTemperatureCount = settings.temperatureCurve.keyCount;

    runtime.runtimeGradient = settings.colorGradient;
    if (!settings.blackbodyEnabled) {
        return;
    }
    const uint32_t count = (std::min)(runtime.runtimeGradient.keyCount,
                                      static_cast<uint32_t>(runtime.runtimeGradient.keys.size()));
    for (uint32_t index = 0; index < count; ++index) {
        const float kelvin = settings.temperatureCurve.Evaluate(runtime.runtimeGradient.keys[index].time);
        const math::Vector3 linear = ParticleBlackbodyLinear(
            kelvin, settings.blackbodyReferenceTemperature, settings.blackbodyIntensity);
        runtime.runtimeGradient.keys[index].color = ParticleLinearToSrgb(
            { linear.x, linear.y, linear.z, runtime.runtimeGradient.keys[index].color.w });
    }
}

float ParticleEmitter::GetEditorTimeScale(uint64_t currentFrame) const
{
    return (runtime.editorTimeScaleFrame + 2 >= currentFrame) ? runtime.editorTimeScale : 1.0f;
}

void ParticleEmitter::ResetPlayback()
{
    settings.playing                = true;
    runtime.playTime               = 0.0f;
    runtime.delayTime              = 0.0f;
    runtime.emitAccum              = 0.0f;
    runtime.burstPending           = 0;
    runtime.injectedSpawns.clear();
    runtime.burstCyclesFired.clear();
    runtime.prewarmed              = false;
    runtime.prewarmSpawnPending    = 0;
    runtime.hasLastEmitterPosition = false;
    runtime.emitterVelocity        = {};
    runtime.distanceEmitAccum      = 0.0f;
    runtime.randomState            = settings.randomSeed != 0 ? settings.randomSeed : 1;
    ClearParticles();
    // ロード直後やスクラブ開始時に、再生が 1 フレームも進まないまま粒子色を
    // 引かれることがある。実効グラデーションを先に用意しておく。
    RefreshRuntimeGradient();
}

void ParticleEmitter::Play(bool restart)
{
    if (restart) {
        ResetPlayback();
    }
    else {
        settings.playing = true;
    }
}

void ParticleEmitter::Stop(bool clear)
{
    settings.playing      = false;
    runtime.emitAccum     = 0.0f;
    runtime.burstPending  = 0;
    runtime.injectedSpawns.clear();
    if (clear) {
        ClearParticles();
    }
}

void ParticleEmitter::Burst(int count)
{
    const int capacity = (std::max)(settings.maxParticles, 0);
    const int pending = std::clamp(runtime.burstPending, 0, capacity);
    if (count > 0) {
        runtime.burstPending = pending + (std::min)(count, capacity - pending);
    }
}

void ParticleEmitter::ClearParticles()
{
    runtime.particles.clear();
    runtime.emitAccum = 0.0f;
    runtime.burstPending = 0;
    runtime.injectedSpawns.clear();
    runtime.playTime = 0.0f;
    runtime.delayTime = 0.0f;
    runtime.gpuClearPending = true;
    runtime.gpuWriteHead = 0;
    runtime.gpuSpawnCount = 0;
    runtime.collisionCountThisFrame = 0;
    runtime.prewarmSpawnPending = 0;
    runtime.emitThisFrame = false;
    runtime.visibleParticleCount = 0;
    runtime.isCulledThisFrame = false;
    runtime.deathCountThisFrame = 0;
}

}
