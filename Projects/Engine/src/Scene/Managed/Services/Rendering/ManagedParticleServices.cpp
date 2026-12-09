/// @file    ManagedParticleServices.cpp
/// @brief   粒子設定の組検証・typed asset 解決と既存 ParticleProxy の転送。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedParticleServices.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Effects/ScriptParticleProxy.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Serialization/SceneAssetReferences.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::scene::managed_detail {
namespace {

/// @brief GUID 参照を解決し、種類が合い、実際に読み込める asset の path を返す。
/// @param[in] reference "guid:" で始まる参照。空文字なら path を空にして成功とする。
/// @param[in] kind 期待する asset の種類。
/// @param[out] path 解決した asset の path。失敗時の値は不定。
/// @return 解決できて種類が合えば true。
bool AssetPath(const std::string& reference, SceneAssetKind kind, std::string& path)
{
    if (reference.empty()) {
        path.clear();
        return true;
    }
    if (!reference.starts_with("guid:") || reference.find('\0') != std::string::npos) {
        return false;
    }
    path = asset::AssetDatabase::PathFromGuid(reference.substr(5));
    const auto classified = ClassifySceneAssetReference(path);
    if (path.empty() || !classified || classified->kind != kind) {
        return false;
    }
    if (kind == SceneAssetKind::Material) {
        return asset::AssetManager::LoadAndGet<asset::MaterialAsset>(path) != nullptr;
    }
    return asset::AssetManager::LoadAndGet<asset::Model>(path) != nullptr;
}

/// @brief asset の path を GUID 参照の文字列へ直す。path が空なら空文字を返す。
/// @param[in] path asset の path。
/// @param[out] text 応答の文字列列。成功時は 1 要素になる。
/// @return 登録済みの GUID があれば OK、無ければ NOT_FOUND。
ManagedBridgeStatus Reference(const std::string& path, std::vector<std::string>& text)
{
    if (path.empty()) {
        text = {""};
        return ManagedBridgeStatus::OK;
    }
    const auto resolved = asset::AssetManager::ResolveAssetPath(path);
    const auto guid = asset::AssetDatabase::TryGetGuidFromPath(resolved);
    if (guid.empty()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    text = {"guid:" + guid};
    return ManagedBridgeStatus::OK;
}

/// @brief 列挙値が 0 以上 maximum 以下かを返す。
bool Enum(int64_t value, int maximum)
{
    return value >= 0 && value <= maximum;
}
} // namespace

/// 各 selector は契約 (ManagedServiceSelectors.inl) の ParticleSelector の名前で扱う。
/// 読み取りか・Play 中だけかの判定は属性表から先頭で 1 回行い、各 case は引数の検証と実行だけを行う。
ManagedBridgeStatus RunParticleServices(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result)
{
    // 要求の種別と入力値を検査し、対象に ParticleEmitter が付いていることを確かめる。
    if (request.op != ManagedBridgeOp::SERVICE_PARTICLE) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (request.flags > 1 || !std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* row = target.GetComponent<ParticleEmitter>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::PARTICLE_SYSTEM))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const bool read = request.flags == 1;

