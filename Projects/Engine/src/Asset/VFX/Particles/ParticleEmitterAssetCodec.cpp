/// @file    ParticleEmitterAssetCodec.cpp
/// @brief   ParticleEmitterの全authoringモジュールを欠落なくTOMLへ保存・復元する。
/// @author  Hasegawa Jin
/// @date    2026-07-20
#include <Engine/Asset/VFX/Particles/ParticleEmitterAssetCodec.hpp>

#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitterSettings.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::asset {
namespace {

toml::array WriteVector3(const math::Vector3& value)
{
    return toml::array{ value.x, value.y, value.z };
}

toml::array WriteVector4(const math::Vector4& value)
{
    return toml::array{ value.x, value.y, value.z, value.w };
}

math::Vector3 ReadVector3(const toml::node_view<const toml::node>& value,
                          const math::Vector3& fallback)
{
    const auto* array = value.as_array();
    if (array == nullptr || array->size() < 3) {
        return fallback;
    }
    return {
        static_cast<float>((*array)[0].value_or(static_cast<double>(fallback.x))),
        static_cast<float>((*array)[1].value_or(static_cast<double>(fallback.y))),
        static_cast<float>((*array)[2].value_or(static_cast<double>(fallback.z)))
    };
}

math::Vector4 ReadVector4(const toml::node_view<const toml::node>& value,
                          const math::Vector4& fallback)
{
    const auto* array = value.as_array();
    if (array == nullptr || array->size() < 4) {
        return fallback;
    }
    return {
        static_cast<float>((*array)[0].value_or(static_cast<double>(fallback.x))),
        static_cast<float>((*array)[1].value_or(static_cast<double>(fallback.y))),
        static_cast<float>((*array)[2].value_or(static_cast<double>(fallback.z))),
        static_cast<float>((*array)[3].value_or(static_cast<double>(fallback.w)))
    };
}

float ReadFloat(const toml::table& table, const char* key, float fallback)
{
    return static_cast<float>(table[key].value_or(static_cast<double>(fallback)));
}

int ReadInt(const toml::table& table, const char* key, int fallback)
{
    return static_cast<int>(table[key].value_or(static_cast<std::int64_t>(fallback)));
}

template<class T>
T ReadEnum(const toml::table& table, const char* key, T fallback, int maximum)
{
    return static_cast<T>(std::clamp(ReadInt(table, key, static_cast<int>(fallback)), 0, maximum));
}

toml::table WriteForce(const scene::FlowFieldSettings& force)
{
    toml::table item;
    item.insert("enabled", force.enabled);
    item.insert("fieldType", static_cast<std::int64_t>(force.fieldType));
    item.insert("space", static_cast<std::int64_t>(force.space));
    item.insert("strength", force.strength);
    item.insert("radius", force.radius);
    item.insert("falloffPower", force.falloffPower);
    item.insert("direction", WriteVector3(force.direction));
    item.insert("noiseFrequency", force.noiseFrequency);
    item.insert("noiseSpeed", force.noiseSpeed);
    item.insert("channels", static_cast<std::int64_t>(force.channels));
    item.insert("vectorFieldPath", force.vectorFieldPath);
    item.insert("vectorFieldExtents", WriteVector3(force.vectorFieldExtents));
    // @note 旧 vectorFieldTightness は書かない。全型が緩和になり、«どれだけ場へ従わせるか» は
    // ParticleEmitterSettings::flowCoupling が一手に持つ。
    return item;
}

scene::FlowFieldSettings ReadForce(const toml::table& item)
{
    scene::FlowFieldSettings force;
    force.enabled = item["enabled"].value_or(force.enabled);
    force.fieldType = ReadEnum(item, "fieldType", force.fieldType,
                               scene::kFlowFieldTypeCount - 1);
    force.space = ReadEnum(item, "space", force.space, 1);
    force.strength = ReadFloat(item, "strength", force.strength);
    force.radius = ReadFloat(item, "radius", force.radius);
    force.falloffPower = ReadFloat(item, "falloffPower", force.falloffPower);
    force.direction = ReadVector3(item["direction"], force.direction);
    force.noiseFrequency = ReadFloat(item, "noiseFrequency", force.noiseFrequency);
    force.noiseSpeed = ReadFloat(item, "noiseSpeed", force.noiseSpeed);
    force.channels = static_cast<std::uint32_t>(
        item["channels"].value_or(static_cast<std::int64_t>(force.channels)));
    force.vectorFieldPath = item["vectorFieldPath"].value_or(force.vectorFieldPath);
    force.vectorFieldExtents = ReadVector3(item["vectorFieldExtents"], force.vectorFieldExtents);
    return force;
}

/// @note 内蔵の力が個別フィールドだった頃 (〜2026-09-11) の .scene / .particle / .vfx を読む。
/// @note 見た目のキー (.mat へ移した 34 項目) は警告して捨てるだけで済んだが、こちらは重力
/// @note そのものなので値は移して形だけ変える。捨てると既存のエフェクトが全部その場に浮き、
/// @note «浮いている» は設定ミスと区別が付かない。
/// @note 単位はこの時点で新しい意味 (流速 [m/s]) へ揃える。読み込み側で済ませておかないと
/// @note GPU へ旧単位が渡り、CPU / GPU で軌道が割れる。
void MigrateLegacyForces(const toml::table& table, scene::ParticleEmitterSettings& emitter)
{
    using scene::FlowFieldSettings;
    using scene::FlowFieldSpace;
    using scene::FlowFieldType;

    emitter.localForces.clear();

    // 旧 gravity は加速度そのもの。場に相乗りしていたのをエミッターの加速度へ戻すだけで、
    // 単位換算は要らない。
    emitter.gravity = ReadVector3(table["gravity"], scene::kDefaultParticleGravity);

    // 旧 velocityDamping [1/s] = 新 flowCoupling。同じ単位なのでそのまま写す。
    emitter.flowCoupling = ReadFloat(table, "velocityDamping", emitter.flowCoupling);

    if (const float noise = ReadFloat(table, "noiseStrength", 0.0f); noise > 0.0f) {
        FlowFieldSettings curl;
        curl.fieldType      = FlowFieldType::Curl;
        curl.space          = FlowFieldSpace::World;
        curl.strength       = noise * scene::kLegacyAccelerationToFlowSpeed;
        curl.radius         = 0.0f;
        curl.noiseFrequency = ReadFloat(table, "noiseFrequency", 0.5f);
        curl.noiseSpeed     = ReadFloat(table, "noiseSpeed", 1.0f);
        emitter.localForces.push_back(curl);
    }

    if (const float orbital = ReadFloat(table, "orbitalVelocity", 0.0f); orbital != 0.0f) {
        FlowFieldSettings vortex;
        vortex.fieldType = FlowFieldType::Vortex;
        vortex.space     = FlowFieldSpace::Emitter;
        vortex.direction = ReadVector3(table["orbitalAxis"], math::Vector3{ 0.0f, 1.0f, 0.0f });
        vortex.strength  = orbital * scene::kLegacyAccelerationToFlowSpeed;
        vortex.radius    = 0.0f;
        emitter.localForces.push_back(vortex);
    }

    // 旧 radialVelocity は «正で外向き / 負で吸い込み»。Source の strength と同じ符号規約
    // なので、負のまま Source として持たせれば挙動が一致する (Sink へ倒す必要はない)。
    if (const float radial = ReadFloat(table, "radialVelocity", 0.0f); radial != 0.0f) {
        FlowFieldSettings source;
        source.fieldType = FlowFieldType::Source;
        source.space     = FlowFieldSpace::Emitter;
        source.strength  = radial * scene::kLegacyAccelerationToFlowSpeed;
        source.radius    = 0.0f;
        emitter.localForces.push_back(source);
    }
}

/// @note «流れ» になる前 (〜2026-09-16) の localForces を新しい単位へ写す。
/// @note 旧ファイルの判定は flowCoupling キーの有無。version キーを持たない形式なので、
/// @note «新しい書き手だけが必ず書くキー» を見るしかない。localForces の中身では判定できない
/// @note (旧ファイルでも Drag を持たないエミッターは珍しくない)。
void MigrateLegacyForceUnits(scene::ParticleEmitterSettings& emitter)
{
    using scene::FlowFieldSettings;
    using scene::FlowFieldType;

    // この形式では重力も «場» の 1 本として書かれている。既定値を足しに行くと二重になる。
    emitter.gravity = math::Vector3::ZERO;

    std::vector<FlowFieldSettings> migrated;
    migrated.reserve(emitter.localForces.size());
    for (FlowFieldSettings& force : emitter.localForces) {
        // 旧 Drag は «型の皮をかぶった結合係数»。単位 [1/s] が同じなのでそのまま写して型を消す。
        if (force.fieldType == FlowFieldType::LegacyDrag) {
            emitter.flowCoupling = force.strength;
            continue;
        }
        // 旧 «下向きの一定加速» は重力を場へ相乗りさせていたもの。エミッターの加速度へ戻す。
        // 判定は «World 空間の Uniform で、向きがほぼ真下» (0.99 = 8 度以内)。
        if (force.fieldType == FlowFieldType::Uniform
            && force.space == scene::FlowFieldSpace::World) {
            const float length = force.direction.Length();
            const math::Vector3 dir = length > 1.0e-6f ? force.direction * (1.0f / length)
                                                       : math::Vector3::ZERO;
            if (dir.y <= -0.99f) {
                emitter.gravity = emitter.gravity + dir * force.strength;
                continue;
            }
        }
        // それ以外は加速度 [m/s^2] として書かれていた値を流速 [m/s] へ写す。
        force.strength *= scene::kLegacyAccelerationToFlowSpeed;
        migrated.push_back(force);
    }
    emitter.localForces = std::move(migrated);
}

} // namespace

