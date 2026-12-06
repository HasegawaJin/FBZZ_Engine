/// @file    SceneFlowFieldCodec.cpp
/// @brief   流れの場 Component の TOML 復元と、旧形式（ForceField / WindZone）の移行。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneFlowFieldCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Fields/FlowField.hpp>
#include <Engine/Scene/Environment/SceneEnvironment.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>

namespace fbzz::scene::scene_codec {

using util::ArrToVec3;

void ReadFlowFieldComponent(GameObject& go, const toml::table& goTbl,
                            SceneEnvironment& outEnvironment)
{
    std::vector<FlowFieldSettings> forces;

    // 型が ParticleForceField → ForceField → FlowField と変わり、そのたびキーも変わった。
    // 出荷済みシーンは旧キーで書かれているので全部を受ける。
    bool legacyUnits = false;
    const auto* fieldTbl = goTbl["FlowField"].as_table();
    if (fieldTbl == nullptr) {
        legacyUnits = true;
        fieldTbl = goTbl["ForceField"].as_table();
        if (fieldTbl == nullptr) {
            fieldTbl = goTbl["ParticleForceField"].as_table();
        }
    }
    if (fieldTbl != nullptr) {
        if (fieldTbl->contains("forces")) {
            FlowField component{};
            DeserializeReflected(*fieldTbl, component);
            forces = std::move(component.forces);
        } else {
            // 旧フラット形式。1 本ぶんとして読む。
            FlowFieldSettings single{};
            DeserializeReflected(*fieldTbl, single);
            forces.push_back(single);
        }
    }

    if (const auto* windTbl = goTbl["WindZoneComponent"].as_table()) {
        // 環境風は GameObject ではなくシーン設定になった。GameObject の並び順で
        // «どれが環境風か» が決まる状態をやめるのがこの移行の目的なので、場としては残さない。
        if ((*windTbl)["enabled"].value_or(true)) {
            outEnvironment.enabled   = true;
            outEnvironment.direction =
                util::ArrToVec3((*windTbl)["direction"].as_array(), { 0.7071f, 0.0f, 0.7071f });
            outEnvironment.speed = (float)(*windTbl)["strength"].value_or(1.0)
                                 * kLegacyAccelerationToFlowSpeed;
            outEnvironment.turbulence = (float)(*windTbl)["turbulence"].value_or(0.0)
                                      * kLegacyAccelerationToFlowSpeed;
            outEnvironment.pulseFrequency = (float)(*windTbl)["pulseFrequency"].value_or(1.0);
            FBZZ_LOG_INFO("SceneSerializer: WindZoneComponent [%s] を環境流へ移しました",
                          go.name.c_str());
        }
    }

    if (legacyUnits) {
        // 旧 strength は加速度 [m/s^2]。静止粒子で dv を等置して流速へ写す。
        // LegacyDrag は «空間の性質» ではなく結合係数だったので、場としては残さない。
        std::vector<FlowFieldSettings> converted;
        converted.reserve(forces.size());
        for (FlowFieldSettings& force : forces) {
            if (force.fieldType == FlowFieldType::LegacyDrag) {
                continue;
            }
            force.strength *= kLegacyAccelerationToFlowSpeed;
            converted.push_back(force);
        }
        forces = std::move(converted);
    }

    if (forces.empty()) {
        return;
    }
    FlowField component{};
    component.forces = std::move(forces);
    go.AddComponent<FlowField>(component);
}

void MigrateAmbientFlowFields(Scene& scene)
{
    for (auto& go : scene.GameObjects()) {
        auto* field = go.GetComponent<FlowField>();
        if (field == nullptr) {
            continue;
        }

        // 添字で覚える。remove_if は要素を動かすので、ポインタで印を付けると移動後に別物を指す。
        std::size_t uniformIndex = field->forces.size();
        std::size_t curlIndex    = field->forces.size();
        for (std::size_t index = 0; index < field->forces.size(); ++index) {
            const FlowFieldSettings& force = field->forces[index];
            if (force.radius > 0.0f) {
                continue;
            }
            if (force.fieldType == FlowFieldType::Uniform && uniformIndex == field->forces.size()) {
                uniformIndex = index;
            }
            else if (force.fieldType == FlowFieldType::Curl && curlIndex == field->forces.size())
                curlIndex = index;
        }
        if (uniformIndex == field->forces.size()) {
            continue;
        }

        const FlowFieldSettings& uniform = field->forces[uniformIndex];
        const bool hasCurl = curlIndex != field->forces.size();

        SceneEnvironment& environment = scene.Environment();
        environment.enabled        = uniform.enabled;
        environment.direction      = uniform.direction;
        environment.speed          = uniform.strength;
        environment.turbulence     = hasCurl ? field->forces[curlIndex].strength : 0.0f;
        environment.pulseFrequency = hasCurl ? field->forces[curlIndex].noiseSpeed : 1.0f;

        // 後ろから消す。前から消すと残りの添字がずれる。
        if (hasCurl && curlIndex > uniformIndex) {
            field->forces.erase(field->forces.begin() + static_cast<std::ptrdiff_t>(curlIndex));
            field->forces.erase(field->forces.begin() + static_cast<std::ptrdiff_t>(uniformIndex));
        } else if (hasCurl) {
            field->forces.erase(field->forces.begin() + static_cast<std::ptrdiff_t>(uniformIndex));
            field->forces.erase(field->forces.begin() + static_cast<std::ptrdiff_t>(curlIndex));
        } else {
            field->forces.erase(field->forces.begin() + static_cast<std::ptrdiff_t>(uniformIndex));
        }
        if (field->forces.empty()) {
            go.RemoveComponent<FlowField>();
        }

        FBZZ_LOG_INFO("SceneSerializer: [%s] の半径なしの流れを環境流へ移しました "
                      "(速度 %.2f m/s / 乱れ %.2f)",
                      go.name.c_str(), environment.speed, environment.turbulence);
        return;
    }
}

} // namespace fbzz::scene::scene_codec
