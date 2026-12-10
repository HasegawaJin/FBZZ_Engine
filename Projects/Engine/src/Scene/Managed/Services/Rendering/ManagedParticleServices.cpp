/// @file    ManagedParticleServices.cpp
/// @brief   粒子設定の組検証・typed asset 解決と既存 ParticleProxy の転送。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedParticleServices.hpp"
#include "../ManagedServiceCall.hpp"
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
/// @brief 粒子サービスの 1 回の呼び出しの入力と出力。
/// 各 selector は「引数の検査 → 処理 → 出力の有限チェック → result への移動」を Finish で同じ順に行う。
struct ParticleCall {
    ParticleCall(const ManagedServiceCall& call, ParticleEmitter& row, ManagedServiceResult& out)
        : integer(call.integer), values(call.values), text(call.text), settings(row.settings),
          proxy(ScriptProxyFor<ScriptParticleProxy>(call.view)), result(out)
    {
    }
    int64_t integer;                   ///< パケットの整数引数。
    std::span<const float> values;     ///< パケットの数値引数 (すべて有限)。
    std::span<const std::string> text; ///< パケットの文字列引数。
    decltype(ParticleEmitter::settings)& settings; ///< 対象の粒子設定。
    ScriptParticleProxy proxy;         ///< 設定を書き換える Proxy。
    ManagedServiceResult output;       ///< 処理中の出力。成功したときだけ result へ移す。
    ManagedServiceResult& result;      ///< 呼び出し元へ返す出力。