/// @note カーブとグラデーションは補間モードとキー配列を 1 テーブルへまとめて保存する。
namespace {

toml::array WriteCurveKeys(const scene::ParticleCurve& curve)
{
    toml::array array;
    const std::uint32_t count = (std::min)(curve.keyCount,
        static_cast<std::uint32_t>(curve.keys.size()));
    for (std::uint32_t index = 0; index < count; ++index) {
        array.push_back(toml::array{ curve.keys[index].time, curve.keys[index].value });
    }
    return array;
}

/// @note 補間モードを int から復元する。範囲外は Linear へ倒す (壊れたアセットで落とさない)。
scene::ParticleCurveInterpolation ReadInterpolation(const toml::node_view<const toml::node>& value)
{
    const int mode = static_cast<int>(value.value_or(std::int64_t{0}));
    return static_cast<scene::ParticleCurveInterpolation>(
        std::clamp(mode, 0, static_cast<int>(scene::ParticleCurveInterpolation::Smooth)));
}

/// @note キー配列を取り出す。2 つの表記を両方受け付ける。
/// @note テーブル形式: curve = { interp = 0, keys = [[t, v], ...] } (Editor が書き出す形)
/// @note 配列形式:     curve = [[t, v], ...] (.scene と手書きアセットの形)
/// @note 手書きの .vfx (Assets/VFX/Templates/*) は配列形式のため、テーブル形式しか
/// @note 受け付けなかった旧実装では既定値 (白 → 透明) のまま読まれ、テンプレートが
/// @note 白い粒子になっていた。配列形式を受け付ければ既存アセットは書き換えず直る。
const toml::array* CurveKeyArray(const toml::node_view<const toml::node>& value)
{
    if (const auto* table = value.as_table()) {
        return (*table)["keys"].as_array();
    }
    return value.as_array();
}

} // namespace