    // 読み取りか・実行条件 (Play 中だけか) は、契約の属性表から 1 か所で引く。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info) {
        return read ? ManagedBridgeStatus::INVALID_ARGUMENT : ManagedBridgeStatus::UNSUPPORTED;
    }
    if (read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // selector の引数検査と、設定値を読み書きする補助を用意する。
    const auto selector = static_cast<ParticleSelector>(request.index);
    const auto args = [&](size_t floats, size_t strings = 0, bool hasInteger = false) {
        return values.size() == floats && text.size() == strings && (hasInteger || integer == 0);
    };
    const auto vector = [&]() { return math::Vector3{values[0], values[1], values[2]}; };
    auto& settings = row->settings;
    auto proxy = ScriptProxyFor<ScriptParticleProxy>(view);
    ManagedServiceResult output;
    // 読み取りは、設定値を出力へ詰める。
    if (read) {
        if (!args(0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto v3 = [&](const math::Vector3& value) { output.values = {value.x, value.y, value.z}; };
        switch (selector) {
        // 発生位置・初速・重力・色・サイズ。
        case ParticleSelector::GET_EMIT_POSITION:
            v3(settings.emitPosition);
            break;
        case ParticleSelector::GET_EMIT_VELOCITY:
            v3(settings.emitVelocity);
            break;
        case ParticleSelector::GET_VELOCITY_SPREAD:
            output.values = {settings.velocitySpread};
            break;
        case ParticleSelector::GET_GRAVITY:
            v3(settings.GravityAcceleration());
            break;
        case ParticleSelector::GET_COLORS:
            output.values = {settings.colorStart.x, settings.colorStart.y, settings.colorStart.z, settings.colorStart.w,
                settings.colorEnd.x, settings.colorEnd.y, settings.colorEnd.z, settings.colorEnd.w};
            break;
        case ParticleSelector::GET_SIZE:
            output.values = {settings.sizeStart, settings.sizeEnd};
            break;
        case ParticleSelector::GET_MAX_PARTICLES:
            output.integer = proxy.GetMaxParticles();
            if (output.integer < 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case ParticleSelector::GET_PLAYBACK:
            output.integer = (settings.loop ? 1 : 0) | (settings.clearOnStop ? 2 : 0);
            output.values = {settings.duration};
            break;
        case ParticleSelector::GET_SHAPE:
            output.integer = static_cast<int>(settings.shape);
            if (!Enum(output.integer, 4)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        // 発生形状の読み取り。
        case ParticleSelector::GET_SPHERE_RADIUS:
            output.values = {settings.sphereRadius};
            break;
        case ParticleSelector::GET_CONE_SHAPE:
            output.values = {settings.coneRadius, settings.coneAngleDegrees};
            break;
        case ParticleSelector::GET_BOX_EXTENTS:
            v3(settings.boxExtents);
            break;
        case ParticleSelector::GET_MESH_SHAPE: {
            const auto status = Reference(settings.meshShapePath, output.text);
            if (status != ManagedBridgeStatus::OK) {
                return status;
            }
            output.integer = settings.meshShapeIndex;
            output.values = {settings.meshShapeScale, settings.meshShapeNormalVelocity, settings.meshShapeFollowSkinnedAnimation ? 1.0f : 0.0f};
            break;
        }
        case ParticleSelector::GET_MESH_SHAPE_NORMAL_VELOCITY:
            output.values = {settings.meshShapeNormalVelocity};
            break;
        // ソート・シミュレーション・描画の設定の読み取り。
        case ParticleSelector::GET_SORT_MODE:
            output.integer = static_cast<int>(settings.sortMode);
            if (!Enum(output.integer, 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case ParticleSelector::GET_SIMULATION_MODE:
            output.integer = static_cast<int>(proxy.GetSimulationMode());
            if (!Enum(output.integer, 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case ParticleSelector::GET_SIMULATION_SPACE:
            output.integer = static_cast<int>(settings.simulationSpace);
            if (!Enum(output.integer, 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case ParticleSelector::GET_RENDER_SETTINGS:
            output.integer = static_cast<int>(settings.renderMode);
            if (!Enum(output.integer, 3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.values = {settings.stretchedVelocityScale};
            break;
        // 衝突・Prewarm・サブエミッター・乱流・フローの読み取り。
        case ParticleSelector::GET_COLLISION_SETTINGS: {
            const auto mode = static_cast<int>(settings.collisionMode);
            const auto response = static_cast<int>(settings.collisionResponse);
            if (!Enum(mode, 3) || !Enum(response, 2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = mode | (response << 8);
            output.values = {settings.collisionRadius, settings.collisionBounciness};
            break;
        }
        case ParticleSelector::GET_COLLISION_COUNT:
            output.integer = proxy.GetCollisionCount();
            break;
        case ParticleSelector::GET_RATE_OVER_DISTANCE:
            output.values = {settings.rateOverDistance};
            break;
        case ParticleSelector::GET_PREWARM:
            output.integer = settings.prewarm;
            break;
        case ParticleSelector::GET_SUB_EMITTERS:
            output.integer = settings.subEmitterBurstCount;
            output.text = {settings.birthSubEmitter, settings.deathSubEmitter, settings.collisionSubEmitter};
            break;
        case ParticleSelector::GET_FLOW_COUPLING:
            output.values = {settings.flowCoupling};
            break;
        case ParticleSelector::GET_ANGULAR_VELOCITY:
            output.values = {settings.angularVelocityMin, settings.angularVelocityMax};
            break;
        case ParticleSelector::GET_NOISE: {
            const auto* noise = settings.FindLocalForce(FlowFieldType::Curl);
            output.values = noise ? std::vector<float>{noise->strength, noise->noiseFrequency, noise->noiseSpeed} : std::vector<float>{0, 0.5f, 1};
            break;
        }
        case ParticleSelector::GET_RECEIVE_FLOW_FIELDS:
            output.integer = settings.receiveFlowFields;
            break;
        case ParticleSelector::GET_FLOW_FIELD_CHANNELS:
            output.integer = proxy.GetFlowFieldChannels();
            break;
        // GPU シミュレーションの可否とフォールバック理由の読み取り。
        case ParticleSelector::GET_IS_GPU_SIMULATED:
            output.integer = proxy.IsGpuSimulated();
            break;
        case ParticleSelector::GET_GPU_FALLBACK_REASON:
            output.integer = static_cast<int>(proxy.GetGpuFallbackReason());
            if (!Enum(output.integer, 12)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case ParticleSelector::GET_GPU_FALLBACK_FIELD:
            output.text = {proxy.GetGpuFallbackField()};
            break;
        case ParticleSelector::GET_GPU_FALLBACK_DESCRIPTION:
            output.text = {proxy.GetGpuFallbackDescription()};
            break;
        // マテリアルの読み取り。
        case ParticleSelector::GET_MATERIAL: {
            const auto status = Reference(settings.materialPath, output.text);
            if (status != ManagedBridgeStatus::OK) {
                return status;
            }
            break;
        }
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
    } else {
        // 書き込みは、引数を検査してから Proxy 経由で設定へ反映する。
        switch (selector) {
        // 発生位置・初速・重力・拡散・形状・流れ連動の書き込み。
        case ParticleSelector::SET_EMIT_POSITION:
        case ParticleSelector::SET_EMIT_VELOCITY:
        case ParticleSelector::SET_GRAVITY:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == ParticleSelector::SET_EMIT_POSITION) {
                proxy.SetEmitPosition(vector());
            } else if (selector == ParticleSelector::SET_EMIT_VELOCITY) {
                proxy.SetEmitVelocity(vector());
            } else {
                proxy.SetGravity(vector());
            }
            break;
        case ParticleSelector::SET_VELOCITY_SPREAD:
        case ParticleSelector::SET_SPHERE_SHAPE:
        case ParticleSelector::SET_MESH_SHAPE_NORMAL_VELOCITY:
        case ParticleSelector::SET_RATE_OVER_DISTANCE:
        case ParticleSelector::SET_FLOW_COUPLING:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == ParticleSelector::SET_VELOCITY_SPREAD) {
                proxy.SetVelocitySpread(values[0]);
            } else if (selector == ParticleSelector::SET_SPHERE_SHAPE) {
                proxy.SetSphereShape(values[0]);
            } else if (selector == ParticleSelector::SET_MESH_SHAPE_NORMAL_VELOCITY) {
                proxy.SetMeshShapeNormalVelocity(values[0]);
            } else if (selector == ParticleSelector::SET_RATE_OVER_DISTANCE) {
                proxy.SetRateOverDistance(values[0]);
            } else {
                proxy.SetVelocityDamping(values[0]);
            }
            break;
        // 色・サイズ・形状・角速度の書き込み。
        case ParticleSelector::SET_COLOR:
            if (!args(8)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetColor({values[0], values[1], values[2], values[3]}, {values[4], values[5], values[6], values[7]});
            break;
        case ParticleSelector::SET_SIZE:
        case ParticleSelector::SET_CONE_SHAPE:
        case ParticleSelector::SET_ANGULAR_VELOCITY:
            if (!args(2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == ParticleSelector::SET_SIZE) {
                proxy.SetSize(values[0], values[1]);
            } else if (selector == ParticleSelector::SET_CONE_SHAPE) {
                proxy.SetConeShape(values[0], values[1]);
            } else {
                proxy.SetAngularVelocity(values[0], values[1]);
            }
            break;
        // 最大粒子数・再生・ソート・シミュレーションの書き込み。
        case ParticleSelector::SET_MAX_PARTICLES:
            if (!args(0, 0, true) || integer < INT32_MIN || integer > INT32_MAX) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetMaxParticles(static_cast<int>(integer));
            break;
        case ParticleSelector::SET_PLAYBACK:
            if (!args(1, 0, true) || !Enum(integer, 3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetPlayback((integer & 1) != 0, values[0], (integer & 2) != 0);
            break;
        case ParticleSelector::SET_SHAPE:
        case ParticleSelector::SET_SORT_MODE:
        case ParticleSelector::SET_SIMULATION_MODE:
        case ParticleSelector::SET_SIMULATION_SPACE:
            if (!args(0, 0, true) || !Enum(integer, selector == ParticleSelector::SET_SHAPE ? 4 : 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == ParticleSelector::SET_SHAPE) {
                proxy.SetShape(static_cast<ParticleEmitterShape>(integer));
            } else if (selector == ParticleSelector::SET_SORT_MODE) {
                proxy.SetSortMode(static_cast<ParticleSortMode>(integer));
            } else if (selector == ParticleSelector::SET_SIMULATION_MODE) {
                proxy.SetSimulationMode(static_cast<ParticleSimulationMode>(integer));
            } else {
                proxy.SetSimulationSpace(static_cast<ParticleSimulationSpace>(integer));
            }
            break;
        // Box とメッシュの発生形状の書き込み。
        case ParticleSelector::SET_BOX_SHAPE:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetBoxShape(vector());
            break;
        case ParticleSelector::SET_MESH_SHAPE: {
            // integer は選ぶ mesh の番号 (負なら全て)。values は scale・法線速度・skinned animation 追従の 0/1。
            if (!args(3, 1, true) || integer < INT32_MIN || integer > INT32_MAX || (values[2] != 0 && values[2] != 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            std::string path;
            output.integer = AssetPath(text[0], SceneAssetKind::Model, path);
            if (output.integer && !path.empty()) {
                const auto* model = asset::AssetManager::LoadAndGet<asset::Model>(path);
                if (!model || (integer >= 0 && (static_cast<uint64_t>(integer) >= model->meshes.size() || !model->meshes[static_cast<size_t>(integer)]))) {
                    output.integer = 0;
                }
            }
            if (output.integer) {
                proxy.SetMeshShape(path, static_cast<int>(integer), values[0], values[2] != 0, values[1]);
            }
            break;
        }
        // 描画・衝突・Prewarm・サブエミッター・乱流・フローの書き込み。
        case ParticleSelector::SET_RENDER_MODE:
            if (!args(1, 0, true) || !Enum(integer, 3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetRenderMode(static_cast<ParticleRenderMode>(integer), values[0]);
            break;
        case ParticleSelector::SET_COLLISION: {
            // integer の下位 2 ビットが衝突の種類、8 ビット目以降が応答の種類。
            if (!args(2, 0, true) || integer < 0 || integer > 0x203 || (integer & 0xFC) || !Enum(integer >> 8, 2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetCollision(static_cast<ParticleCollisionMode>(integer & 3), static_cast<ParticleCollisionResponse>(integer >> 8), values[0], values[1]);
            break;
        }
        case ParticleSelector::SET_PREWARM:
        case ParticleSelector::SET_RECEIVE_FLOW_FIELDS:
            if (!args(0, 0, true) || !Enum(integer, 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == ParticleSelector::SET_PREWARM) {
                proxy.SetPrewarm(integer != 0);
            } else {
                proxy.SetReceiveFlowFields(integer != 0);
            }
            break;
        case ParticleSelector::SET_SUB_EMITTERS:
            if (!args(0, 3, true) || integer < INT32_MIN || integer > INT32_MAX
                || std::any_of(text.begin(), text.end(), [](const auto& name) { return name.find('\0') != std::string::npos; })) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetSubEmitters(text[0], text[1], text[2], static_cast<int>(integer));
            break;
        case ParticleSelector::SET_NOISE:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetNoise(values[0], values[1], values[2]);
            break;
        case ParticleSelector::SET_FLOW_FIELD_CHANNELS:
            if (!args(0, 0, true) || integer < 0 || integer > UINT32_MAX) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            proxy.SetFlowFieldChannels(static_cast<uint32_t>(integer));
            break;
        // マテリアルの書き込み。
        case ParticleSelector::TRY_SET_MATERIAL: {
            if (!args(0, 1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            std::string path;
            output.integer = AssetPath(text[0], SceneAssetKind::Material, path);
            if (output.integer) {
                settings.materialPath = std::move(path);
            }
            break;
        }
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
    }
    // 出力に非有限値が混ざっていないことを確かめてから結果を確定する。
    if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