    /// @brief 数値・文字列の個数と、整数引数の有無 (無ければ 0) を検査する。
    bool Args(size_t floats, size_t strings = 0, bool hasInteger = false) const
    {
        return values.size() == floats && text.size() == strings && (hasInteger || integer == 0);
    }
    bool FitsInt() const { return integer >= INT32_MIN && integer <= INT32_MAX; }
    math::Vector3 V3() const { return math::Vector3{values[0], values[1], values[2]}; }
    /// @brief Vector3 を output.values へ詰める。
    void SetVector(const math::Vector3& value) { output.values = {value.x, value.y, value.z}; }
    /// @brief 出力の値が有限か確かめて result へ移す。有限でなければ INVALID_ARGUMENT。
    ManagedBridgeStatus Complete()
    {
        if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        result = std::move(output);
        return ManagedBridgeStatus::OK;
    }
    /// @brief 列挙値を output.integer へ入れ、0 以上 maximum 以下でなければ INVALID_ARGUMENT。
    ManagedBridgeStatus Enumerated(int64_t value, int maximum)
    {
        output.integer = value;
        return Enum(value, maximum) ? Complete() : ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    /// @brief 引数の検証が通れば body を実行して Complete する。検証に落ちれば INVALID_ARGUMENT。
    template<typename Body>
    ManagedBridgeStatus Finish(bool valid, Body&& body)
    {
        if (!valid) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        body();
        return Complete();
    }
};

/// @brief 読み取り (発生位置・初速・重力・色・サイズ・最大数・再生)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus ReadParticleBasics(ParticleCall& c, ParticleSelector selector)
{
    const auto& s = c.settings;
    switch (selector) {
    case ParticleSelector::GET_EMIT_POSITION:
        c.SetVector(s.emitPosition);
        return c.Complete();
    case ParticleSelector::GET_EMIT_VELOCITY:
        c.SetVector(s.emitVelocity);
        return c.Complete();
    case ParticleSelector::GET_VELOCITY_SPREAD:
        c.output.values = {s.velocitySpread};
        return c.Complete();
    case ParticleSelector::GET_GRAVITY:
        c.SetVector(s.GravityAcceleration());
        return c.Complete();
    case ParticleSelector::GET_COLORS:
        c.output.values = {s.colorStart.x, s.colorStart.y, s.colorStart.z, s.colorStart.w,
            s.colorEnd.x, s.colorEnd.y, s.colorEnd.z, s.colorEnd.w};
        return c.Complete();
    case ParticleSelector::GET_SIZE:
        c.output.values = {s.sizeStart, s.sizeEnd};
        return c.Complete();
    case ParticleSelector::GET_MAX_PARTICLES:
        c.output.integer = c.proxy.GetMaxParticles();
        return c.output.integer < 1 ? ManagedBridgeStatus::INVALID_ARGUMENT : c.Complete();
    case ParticleSelector::GET_PLAYBACK:
        c.output.integer = (s.loop ? 1 : 0) | (s.clearOnStop ? 2 : 0);
        c.output.values = {s.duration};
        return c.Complete();
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief 読み取り (発生形状と、ソート・シミュレーション・描画の設定)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus ReadParticleShape(ParticleCall& c, ParticleSelector selector)
{
    const auto& s = c.settings;
    switch (selector) {
    case ParticleSelector::GET_SHAPE:
        return c.Enumerated(static_cast<int>(s.shape), 4);
    case ParticleSelector::GET_SPHERE_RADIUS:
        c.output.values = {s.sphereRadius};
        return c.Complete();
    case ParticleSelector::GET_CONE_SHAPE:
        c.output.values = {s.coneRadius, s.coneAngleDegrees};
        return c.Complete();
    case ParticleSelector::GET_BOX_EXTENTS:
        c.SetVector(s.boxExtents);
        return c.Complete();
    case ParticleSelector::GET_MESH_SHAPE: {
        const auto status = Reference(s.meshShapePath, c.output.text);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
        c.output.integer = s.meshShapeIndex;
        c.output.values = {s.meshShapeScale, s.meshShapeNormalVelocity, s.meshShapeFollowSkinnedAnimation ? 1.0f : 0.0f};
        return c.Complete();
    }
    case ParticleSelector::GET_MESH_SHAPE_NORMAL_VELOCITY:
        c.output.values = {s.meshShapeNormalVelocity};
        return c.Complete();
    case ParticleSelector::GET_SORT_MODE:
        return c.Enumerated(static_cast<int>(s.sortMode), 1);
    case ParticleSelector::GET_SIMULATION_MODE:
        return c.Enumerated(static_cast<int>(c.proxy.GetSimulationMode()), 1);
    case ParticleSelector::GET_SIMULATION_SPACE:
        return c.Enumerated(static_cast<int>(s.simulationSpace), 1);
    case ParticleSelector::GET_RENDER_SETTINGS:
        c.output.values = {s.stretchedVelocityScale};
        return c.Enumerated(static_cast<int>(s.renderMode), 3);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief 読み取り (衝突・Prewarm・サブエミッター・乱流・フロー・GPU 縮退・マテリアル)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus ReadParticleEffects(ParticleCall& c, ParticleSelector selector)
{
    const auto& s = c.settings;
    switch (selector) {
    case ParticleSelector::GET_COLLISION_SETTINGS: {
        const auto mode = static_cast<int>(s.collisionMode);
        const auto response = static_cast<int>(s.collisionResponse);
        c.output.integer = mode | (response << 8);
        c.output.values = {s.collisionRadius, s.collisionBounciness};
        return Enum(mode, 3) && Enum(response, 2) ? c.Complete() : ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    case ParticleSelector::GET_COLLISION_COUNT:
        c.output.integer = c.proxy.GetCollisionCount();
        return c.Complete();
    case ParticleSelector::GET_RATE_OVER_DISTANCE:
        c.output.values = {s.rateOverDistance};
        return c.Complete();
    case ParticleSelector::GET_PREWARM:
        c.output.integer = s.prewarm;
        return c.Complete();
    case ParticleSelector::GET_SUB_EMITTERS:
        c.output.integer = s.subEmitterBurstCount;
        c.output.text = {s.birthSubEmitter, s.deathSubEmitter, s.collisionSubEmitter};
        return c.Complete();
    case ParticleSelector::GET_FLOW_COUPLING:
        c.output.values = {s.flowCoupling};
        return c.Complete();
    case ParticleSelector::GET_ANGULAR_VELOCITY:
        c.output.values = {s.angularVelocityMin, s.angularVelocityMax};
        return c.Complete();
    case ParticleSelector::GET_NOISE: {
        const auto* noise = s.FindLocalForce(FlowFieldType::Curl);
        c.output.values = noise ? std::vector<float>{noise->strength, noise->noiseFrequency, noise->noiseSpeed} : std::vector<float>{0, 0.5f, 1};
        return c.Complete();
    }
    case ParticleSelector::GET_RECEIVE_FLOW_FIELDS:
        c.output.integer = s.receiveFlowFields;
        return c.Complete();
    case ParticleSelector::GET_FLOW_FIELD_CHANNELS:
        c.output.integer = c.proxy.GetFlowFieldChannels();
        return c.Complete();
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief 読み取り (GPU シミュレーションの可否とフォールバック理由、マテリアル)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus ReadParticleGpu(ParticleCall& c, ParticleSelector selector)
{
    switch (selector) {
    case ParticleSelector::GET_IS_GPU_SIMULATED:
        c.output.integer = c.proxy.IsGpuSimulated();
        return c.Complete();
    case ParticleSelector::GET_GPU_FALLBACK_REASON:
        return c.Enumerated(static_cast<int>(c.proxy.GetGpuFallbackReason()), 12);
    case ParticleSelector::GET_GPU_FALLBACK_FIELD:
        c.output.text = {c.proxy.GetGpuFallbackField()};
        return c.Complete();
    case ParticleSelector::GET_GPU_FALLBACK_DESCRIPTION:
        c.output.text = {c.proxy.GetGpuFallbackDescription()};
        return c.Complete();
    case ParticleSelector::GET_MATERIAL: {
        const auto status = Reference(c.settings.materialPath, c.output.text);
        return status == ManagedBridgeStatus::OK ? c.Complete() : status;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief 読み取り。引数が無いことを確かめてから、4 つの読み取り群へ順に振る。
ManagedBridgeStatus ReadParticle(ParticleCall& c, ParticleSelector selector)
{
    if (!c.Args(0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ManagedBridgeStatus status = ReadParticleBasics(c, selector);
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = ReadParticleShape(c, selector);
    }
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = ReadParticleEffects(c, selector);
    }
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = ReadParticleGpu(c, selector);
    }
    return status;
}

/// @brief 書き込み (発生位置・初速・重力・拡散・色・サイズ・角速度・最大数・再生)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteParticleBasics(ParticleCall& c, ParticleSelector selector)
{
    auto& p = c.proxy;
    const auto& v = c.values;
    switch (selector) {
    case ParticleSelector::SET_EMIT_POSITION:
        return c.Finish(c.Args(3), [&] { p.SetEmitPosition(c.V3()); });
    case ParticleSelector::SET_EMIT_VELOCITY:
        return c.Finish(c.Args(3), [&] { p.SetEmitVelocity(c.V3()); });
    case ParticleSelector::SET_GRAVITY:
        return c.Finish(c.Args(3), [&] { p.SetGravity(c.V3()); });
    case ParticleSelector::SET_VELOCITY_SPREAD:
        return c.Finish(c.Args(1), [&] { p.SetVelocitySpread(v[0]); });
    case ParticleSelector::SET_COLOR:
        return c.Finish(c.Args(8), [&] { p.SetColor({v[0], v[1], v[2], v[3]}, {v[4], v[5], v[6], v[7]}); });
    case ParticleSelector::SET_SIZE:
        return c.Finish(c.Args(2), [&] { p.SetSize(v[0], v[1]); });
    case ParticleSelector::SET_ANGULAR_VELOCITY:
        return c.Finish(c.Args(2), [&] { p.SetAngularVelocity(v[0], v[1]); });
    case ParticleSelector::SET_MAX_PARTICLES:
        return c.Finish(c.Args(0, 0, true) && c.FitsInt(), [&] { p.SetMaxParticles(static_cast<int>(c.integer)); });
    case ParticleSelector::SET_PLAYBACK:
        return c.Finish(c.Args(1, 0, true) && Enum(c.integer, 3), [&] { p.SetPlayback((c.integer & 1) != 0, v[0], (c.integer & 2) != 0); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief SET_MESH_SHAPE の検査と反映。integer は選ぶ mesh の番号 (負なら全て)。values は scale・法線速度・skinned animation 追従の 0/1。
ManagedBridgeStatus WriteParticleMeshShape(ParticleCall& c)
{
    if (!c.Args(3, 1, true) || !c.FitsInt() || (c.values[2] != 0 && c.values[2] != 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    std::string path;
    c.output.integer = AssetPath(c.text[0], SceneAssetKind::Model, path);
    if (c.output.integer && !path.empty()) {
        const auto* model = asset::AssetManager::LoadAndGet<asset::Model>(path);
        if (!model || (c.integer >= 0 && (static_cast<uint64_t>(c.integer) >= model->meshes.size() || !model->meshes[static_cast<size_t>(c.integer)]))) {
            c.output.integer = 0;
        }
    }
    if (c.output.integer) {
        c.proxy.SetMeshShape(path, static_cast<int>(c.integer), c.values[0], c.values[2] != 0, c.values[1]);
    }
    return c.Complete();
}

/// @brief 書き込み (発生形状・ソート・シミュレーション・流れ連動)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteParticleShape(ParticleCall& c, ParticleSelector selector)
{
    auto& p = c.proxy;
    const auto& v = c.values;
    switch (selector) {
    case ParticleSelector::SET_SHAPE:
        return c.Finish(c.Args(0, 0, true) && Enum(c.integer, 4), [&] { p.SetShape(static_cast<ParticleEmitterShape>(c.integer)); });
    case ParticleSelector::SET_SORT_MODE:
        return c.Finish(c.Args(0, 0, true) && Enum(c.integer, 1), [&] { p.SetSortMode(static_cast<ParticleSortMode>(c.integer)); });
    case ParticleSelector::SET_SIMULATION_MODE:
        return c.Finish(c.Args(0, 0, true) && Enum(c.integer, 1), [&] { p.SetSimulationMode(static_cast<ParticleSimulationMode>(c.integer)); });
    case ParticleSelector::SET_SIMULATION_SPACE:
        return c.Finish(c.Args(0, 0, true) && Enum(c.integer, 1), [&] { p.SetSimulationSpace(static_cast<ParticleSimulationSpace>(c.integer)); });
    case ParticleSelector::SET_SPHERE_SHAPE:
        return c.Finish(c.Args(1), [&] { p.SetSphereShape(v[0]); });
    case ParticleSelector::SET_CONE_SHAPE:
        return c.Finish(c.Args(2), [&] { p.SetConeShape(v[0], v[1]); });
    case ParticleSelector::SET_BOX_SHAPE:
        return c.Finish(c.Args(3), [&] { p.SetBoxShape(c.V3()); });
    case ParticleSelector::SET_MESH_SHAPE:
        return WriteParticleMeshShape(c);
    case ParticleSelector::SET_MESH_SHAPE_NORMAL_VELOCITY:
        return c.Finish(c.Args(1), [&] { p.SetMeshShapeNormalVelocity(v[0]); });
    case ParticleSelector::SET_FLOW_COUPLING:
        return c.Finish(c.Args(1), [&] { p.SetVelocityDamping(v[0]); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief 書き込み (描画・衝突・Prewarm・サブエミッター・乱流・フロー・マテリアル)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteParticleEffects(ParticleCall& c, ParticleSelector selector)
{
    auto& p = c.proxy;
    const auto& v = c.values;
    switch (selector) {
    case ParticleSelector::SET_RATE_OVER_DISTANCE:
        return c.Finish(c.Args(1), [&] { p.SetRateOverDistance(v[0]); });
    case ParticleSelector::SET_RENDER_MODE:
        return c.Finish(c.Args(1, 0, true) && Enum(c.integer, 3), [&] { p.SetRenderMode(static_cast<ParticleRenderMode>(c.integer), v[0]); });
    case ParticleSelector::SET_COLLISION:
        // integer の下位 2 ビットが衝突の種類、8 ビット目以降が応答の種類。
        return c.Finish(c.Args(2, 0, true) && c.integer >= 0 && c.integer <= 0x203 && !(c.integer & 0xFC) && Enum(c.integer >> 8, 2), [&] {
            p.SetCollision(static_cast<ParticleCollisionMode>(c.integer & 3), static_cast<ParticleCollisionResponse>(c.integer >> 8), v[0], v[1]);
        });
    case ParticleSelector::SET_PREWARM:
        return c.Finish(c.Args(0, 0, true) && Enum(c.integer, 1), [&] { p.SetPrewarm(c.integer != 0); });
    case ParticleSelector::SET_RECEIVE_FLOW_FIELDS:
        return c.Finish(c.Args(0, 0, true) && Enum(c.integer, 1), [&] { p.SetReceiveFlowFields(c.integer != 0); });
    case ParticleSelector::SET_SUB_EMITTERS: {
        const auto hasNul = [](const auto& name) { return name.find('\0') != std::string::npos; };
        return c.Finish(c.Args(0, 3, true) && c.FitsInt() && std::none_of(c.text.begin(), c.text.end(), hasNul),
            [&] { p.SetSubEmitters(c.text[0], c.text[1], c.text[2], static_cast<int>(c.integer)); });
    }
    case ParticleSelector::SET_NOISE:
        return c.Finish(c.Args(3), [&] { p.SetNoise(v[0], v[1], v[2]); });
    case ParticleSelector::SET_FLOW_FIELD_CHANNELS:
        return c.Finish(c.Args(0, 0, true) && c.integer >= 0 && c.integer <= UINT32_MAX,
            [&] { p.SetFlowFieldChannels(static_cast<uint32_t>(c.integer)); });
    case ParticleSelector::TRY_SET_MATERIAL:
        return c.Finish(c.Args(0, 1), [&] {
            std::string path;
            c.output.integer = AssetPath(c.text[0], SceneAssetKind::Material, path);
            if (c.output.integer) {
                c.settings.materialPath = std::move(path);
            }
        });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief 書き込み。3 つの書き込み群へ順に振り、どれも担当しなければ UNSUPPORTED。
ManagedBridgeStatus WriteParticle(ParticleCall& c, ParticleSelector selector)
{
    ManagedBridgeStatus status = WriteParticleBasics(c, selector);
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = WriteParticleShape(c, selector);
    }
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = WriteParticleEffects(c, selector);
    }
    return status;
}
} // namespace

/// 各 selector は契約 (ManagedServiceSelectors.inl) の ParticleSelector の名前で扱う。
/// 読み取りか・Play 中だけかの判定は属性表から先頭で 1 回行い、各 selector は引数の検証と実行だけを行う。
/// 固定更新かどうか (call.fixedUpdate) は見ず、固定更新の外として扱う。
ManagedBridgeStatus RunParticleServices(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    // 要求の種別と入力値を検査し、対象に ParticleEmitter が付いていることを確かめる。
    const ManagedBridgeRequest& request = call.request;
    if (request.op != ManagedBridgeOp::SERVICE_PARTICLE) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (request.flags > 1 || !std::all_of(call.values.begin(), call.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* row = call.target.GetComponent<ParticleEmitter>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::PARTICLE_SYSTEM))) {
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
    ParticleCall particleCall(call, *row, result);
    const auto selector = static_cast<ParticleSelector>(request.index);
    return read ? ReadParticle(particleCall, selector) : WriteParticle(particleCall, selector);
}
} // namespace fbzz::scene::managed_detail