toml::table SerializeParticleCurve(const scene::ParticleCurve& curve)
{
    toml::table table;
    table.insert("interp", static_cast<std::int64_t>(curve.interpolation));
    table.insert("keys", WriteCurveKeys(curve));
    return table;
}

void DeserializeParticleCurve(const toml::table& table, const char* key,
                              scene::ParticleCurve& outCurve)
{
    const auto value = table[key];
    const auto* array = CurveKeyArray(value);
    if (array == nullptr || array->empty()) {
        return;
    }
    if (const auto* asTable = value.as_table()) {
        outCurve.interpolation = ReadInterpolation((*asTable)["interp"]);
    }
    outCurve.keyCount = static_cast<std::uint32_t>((std::min)(array->size(), outCurve.keys.size()));
    for (std::uint32_t index = 0; index < outCurve.keyCount; ++index) {
        const auto* entry = (*array)[index].as_array();
        if (entry == nullptr || entry->size() < 2) {
            continue;
        }
        outCurve.keys[index].time = static_cast<float>((*entry)[0].value_or(0.0));
        outCurve.keys[index].value = static_cast<float>((*entry)[1].value_or(0.0));
    }
}

toml::table SerializeParticleGradient(const scene::ParticleGradient& gradient)
{
    toml::array array;
    const std::uint32_t count = (std::min)(gradient.keyCount,
        static_cast<std::uint32_t>(gradient.keys.size()));
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& key = gradient.keys[index];
        array.push_back(toml::array{ key.time, key.color.x, key.color.y, key.color.z, key.color.w });
    }
    toml::table table;
    table.insert("interp", static_cast<std::int64_t>(gradient.interpolation));
    table.insert("space", static_cast<std::int64_t>(gradient.colorSpace));
    table.insert("keys", std::move(array));
    return table;
}

