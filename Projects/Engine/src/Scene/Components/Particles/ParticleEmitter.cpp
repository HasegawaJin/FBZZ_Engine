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

namespace {

/// @brief 列挙値を int 経由で読み書きし、0 以上 maxValue 以下へ丸める。
template <typename Enum>
void ReflectClampedEnum(IReflector& r, const char* name, Enum& value, int maxValue)
{
    int raw = static_cast<int>(value);
    r.Field(name, raw);
    value = static_cast<Enum>(std::clamp(raw, 0, maxValue));
}

/// @brief ビットマスクを int 経由で読み書きする。IReflector は符号なし整数を扱わないが、ビットパターンは保たれる。
void ReflectBitmask(IReflector& r, const char* name, uint32_t& value)
{
    int raw = static_cast<int>(value);
    r.Field(name, raw);
    value = static_cast<uint32_t>(raw);
}

} // namespace

namespace {

/// @brief 基本の設定 (有効・色・サイズ・寿命・発生量・再生制御・乱数・マテリアル)を登録する。
void ReflectEmissionBasics(IReflector& r, ParticleEmitterSettings& s)
{
    r.Field("enabled", s.enabled);
    r.Field("emitPosition", s.emitPosition);
    r.Field("emitVelocity", s.emitVelocity);
    r.Field("velocitySpread", s.velocitySpread);
    r.ColorField("colorStart", s.colorStart);
    r.ColorField("colorEnd", s.colorEnd);
    r.Field("sizeStart", s.sizeStart);
    r.Field("sizeEnd", s.sizeEnd);
    r.Field("lifetime", s.lifetime);
    r.Field("lifetimeRandom", s.lifetimeRandom);
    r.Field("emitRate", s.emitRate);
    r.Field("maxParticles", s.maxParticles);
    r.Field("playing", s.playing);
    r.Field("loop", s.loop);
    r.Field("duration", s.duration);
    r.Field("startDelay", s.startDelay);
    r.Field("clearOnStop", s.clearOnStop);
    // IReflector は uint32_t 非対応のため int 経由で編集・保存する。
    int seed = static_cast<int>(s.randomSeed);
    r.Field("randomSeed", seed);
    s.randomSeed = static_cast<uint32_t>(seed < 1 ? 1 : seed);
    r.Field("materialPath", s.materialPath);
    r.Field("meshParticlePath", s.meshParticlePath);
}

/// @brief 発生形状と、そのサイズ・メッシュの指定を登録する。
void ReflectEmitterShape(IReflector& r, ParticleEmitterSettings& s)
{
    // 発生形状と、そのサイズ・メッシュの指定。
    ReflectClampedEnum(r, "shape", s.shape, 4);
    r.Field("sphereRadius", s.sphereRadius);
    r.Field("coneAngleDegrees", s.coneAngleDegrees);
    r.Field("coneRadius", s.coneRadius);
    r.Field("boxExtents", s.boxExtents);
    r.Field("meshShapePath", s.meshShapePath);
    r.Field("meshShapeIndex", s.meshShapeIndex);
    r.Field("meshShapeScale", s.meshShapeScale);
    r.Field("meshShapeFollowSkinnedAnimation", s.meshShapeFollowSkinnedAnimation);
    r.Field("meshShapeNormalVelocity", s.meshShapeNormalVelocity);
}

/// @brief 並べ替え・シミュレーション方式・描画方式と、見た目の設定を登録する。
void ReflectRenderAppearance(IReflector& r, ParticleEmitterSettings& s)
{
    // 並べ替え・シミュレーション方式・描画方式を、範囲内へ丸めて読み書きする。
    ReflectClampedEnum(r, "sortMode", s.sortMode, 1);
    ReflectClampedEnum(r, "simulationMode", s.simulationMode, 1);
    ReflectClampedEnum(r, "simulationSpace", s.simulationSpace, 1);
    ReflectClampedEnum(r, "renderMode", s.renderMode, 3);
    // 伸びる描画、サイズ・色の曲線、回転、プリウォームなど見た目の設定。
    r.Field("stretchedVelocityScale", s.stretchedVelocityScale);
    r.Field("stretchedLengthScale", s.stretchedLengthScale);
    r.Field("sizeCurvePower", s.sizeCurvePower);
    r.Field("colorCurvePower", s.colorCurvePower);
    r.Field("angularVelocityMin", s.angularVelocityMin);
    r.Field("angularVelocityMax", s.angularVelocityMax);
    r.Field("randomStartRotation", s.randomStartRotation);
    r.Field("renderPriority", s.renderPriority);
    r.Field("sizeAxisScale", s.sizeAxisScale);
    r.Field("colorVariation", s.colorVariation);
    r.Field("inheritVelocity", s.inheritVelocity);
    r.Field("useSizeCurve", s.useSizeCurve);
    r.Field("useVelocityCurve", s.useVelocityCurve);
    r.Field("useColorGradient", s.useColorGradient);
    r.Field("rateOverDistance", s.rateOverDistance);
    r.Field("prewarm", s.prewarm);
    ReflectClampedEnum(r, "gradientColorSpace", s.colorGradient.colorSpace, 2);
}

/// @brief カリング・LOD・フローフィールドの受け取り設定を登録する。
void ReflectCullingAndFlow(IReflector& r, ParticleEmitterSettings& s)
{
    // カリング・LOD・フローフィールドの受け取り設定。
    r.Field("cullingEnabled", s.culling.cullingEnabled);
    r.Field("cullingBoundsPadding", s.culling.cullingBoundsPadding);
    r.Field("lodEnabled", s.culling.lodEnabled);
    r.Field("lodNearDistance", s.culling.lodNearDistance);
    r.Field("lodFarDistance", s.culling.lodFarDistance);
    r.Field("lodNearRateScale", s.culling.lodNearRateScale);
    r.Field("lodFarRateScale", s.culling.lodFarRateScale);
    r.Field("screenCoverageThreshold", s.culling.screenCoverageThreshold);
    r.Field("pauseWhenCulled", s.culling.pauseWhenCulled);
    r.Field("receiveFlowFields", s.receiveFlowFields);
    // IReflector は符号なし整数を扱わない。ビットパターンは int 経由でも保たれる。
    ReflectBitmask(r, "flowFieldChannels", s.flowFieldChannels);
    // 粒子だけの加速度と、流れへの結合。どちらも «場» から出した値。
    r.Field("gravity", s.gravity);
    r.Field("flowCoupling", s.flowCoupling);
}

/// @brief 速度による見た目と、衝突の設定を登録する。
void ReflectSpeedAndCollision(IReflector& r, ParticleEmitterSettings& s)
{
    // ここから下は以前 Reflect に無く、コーデックにしか居なかった 44 項目
    // シーン保存はコーデック経由だが、AI バス (EditorBusDispatcher) と汎用 Inspector は
    // Reflect() を使う。片方にしかないと「保存されるが外から読めない」まま気付けない。

    // 速度による見た目
    r.Field("speedRange", s.speedRange);
    r.Field("useSpeedSizeCurve", s.useSpeedSizeCurve);
    r.Field("useSpeedColorGradient", s.useSpeedColorGradient);
    r.Field("useRotationCurve", s.useRotationCurve);
    r.Field("useDragCurve", s.useDragCurve);
    r.Field("useEmitRateCurve", s.useEmitRateCurve);

    // 衝突
    // 衝突の設定。
    ReflectClampedEnum(r, "collisionMode", s.collisionMode, 3);
    ReflectClampedEnum(r, "collisionResponse", s.collisionResponse, 2);
    r.Field("collisionRadius", s.collisionRadius);
    r.Field("collisionBounciness", s.collisionBounciness);
    r.Field("collisionDamping", s.collisionDamping);
    r.Field("collisionPlaneY", s.collisionPlaneY);
    // flowFieldChannels と同じ理由で int 経由 (IReflector は符号なし整数を扱わない)。
    ReflectBitmask(r, "collisionLayerMask", s.collisionLayerMask);
}

/// @brief 黒体放射・トレイル・パーティクルライトの設定を登録する。
void ReflectBlackbodyTrailLight(IReflector& r, ParticleEmitterSettings& s)
{
    // 黒体放射
    // 黒体放射、トレイル、パーティクルライトの設定。
    r.Field("blackbodyEnabled", s.blackbodyEnabled);
    r.Field("blackbodyReferenceTemperature", s.blackbodyReferenceTemperature);
    r.Field("blackbodyIntensity", s.blackbodyIntensity);

    // per-particle トレイル
    r.Field("trailEnabled", s.trail.trailEnabled);
    r.Field("trailPointCount", s.trail.trailPointCount);
    r.Field("trailSampleInterval", s.trail.trailSampleInterval);
    r.Field("trailWidthScale", s.trail.trailWidthScale);
    r.Field("trailAlphaScale", s.trail.trailAlphaScale);
    r.ColorField("trailColorTint", s.trail.trailColorTint);
    r.Field("trailRibbon", s.trail.trailRibbon);
    r.Field("trailRibbonWidth", s.trail.trailRibbonWidth);

    // 粒子を点光源にする
    r.Field("lightEnabled", s.light.lightEnabled);
    r.Field("lightRatio", s.light.lightRatio);
    r.Field("lightMaxCount", s.light.lightMaxCount);
    r.Field("lightRange", s.light.lightRange);
    r.Field("lightRangeFromSize", s.light.lightRangeFromSize);
    r.Field("lightIntensity", s.light.lightIntensity);
    r.Field("lightUseParticleColor", s.light.lightUseParticleColor);
    r.ColorField("lightColor", s.light.lightColor);
    r.Field("lightFadeWithAlpha", s.light.lightFadeWithAlpha);
}

/// @brief サブエミッターと、カーブ・グラデーション・Burst・内蔵の力を登録する。
void ReflectSubEmittersAndCurves(IReflector& r, ParticleEmitterSettings& s)
{
    // サブエミッター (scopeRoot はランタイム専用なので出さない)
    // サブエミッターの設定。
    r.Field("birthSubEmitter", s.birthSubEmitter);
    r.Field("deathSubEmitter", s.deathSubEmitter);
    r.Field("collisionSubEmitter", s.collisionSubEmitter);
    r.Field("subEmitterBurstCount", s.subEmitterBurstCount);
    r.Field("subEmitterInheritVelocity", s.subEmitterInheritVelocity);

    // カーブとグラデーション。IReflector は専用の仮想関数を持っているので、
    // コーデックの手書きと同じ形をそのまま表現できる。
    // 寿命・速度に応じたカーブとグラデーション。
    r.BeginField("sizeCurve", "Size over Lifetime");
    r.Field("sizeCurve", s.sizeCurve);
    r.EndField();
    r.Field("velocityCurve", s.velocityCurve);
    r.Field("rotationCurve", s.rotationCurve);
    r.Field("dragCurve", s.dragCurve);
    r.Field("emitRateCurve", s.emitRateCurve);
    r.Field("speedSizeCurve", s.speedSizeCurve);
    r.BeginField("temperatureCurve", "Temperature (K)");
    r.SetFieldMax(3000.0f);
    r.Field("temperatureCurve", s.temperatureCurve);
    r.EndField();
    r.Field("colorGradient", s.colorGradient);
    r.Field("speedColorGradient", s.speedColorGradient);

    ReflectParticleBursts(r, s.bursts);
    ReflectLocalForces(r, s.localForces);
}

} // namespace

void ParticleEmitterSettings::Reflect(IReflector& r)
{
    ReflectEmissionBasics(r, *this);
    ReflectEmitterShape(r, *this);
    ReflectRenderAppearance(r, *this);
    ReflectCullingAndFlow(r, *this);
    ReflectSpeedAndCollision(r, *this);
    ReflectBlackbodyTrailLight(r, *this);
    ReflectSubEmittersAndCurves(r, *this);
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
