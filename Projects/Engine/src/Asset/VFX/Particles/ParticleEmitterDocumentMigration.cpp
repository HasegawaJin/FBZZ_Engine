/// @file    ParticleEmitterDocumentMigration.cpp
/// @brief   旧形式の ParticleEmitter TOML 表を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Asset/VFX/Particles/ParticleEmitterDocumentMigration.hpp>

#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace fbzz::asset {
namespace {

/// @brief 旧形式が書かれた当時の既定値。現行の既定値とは切り離して固定する。
/// @note 旧ファイルの «キーが無い» は «その当時の既定値» を意味する。現行の既定が変わっても意味を変えない。
constexpr float kOldDefaultGravityY = -5.0f;
constexpr float kOldDefaultStrength = 5.0f;
constexpr float kOldDefaultRadius = 5.0f;
constexpr float kOldDefaultNoiseFrequency = 0.5f;
constexpr float kOldDefaultNoiseSpeed = 1.0f;

/// @brief 旧 strength [m/s^2] を流速 [m/s] へ写す係数。
/// @note 導出: 旧式は静止粒子に対し dv = a·dt、新式は dv = (v_flow − 0)·k·dt。等置して v_flow = a / k。
/// @note k は当時の既定の結合係数 5.0 [1/s]。旧 Drag の strength は [1/s] なので掛けない。
constexpr float kAccelerationToFlowSpeed = 1.0f / 5.0f;

/// @brief 旧 FlowFieldType の整数値。Drag (5) は読み込み専用の値で、現行の enum には無い。
constexpr int kTypeUniform = 0;
constexpr int kTypeSource = 2;
constexpr int kTypeVortex = 3;
constexpr int kTypeCurl = 4;
constexpr int kTypeLegacyDrag = 5;
constexpr int kTypeMaximum = 6;
constexpr int kSpaceWorld = 0;
constexpr int kSpaceEmitter = 1;

struct Vec3 {
    float x = 0.0f; ///< X 成分。
    float y = 0.0f; ///< Y 成分。
    float z = 0.0f; ///< Z 成分。
};

float GetFloat(const toml::table& table, const char* key, float fallback)
{
    return static_cast<float>(table[key].value_or(static_cast<double>(fallback)));
}

int GetInt(const toml::table& table, const char* key, int fallback)
{
    return static_cast<int>(table[key].value_or(static_cast<std::int64_t>(fallback)));
}

Vec3 GetVec3(const toml::table& table, const char* key, Vec3 fallback)
{
    const auto* array = table[key].as_array();
    if (array == nullptr || array->size() < 3) {
        return fallback;
    }
    return {
        static_cast<float>((*array)[0].value_or(static_cast<double>(fallback.x))),
        static_cast<float>((*array)[1].value_or(static_cast<double>(fallback.y))),
        static_cast<float>((*array)[2].value_or(static_cast<double>(fallback.z)))
    };
}

toml::array ToArray(Vec3 value)
{
    return toml::array{ value.x, value.y, value.z };
}

/// @brief .mat の [particle] へ移った見た目のキー (2026-08-24)。
constexpr const char* kLookKeys[] = {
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

/// @brief 旧キー名を新キー名へ改名する。新キーがあれば新キーを優先し、旧キーは捨てる。
bool RenameKey(toml::table& table, const char* oldKey, const char* newKey)
{
    const auto* node = table.get(oldKey);
    if (node == nullptr) {
        return false;
    }
    if (!table.contains(newKey)) {
        node->visit([&table, newKey](const auto& value) { table.insert(newKey, value); });
    }
    table.erase(oldKey);
    return true;
}

/// @brief 〜2026-09-11 の形式。重力・減衰・乱流・周回・放射の個別キーを localForces へ組み立てる。
/// @note 重力はエミッターの加速度のまま (換算なし)。減衰 [1/s] は flowCoupling と同じ単位でそのまま写す。
/// @note 周回・放射・乱流は加速度として書かれていたので流速へ換算する。
/// @note 周回はエミッター原点まわりの運動なので Space = Emitter。放射の負値は吸い込みで、Source の負の強さと
/// @note 同じ符号規約なので符号を保つ (Sink へ倒さない)。
void MigrateFlatMotionKeys(toml::table& table)
{
    const Vec3 gravity = GetVec3(table, "gravity", { 0.0f, kOldDefaultGravityY, 0.0f });
    table.insert_or_assign("gravity", ToArray(gravity));

    if (table.contains("velocityDamping")) {
        table.insert_or_assign("flowCoupling", GetFloat(table, "velocityDamping", 0.0f));
    }

    toml::array forces;
    if (const float noise = GetFloat(table, "noiseStrength", 0.0f); noise > 0.0f) {
        toml::table curl;
        curl.insert("fieldType", static_cast<std::int64_t>(kTypeCurl));
        curl.insert("space", static_cast<std::int64_t>(kSpaceWorld));
        curl.insert("strength", noise * kAccelerationToFlowSpeed);
        curl.insert("radius", 0.0f);
        curl.insert("noiseFrequency", GetFloat(table, "noiseFrequency", kOldDefaultNoiseFrequency));
        curl.insert("noiseSpeed", GetFloat(table, "noiseSpeed", kOldDefaultNoiseSpeed));
        forces.push_back(std::move(curl));
    }
    if (const float orbital = GetFloat(table, "orbitalVelocity", 0.0f); orbital != 0.0f) {
        toml::table vortex;
        vortex.insert("fieldType", static_cast<std::int64_t>(kTypeVortex));
        vortex.insert("space", static_cast<std::int64_t>(kSpaceEmitter));
        vortex.insert("direction", ToArray(GetVec3(table, "orbitalAxis", { 0.0f, 1.0f, 0.0f })));
        vortex.insert("strength", orbital * kAccelerationToFlowSpeed);
        vortex.insert("radius", 0.0f);
        forces.push_back(std::move(vortex));
    }
    if (const float radial = GetFloat(table, "radialVelocity", 0.0f); radial != 0.0f) {
        toml::table source;
        source.insert("fieldType", static_cast<std::int64_t>(kTypeSource));
        source.insert("space", static_cast<std::int64_t>(kSpaceEmitter));
        source.insert("strength", radial * kAccelerationToFlowSpeed);
        source.insert("radius", 0.0f);
        forces.push_back(std::move(source));
    }
    table.insert_or_assign("localForces", std::move(forces));

    for (const char* key : { "velocityDamping", "noiseStrength", "noiseFrequency", "noiseSpeed",
                             "orbitalVelocity", "orbitalAxis", "radialVelocity" }) {
        table.erase(key);
    }
}

/// @brief 2026-09-11〜09-16 の形式。localForces の strength を加速度から流速へ、Drag を flowCoupling へ移す。
/// @note この形式では重力も «場» の 1 本として書かれていたので、gravity は 0 から数え直す。
/// @note Drag (fieldType = 5) は «型の皮をかぶった結合係数»。単位 [1/s] が同じなのでそのまま flowCoupling へ写して消す。
/// @note World 空間の Uniform で向きが真下に近い (0.99 = 8 度以内) ものは重力を場へ相乗りさせていたもの。
/// @note エミッターの加速度へ戻す。それ以外は加速度 [m/s^2] を流速 [m/s] へ換算する。
void MigrateAccelerationForces(toml::table& table)
{
    Vec3 gravity;
    toml::array migrated;
    if (const auto* forces = table["localForces"].as_array()) {
        for (const auto& node : *forces) {
            const auto* item = node.as_table();
            if (item == nullptr) {
                continue;
            }
            const int type = std::clamp(GetInt(*item, "fieldType", kTypeUniform), 0, kTypeMaximum);
            const int space = std::clamp(GetInt(*item, "space", kSpaceWorld), 0, 1);
            const float strength = GetFloat(*item, "strength", kOldDefaultStrength);

            if (type == kTypeLegacyDrag) {
                table.insert_or_assign("flowCoupling", strength);
                continue;
            }
            if (type == kTypeUniform && space == kSpaceWorld) {
                const Vec3 direction = GetVec3(*item, "direction", { 1.0f, 0.0f, 0.0f });
                const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y
                                               + direction.z * direction.z);
                const Vec3 unit = length > 1.0e-6f
                    ? Vec3{ direction.x / length, direction.y / length, direction.z / length }
                    : Vec3{};
                if (unit.y <= -0.99f) {
                    gravity = { gravity.x + unit.x * strength, gravity.y + unit.y * strength,
                                gravity.z + unit.z * strength };
                    continue;
                }
            }
            toml::table converted = *item;
            converted.insert_or_assign("strength", strength * kAccelerationToFlowSpeed);
            migrated.push_back(std::move(converted));
        }
    }
    table.insert_or_assign("gravity", ToArray(gravity));
    table.insert_or_assign("localForces", std::move(migrated));
}

/// @brief 色空間が平坦な gradientColorSpace キーだった頃の形式を colorGradient.space へ移す。
/// @note 現行の colorGradient.space があればそちらを優先し、旧キーは捨てる。
void MigrateGradientColorSpace(toml::table& table)
{
    const auto* legacy = table.get("gradientColorSpace");
    if (legacy == nullptr) {
        return;
    }
    const std::int64_t space = legacy->value_or(std::int64_t{ 0 });
    table.erase("gradientColorSpace");

    if (auto* gradient = table["colorGradient"].as_table()) {
        if (!gradient->contains("space")) {
            gradient->insert("space", space);
        }
        return;
    }
    toml::table gradient;
    if (const auto* keys = table["colorGradient"].as_array()) {
        gradient.insert("keys", *keys);
    }
    gradient.insert("space", space);
    table.insert_or_assign("colorGradient", std::move(gradient));
}

/// @brief .mat へ移った見た目のキーを取り除く。取り除いたキー名は警告に出す。
bool DropLookKeys(toml::table& table)
{
    std::string found;
    for (const char* key : kLookKeys) {
        if (!table.erase(key)) {
            continue;
        }
        if (!found.empty()) {
            found += ", ";
        }
        found += key;
    }
    if (found.empty()) {
        return false;
    }
    FBZZ_LOG_WARN("ParticleEmitter migration: these appearance settings moved to [particle] in the .mat and their values cannot be carried over. "
                  "Set them again on the .mat at materialPath: %s",
                  found.c_str());
    return true;
}

} // namespace