void DeserializeParticleGradient(const toml::table& table, const char* key,
                                 scene::ParticleGradient& outGradient)
{
    const auto value = table[key];
    const auto* array = CurveKeyArray(value);
    if (array == nullptr || array->empty()) {
        return;
    }
    if (const auto* asTable = value.as_table()) {
        outGradient.interpolation = ReadInterpolation((*asTable)["interp"]);
        // 未記載の既存アセットは Gamma (従来の挙動) のまま読む。
        const int space = static_cast<int>((*asTable)["space"].value_or<std::int64_t>(
            static_cast<std::int64_t>(scene::ParticleColorSpace::Gamma)));
        outGradient.colorSpace = static_cast<scene::ParticleColorSpace>(
            std::clamp(space, 0, static_cast<int>(scene::ParticleColorSpace::Oklab)));
    }
    outGradient.keyCount =
        static_cast<std::uint32_t>((std::min)(array->size(), outGradient.keys.size()));
    for (std::uint32_t index = 0; index < outGradient.keyCount; ++index) {
        const auto* entry = (*array)[index].as_array();
        if (entry == nullptr || entry->size() < 5) {
            continue;
        }
        outGradient.keys[index].time = static_cast<float>((*entry)[0].value_or(0.0));
        outGradient.keys[index].color = {
            static_cast<float>((*entry)[1].value_or(1.0)),
            static_cast<float>((*entry)[2].value_or(1.0)),
            static_cast<float>((*entry)[3].value_or(1.0)),
            static_cast<float>((*entry)[4].value_or(1.0))
        };
    }
}

namespace {

/// @brief 保存と復元で共通の TOML キーと設定メンバーを対応付ける。
template<class Settings, class Field>
void VisitEmitterFields(Settings& emitter, Field field)
{
    field("velocitySpread", emitter.velocitySpread);
    field("sizeStart", emitter.sizeStart);
    field("sizeEnd", emitter.sizeEnd);
    field("lifetime", emitter.lifetime);
    field("lifetimeRandom", emitter.lifetimeRandom);
    field("emitRate", emitter.emitRate);
    field("maxParticles", emitter.maxParticles);
    field("enabled", emitter.enabled);
    field("playing", emitter.playing);
    field("loop", emitter.loop);
    field("duration", emitter.duration);
    field("startDelay", emitter.startDelay);
    field("clearOnStop", emitter.clearOnStop);
    field("sphereRadius", emitter.sphereRadius);
    field("coneAngleDegrees", emitter.coneAngleDegrees);
    field("coneRadius", emitter.coneRadius);
    field("meshShapePath", emitter.meshShapePath);
    field("meshShapeIndex", emitter.meshShapeIndex);
    field("meshShapeScale", emitter.meshShapeScale);
    field("meshShapeFollowSkinnedAnimation", emitter.meshShapeFollowSkinnedAnimation);
    field("meshShapeNormalVelocity", emitter.meshShapeNormalVelocity);
    field("stretchedVelocityScale", emitter.stretchedVelocityScale);
    field("stretchedLengthScale", emitter.stretchedLengthScale);
    field("renderPriority", emitter.renderPriority);
    field("collisionRadius", emitter.collisionRadius);
    field("collisionBounciness", emitter.collisionBounciness);
    field("collisionDamping", emitter.collisionDamping);
    field("collisionPlaneY", emitter.collisionPlaneY);
    field("materialPath", emitter.materialPath);
    field("meshParticlePath", emitter.meshParticlePath);
    field("colorVariation", emitter.colorVariation);
    field("sizeCurvePower", emitter.sizeCurvePower);
    field("colorCurvePower", emitter.colorCurvePower);
    field("angularVelocityMin", emitter.angularVelocityMin);
    field("angularVelocityMax", emitter.angularVelocityMax);
    field("randomStartRotation", emitter.randomStartRotation);
    field("useSizeCurve", emitter.useSizeCurve);
    field("useVelocityCurve", emitter.useVelocityCurve);
    field("useColorGradient", emitter.useColorGradient);
    field("useEmitRateCurve", emitter.useEmitRateCurve);
    field("speedRange", emitter.speedRange);
    field("useSpeedSizeCurve", emitter.useSpeedSizeCurve);
    field("useSpeedColorGradient", emitter.useSpeedColorGradient);
    field("useRotationCurve", emitter.useRotationCurve);
    field("useDragCurve", emitter.useDragCurve);
    field("inheritVelocity", emitter.inheritVelocity);
    field("rateOverDistance", emitter.rateOverDistance);
    field("prewarm", emitter.prewarm);
    field("birthSubEmitter", emitter.birthSubEmitter);
    field("deathSubEmitter", emitter.deathSubEmitter);
    field("collisionSubEmitter", emitter.collisionSubEmitter);
    field("subEmitterBurstCount", emitter.subEmitterBurstCount);
    field("subEmitterInheritVelocity", emitter.subEmitterInheritVelocity);
    field("trailEnabled", emitter.trail.trailEnabled);
    field("trailPointCount", emitter.trail.trailPointCount);
    field("trailSampleInterval", emitter.trail.trailSampleInterval);
    field("trailWidthScale", emitter.trail.trailWidthScale);
    field("trailAlphaScale", emitter.trail.trailAlphaScale);
    field("trailRibbon", emitter.trail.trailRibbon);
    field("trailRibbonWidth", emitter.trail.trailRibbonWidth);
    field("blackbodyEnabled", emitter.blackbodyEnabled);
    field("blackbodyReferenceTemperature", emitter.blackbodyReferenceTemperature);
    field("blackbodyIntensity", emitter.blackbodyIntensity);
    field("cullingEnabled", emitter.culling.cullingEnabled);
    field("cullingBoundsPadding", emitter.culling.cullingBoundsPadding);
    field("lodEnabled", emitter.culling.lodEnabled);
    field("lodNearDistance", emitter.culling.lodNearDistance);
    field("lodFarDistance", emitter.culling.lodFarDistance);
    field("lodNearRateScale", emitter.culling.lodNearRateScale);
    field("lodFarRateScale", emitter.culling.lodFarRateScale);
    field("screenCoverageThreshold", emitter.culling.screenCoverageThreshold);
    field("pauseWhenCulled", emitter.culling.pauseWhenCulled);
    field("lightEnabled", emitter.light.lightEnabled);
    field("lightRatio", emitter.light.lightRatio);
    field("lightMaxCount", emitter.light.lightMaxCount);
    field("lightRange", emitter.light.lightRange);
    field("lightRangeFromSize", emitter.light.lightRangeFromSize);
    field("lightIntensity", emitter.light.lightIntensity);
    field("lightUseParticleColor", emitter.light.lightUseParticleColor);
    field("lightFadeWithAlpha", emitter.light.lightFadeWithAlpha);
    field("receiveFlowFields", emitter.receiveFlowFields);
    field("flowCoupling", emitter.flowCoupling);
    field("emitPosition", emitter.emitPosition);
    field("emitVelocity", emitter.emitVelocity);
    field("colorStart", emitter.colorStart);
    field("colorEnd", emitter.colorEnd);
    field("gravity", emitter.gravity);
    field("boxExtents", emitter.boxExtents);
    field("sizeAxisScale", emitter.sizeAxisScale);
    field("trailColorTint", emitter.trail.trailColorTint);
    field("lightColor", emitter.light.lightColor);
    field("sizeCurve", emitter.sizeCurve);
    field("velocityCurve", emitter.velocityCurve);
    field("rotationCurve", emitter.rotationCurve);
    field("dragCurve", emitter.dragCurve);
    field("temperatureCurve", emitter.temperatureCurve);
    field("emitRateCurve", emitter.emitRateCurve);
    field("speedSizeCurve", emitter.speedSizeCurve);
    field("colorGradient", emitter.colorGradient);
    field("speedColorGradient", emitter.speedColorGradient);
}

} // namespace