int DetectParticleEmitterDocumentVersion(const toml::table& table)
{
    if (const auto version = table["version"].value<std::int64_t>()) {
        return static_cast<int>(*version);
    }
    if (table.contains("flowCoupling")) {
        return 2;
    }
    if (table.contains("localForces")) {
        return 1;
    }
    return 0;
}

bool ParticleEmitterDocumentNeedsMigration(const toml::table& table)
{
    if (DetectParticleEmitterDocumentVersion(table) < kParticleEmitterDocumentVersion) {
        return true;
    }
    if (table.contains("gradientColorSpace") || table.contains("receiveForceFields")
        || table.contains("forceFieldChannels")) {
        return true;
    }
    for (const char* key : kLookKeys) {
        if (table.contains(key)) {
            return true;
        }
    }
    return false;
}

bool MigrateParticleEmitterDocument(toml::table& table, int fromVersion)
{
    bool changed = false;

    if (fromVersion < 1) {
        MigrateFlatMotionKeys(table);
        changed = true;
    } else if (fromVersion < 2) {
        MigrateAccelerationForces(table);
        changed = true;
    }

    // 版を持たない時代から、受け取り側のキー名が force → flow へ変わった。
    changed |= RenameKey(table, "receiveForceFields", "receiveFlowFields");
    changed |= RenameKey(table, "forceFieldChannels", "flowFieldChannels");
    changed |= table.contains("gradientColorSpace");
    MigrateGradientColorSpace(table);
    changed |= DropLookKeys(table);

    if (GetInt(table, "version", -1) != kParticleEmitterDocumentVersion) {
        table.insert_or_assign("version", static_cast<std::int64_t>(kParticleEmitterDocumentVersion));
        changed = true;
    }
    return changed;
}

} // namespace fbzz::asset