toml::table SerializeParticleEmitterSettings(const scene::ParticleEmitterSettings& emitter)
{
    toml::table table;
    VisitEmitterFields(emitter, [&table](const char* key, const auto& value) {
        using Value = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, math::Vector3>) {
            table.insert(key, WriteVector3(value));
        } else if constexpr (std::is_same_v<Value, math::Vector4>) {
            table.insert(key, WriteVector4(value));
        } else if constexpr (std::is_same_v<Value, scene::ParticleCurve>) {
            table.insert(key, SerializeParticleCurve(value));
        } else if constexpr (std::is_same_v<Value, scene::ParticleGradient>) {
            table.insert(key, SerializeParticleGradient(value));
        } else {
            table.insert(key, value);
        }
    });

    // 列挙値、乱数シード、ビットマスクは整数表現で保存する。
    table.insert("randomSeed", static_cast<std::int64_t>(emitter.randomSeed));
    table.insert("shape", static_cast<std::int64_t>(emitter.shape));
    table.insert("sortMode", static_cast<std::int64_t>(emitter.sortMode));
    table.insert("simulationMode", static_cast<std::int64_t>(emitter.simulationMode));
    table.insert("simulationSpace", static_cast<std::int64_t>(emitter.simulationSpace));
    table.insert("renderMode", static_cast<std::int64_t>(emitter.renderMode));
    table.insert("collisionMode", static_cast<std::int64_t>(emitter.collisionMode));
    table.insert("collisionResponse", static_cast<std::int64_t>(emitter.collisionResponse));
    table.insert("flowFieldChannels", static_cast<std::int64_t>(emitter.flowFieldChannels));
    table.insert("collisionLayerMask", static_cast<std::int64_t>(emitter.collisionLayerMask));

    toml::array bursts;
    for (const auto& burst : emitter.bursts) {
        toml::table item;
        item.insert("time", burst.time);
        item.insert("count", static_cast<std::int64_t>(burst.count));
        item.insert("cycles", static_cast<std::int64_t>(burst.cycles));
        item.insert("interval", burst.interval);
        item.insert("probability", burst.probability);
        bursts.push_back(std::move(item));
    }
    table.insert("bursts", std::move(bursts));

    toml::array forces;
    for (const auto& force : emitter.localForces) {
        forces.push_back(WriteForce(force));
    }
    table.insert("localForces", std::move(forces));
    return table;
}

/// @note 見た目の設定は .mat の [particle] へ移った (2026-08-24)。
/// @note 旧いシーン / .vfx にはまだキーが残っているので、黙って捨てずに一度だけ知らせる。
/// @note 読み込みの副作用でアセットを書き換えると «開いただけでプロジェクトが変わる» ことになり、
/// @note 1 つの .mat を複数のエミッターが共有していると採用すべき値も決められないため、
/// @note .mat へは自動で書き込まず、どこに何が残っているかだけ示して移す判断は担当者に任せる。
void WarnLegacyParticleLookKeys(const toml::table& table)
{
    static constexpr const char* kLegacyKeys[] = {
        "blendMode", "alphaSource", "spriteColumns", "spriteRows", "spriteStartFrame",
        "spriteEndFrame", "flipbookMode", "flipbookFramesPerSecond", "flipbookFrameBlending",
        "spriteRandomStartFrame", "spriteRandomRow", "motionVectorFlipbook",
        "motionVectorTexturePath", "motionVectorStrength", "softParticles",
        "softParticleFadeDistance", "distortion", "distortionStrength", "distortionChromatic",
        "distortionTexturePath", "sixWayLighting", "lightingStrength", "smokeWrap",
        "smokeTransmission", "smokeBackScatterPower", "volumetric", "volumetricSteps",
        "volumetricDensity", "volumetricAnisotropy", "volumetricNoiseScale",
        "receiveShadows", "shadowStrength", "selfShadowStrength", "emissiveScale",
    };
    std::string found;
    for (const char* key : kLegacyKeys) {
        if (!table.contains(key)) {
            continue;
        }
        if (!found.empty()) {
            found += ", ";
        }
        found += key;
    }
    if (found.empty()) {
        return;
    }
    FBZZ_LOG_WARN("ParticleEmitter: これらの見た目設定は .mat の [particle] へ移りました。"
                  "値は読み込まれません — materialPath の .mat 側で設定し直してください: %s",
                  found.c_str());
}

void DeserializeParticleEmitterSettings(const toml::table& table,
                                        scene::ParticleEmitterSettings& outEmitter)
{
    WarnLegacyParticleLookKeys(table);
    // 旧キーを既定の入力にし、新キーがあれば優先する。flowCoupling も力の移行前に読む。
    outEmitter.receiveFlowFields = table["receiveForceFields"].value_or(outEmitter.receiveFlowFields);
    VisitEmitterFields(outEmitter, [&table](const char* key, auto& value) {
        using Value = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, float>) {
            value = ReadFloat(table, key, value);
        } else if constexpr (std::is_same_v<Value, int>) {
            value = ReadInt(table, key, value);
        } else if constexpr (std::is_same_v<Value, math::Vector3>) {
            value = ReadVector3(table[key], value);
        } else if constexpr (std::is_same_v<Value, math::Vector4>) {
            value = ReadVector4(table[key], value);
        } else if constexpr (std::is_same_v<Value, scene::ParticleCurve>) {
            DeserializeParticleCurve(table, key, value);
        } else if constexpr (std::is_same_v<Value, scene::ParticleGradient>) {
            DeserializeParticleGradient(table, key, value);
        } else {
            static_assert(std::is_same_v<Value, bool> || std::is_same_v<Value, std::string>);
            value = table[key].value_or(value);
        }
    });

    // シードの下限と列挙値の範囲を保ち、旧マスクより新キーを優先する。
    outEmitter.randomSeed = static_cast<std::uint32_t>((std::max)(ReadInt(table, "randomSeed", 1), 1));
    outEmitter.shape = ReadEnum(table, "shape", outEmitter.shape, 4);
    outEmitter.sortMode = ReadEnum(table, "sortMode", outEmitter.sortMode, 1);
    outEmitter.simulationMode = ReadEnum(table, "simulationMode", outEmitter.simulationMode, 1);
    outEmitter.simulationSpace = ReadEnum(table, "simulationSpace", outEmitter.simulationSpace, 1);
    outEmitter.renderMode = ReadEnum(table, "renderMode", outEmitter.renderMode, 3);
    outEmitter.collisionMode = ReadEnum(table, "collisionMode", outEmitter.collisionMode, 3);
    outEmitter.collisionResponse = ReadEnum(table, "collisionResponse", outEmitter.collisionResponse, 2);
    outEmitter.flowFieldChannels = static_cast<std::uint32_t>(
        table["forceFieldChannels"].value_or(static_cast<std::int64_t>(outEmitter.flowFieldChannels)));
    outEmitter.flowFieldChannels = static_cast<std::uint32_t>(
        table["flowFieldChannels"].value_or(static_cast<std::int64_t>(outEmitter.flowFieldChannels)));
    outEmitter.collisionLayerMask = static_cast<std::uint32_t>(
        table["collisionLayerMask"].value_or(static_cast<std::int64_t>(outEmitter.collisionLayerMask)));

    outEmitter.bursts.clear();
    if (const auto* bursts = table["bursts"].as_array()) {
        for (const auto& node : *bursts) {
            const auto* item = node.as_table();
            if (item == nullptr) {
                continue;
            }
            scene::ParticleBurst burst;
            burst.time = ReadFloat(*item, "time", burst.time);
            burst.count = ReadInt(*item, "count", burst.count);
            burst.cycles = (std::max)(ReadInt(*item, "cycles", burst.cycles), 1);
            burst.interval = (std::max)(ReadFloat(*item, "interval", burst.interval), 0.0f);
            burst.probability = std::clamp(ReadFloat(*item, "probability", burst.probability), 0.0f, 1.0f);
            outEmitter.bursts.push_back(burst);
        }
    }

    // 内蔵の流れ。キーがあれば新形式、無ければ旧フィールドから組み立てる。
    // 「空のリストを保存した」と「旧ファイル」は区別が要る。前者は力ゼロが意図なので、
    // キーの有無で判定する (要素数では区別できない)。
    if (const auto* forces = table["localForces"].as_array()) {
        outEmitter.localForces.clear();
        for (const auto& node : *forces) {
            if (const auto* item = node.as_table()) {
                outEmitter.localForces.push_back(ReadForce(*item));
            }
        }
        // 単位が «加速度» だった頃 (〜2026-09-16) のリストを流速へ写す。
        // 判定は flowCoupling キーの有無 — 新しい書き手だけが必ず書くキーで、
        // version キーを持たないこの形式ではこれが唯一の目印になる。
        if (!table.contains("flowCoupling")) {
            MigrateLegacyForceUnits(outEmitter);
        }
    } else {
        MigrateLegacyForces(table, outEmitter);
    }

    // ランタイム状態はここでは触れない (この型が持っていない)。
    // コンポーネントへ流し込んだ呼び出し側が ResetPlayback() で初期化する。
}

} // namespace fbzz::asset
