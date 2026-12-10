/// @file    ManagedRuntimeServices.cpp
/// @brief   値検証・実 Component 操作・所有要求 cleanup と deferred 終了/Scene intent。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#include "ManagedRuntimeServices.hpp"
#include "ManagedServiceSelectors.hpp"
#include "ManagedServiceCall.hpp"
#include "ManagedServicesBridge.hpp"
#include <Engine/Util/Text/NumberParsing.hpp>
#include "../Objects/ManagedObjectControls.hpp"
#include <Engine/Application.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/SceneManager.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Scripting/ScriptRuntime.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace fbzz::scene::managed_detail {
namespace {
bool Flag(int64_t value)
{
    return value == 0 || value == 1;
}
bool Nonnegative(float value)
{
    return std::isfinite(value) && value >= 0;
}
bool Policy(std::span<const float> values)
{
    return values.size() == 2 && std::isfinite(values[0]) && values[0] >= 0 && values[0] <= 2
        && std::trunc(values[0]) == values[0] && (values[1] == 0 || values[1] == 1);
}

/// @brief 所有者つきの Cursor 要求 1 件。
struct CursorRecord {
    uint64_t generation;          ///< 要求を登録した世代。
    uint64_t owner;               ///< 要求を所有する Script の ID。
    uint64_t scene;               ///< 要求を登録したシーンの世代。
    EntityID entity;              ///< 要求を登録したオブジェクト。
    core::CursorRequestId request; ///< Cursor 側の要求の ID。
};
/// @brief C# へ渡すトークンと Cursor 要求の対応表。
struct CursorStore {
    int64_t nextCursor = 1;                              ///< 次に発行するトークン。
    std::unordered_map<int64_t, CursorRecord> cursors;   ///< トークンから要求への表。
};

} // namespace

struct ManagedRuntimeServices::Impl : CursorStore {
};
ManagedRuntimeServices::ManagedRuntimeServices() : m_impl(std::make_unique<Impl>()) {}
ManagedRuntimeServices::~ManagedRuntimeServices()
{
    for (const auto& [token, record] : m_impl->cursors) {
        core::Cursor::Release(record.request);
    }
}
void ManagedRuntimeServices::CancelOwner(uint64_t owner)
{
    for (auto it = m_impl->cursors.begin(); it != m_impl->cursors.end();) {
        if (it->second.owner != owner) {
            ++it;
            continue;
        }
        core::Cursor::Release(it->second.request);
        it = m_impl->cursors.erase(it);
    }
}
void ManagedRuntimeServices::RetireGeneration(uint64_t generation)
{
    for (auto it = m_impl->cursors.begin(); it != m_impl->cursors.end();) {
        if (it->second.generation != generation) {
            ++it;
            continue;
        }
        core::Cursor::Release(it->second.request);
        it = m_impl->cursors.erase(it);
    }
}
namespace {
/// @brief 1 回の呼び出しの入力。すべて呼び出しの間だけ有効な非所有の参照。
struct RuntimeCall {
    Scene& scene;                       ///< 呼び出しの対象のシーン。
    Script& caller;                     ///< 呼び出した Script。
    GameObject& target;                 ///< 対象のオブジェクト。
    const ManagedBridgeRequest& request; ///< op・selector 番号・フラグ・所有者を持つ要求。
    int64_t integer;                    ///< パケットの整数引数。
    std::span<const float> p;           ///< パケットの数値引数。
    std::span<const std::string> t;     ///< パケットの文字列引数。
    bool read;                          ///< 読み取りの要求なら true。
};
/// @brief 宣言された selector で、読み取りか書き込みかが属性表と一致するときだけ、その情報を返す。
const ManagedSelectorInfo* DeclaredSelector(const RuntimeCall& c)
{
    const ManagedSelectorInfo* info = FindManagedSelector(c.request.op, c.request.index);
    if (!info || c.read != (info->access == ManagedSelectorAccess::READ)) {
        return nullptr;
    }
    return info;
}
/// @brief 対象の Component を取り出して入場検査を通す。通らなければ status を返す。
template <class ComponentT>
ManagedBridgeStatus EnterComponent(const RuntimeCall& c, ManagedNativeComponentKind kind, ComponentT*& component)
{
    component = c.target.GetComponent<ComponentT>();
    const ManagedComponentEntry entry{static_cast<uint32_t>(kind), component != nullptr, !c.t.empty(), c.read, false};
    return EnterManagedComponentService(c.target, c.request, entry);
}
/// @brief Application: 終了要求・フレーム情報・実行環境の問い合わせ。
ManagedBridgeStatus RunApplication(const RuntimeCall& c, ManagedServiceResult& output)
{
    if (!c.p.empty() || !c.t.empty() || c.integer || !DeclaredSelector(c)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (static_cast<ApplicationSelector>(c.request.index)) {
    case ApplicationSelector::GET_IS_PLAYING:
        output.integer = Script::IsInPlayMode();
        break;
    case ApplicationSelector::GET_IS_RUNNING:
        output.integer = core::Application::Get().IsRunning();
        break;
    case ApplicationSelector::GET_WINDOW_WIDTH:
        output.integer = core::Application::Get().GetWindowWidth();
        break;
    case ApplicationSelector::GET_WINDOW_HEIGHT:
        output.integer = core::Application::Get().GetWindowHeight();
        break;
    case ApplicationSelector::GET_IS_EDITOR:
        output.integer = core::Application::Get().IsEditorHosted();
        break;
    case ApplicationSelector::GET_IS_DEVELOPMENT_BUILD:
        // Development も assert 有効。managed DLL のビルド構成から host の構成を推測しない。
#ifdef NDEBUG
        output.integer = 0;
#else
        output.integer = 1;
#endif
        break;
    case ApplicationSelector::QUIT:
        // 終了の要求は Play 中だけ受け付ける。Play 中でない場合は RequestQuit が false を返す (表の実行条件 PLAY と同じ)。
        if (!ScriptRuntime::RequestQuit(c.scene.GetRenderSceneGeneration())) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Scene: 地形の床か天井を、基準位置から問い合わせる。
ManagedBridgeStatus RunSceneTerrainQuery(const RuntimeCall& c, ManagedServiceResult& output)
{
    const auto& p = c.p;
    if (c.integer || p.size() != 4 || !c.t.empty() || p[3] < 0 || !std::all_of(p.begin(), p.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    math::Vector3 position, normal;
    const math::Vector3 reference{p[0], p[1], p[2]};
    const bool floor = static_cast<SceneSelector>(c.request.index) == SceneSelector::TRY_GET_TERRAIN_FLOOR_AT;
    auto proxy = ScriptProxyFor<ScriptSceneProxy>(c.caller);
    output.integer = floor ? proxy.TryGetTerrainFloorAt(reference, p[3], position, normal)
                           : proxy.TryGetTerrainCeilingAt(reference, p[3], position, normal);
    if (output.integer) {
        output.values = {position.x, position.y, position.z, normal.x, normal.y, normal.z};
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Scene: 有効なシーンの名前の読み取りと、登録済みシーンの読み込み。
ManagedBridgeStatus RunSceneManagement(const RuntimeCall& c, const ManagedSelectorInfo& info, ManagedServiceResult& output)
{
    if (!c.p.empty() || c.integer || c.t.size() != (c.read ? 0U : 1U)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    SceneManager* manager = ScriptRuntime::GetCurrent().sceneManager;
    if (!manager || manager->GetActive() != &c.scene) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (c.read) {
        output.text.push_back(manager->ActiveSceneName());
        return ManagedBridgeStatus::OK;
    }
    // TRY_LOAD_REGISTERED の実行条件 (Play 中だけ) は属性表から引く。
    if (!IsManagedSelectorScopeAllowed(info.scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (c.t[0].empty() || c.t[0].find('\0') != std::string::npos) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    output.integer = manager->LoadScene(c.t[0]);
    return ManagedBridgeStatus::OK;
}
/// @brief Scene: シーンの読み込みと遷移、現在のシーン情報、地形の問い合わせ。宣言された selector だけを受け付ける。
ManagedBridgeStatus RunScene(const RuntimeCall& c, ManagedServiceResult& output)
{
    const ManagedSelectorInfo* info = DeclaredSelector(c);
    if (!info) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto selector = static_cast<SceneSelector>(c.request.index);
    if (selector == SceneSelector::TRY_GET_TERRAIN_FLOOR_AT || selector == SceneSelector::TRY_GET_TERRAIN_CEILING_AT) {
        return RunSceneTerrainQuery(c, output);
    }
    return RunSceneManagement(c, *info, output);
}
/// @brief Cursor の全体の状態の読み取り (GET_REQUESTED_VISIBLE 以降)。Play 中でなくても答える。
ManagedBridgeStatus RunCursorState(const RuntimeCall& c, ManagedServiceResult& output)
{
    if (c.integer || !c.p.empty() || !c.t.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (static_cast<CursorSelector>(c.request.index)) {
    case CursorSelector::GET_REQUESTED_VISIBLE:
        output.integer = core::Cursor::IsVisible();
        break;
    case CursorSelector::GET_REQUESTED_LOCK_MODE:
        output.integer = static_cast<int>(core::Cursor::GetLockMode());
        break;
    case CursorSelector::GET_SHAPE:
        output.integer = static_cast<int>(core::Cursor::GetShape());
        break;
    case CursorSelector::GET_EFFECTIVE_VISIBLE:
        output.integer = core::Cursor::GetState().effective.visible;
        break;
    case CursorSelector::GET_EFFECTIVE_LOCK_MODE:
        output.integer = static_cast<int>(core::Cursor::GetState().effective.lockMode);
        break;
    case CursorSelector::GET_INPUT_OWNER:
        output.integer = static_cast<int>(core::Cursor::GetState().inputOwner);
        break;
    case CursorSelector::GET_SUSPENDED_REASON:
        output.integer = static_cast<int>(core::Cursor::GetState().suspendedReason);
        break;
    case CursorSelector::GET_WINDOW_ACTIVE:
        output.integer = core::Cursor::GetState().windowActive;
        break;
    default:
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Cursor の要求を登録し、C# へ返すトークンを output.integer へ書く。
ManagedBridgeStatus RunCursorPush(const RuntimeCall& c, CursorStore& store, ManagedServiceResult& output)
{
    int priority = 0;
    if (!Policy(c.p) || c.t.size() != 1 || !util::ParseInteger(c.t[0], priority) || std::bit_cast<uint64_t>(c.integer) != c.request.ownerId
        || !ScriptProxyFor<ScriptSceneProxy>(c.caller).IsActiveAndEnabled() || c.caller.RequirementsBlocked()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (store.nextCursor == std::numeric_limits<int64_t>::max()) {
        return ManagedBridgeStatus::CAPACITY_LIMIT;
    }
    const auto id = core::Cursor::Push({static_cast<core::CursorLockMode>(static_cast<int>(c.p[0])), c.p[1] != 0}, priority,
        c.target.GetID().index + 1, c.caller.GetTypeName());
    const int64_t token = store.nextCursor++;
    store.cursors.emplace(token, CursorRecord{c.request.generation, c.request.ownerId, c.scene.GetRenderSceneGeneration(), c.target.GetID(), id});
    output.integer = token;
    return ManagedBridgeStatus::OK;
}
/// @brief 登録済みの Cursor 要求の更新・解放・有効かの問い合わせ。トークンは integer で届く。
ManagedBridgeStatus RunCursorRequest(const RuntimeCall& c, CursorStore& store, ManagedServiceResult& output)
{
    const auto selector = static_cast<CursorSelector>(c.request.index);
    if (c.integer <= 0 || c.t.size() != 1 || (selector == CursorSelector::UPDATE_REQUEST ? !Policy(c.p) : !c.p.empty())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = store.cursors.find(c.integer);
    const bool valid = found != store.cursors.end() && found->second.owner == c.request.ownerId
        && found->second.generation == c.request.generation && found->second.scene == c.scene.GetRenderSceneGeneration()
        && found->second.entity == c.target.GetID() && core::Cursor::IsRequestActive(found->second.request);
    output.integer = valid ? 1 : 0;
    if (valid && selector == CursorSelector::UPDATE_REQUEST) {
        core::Cursor::UpdateRequest(found->second.request,
            {static_cast<core::CursorLockMode>(static_cast<int>(c.p[0])), c.p[1] != 0});
    }
    if (selector != CursorSelector::IS_REQUEST_ACTIVE && found != store.cursors.end() && (!valid || selector == CursorSelector::RELEASE_REQUEST)) {
        if (found->second.owner != c.request.ownerId || found->second.generation != c.request.generation) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        core::Cursor::Release(found->second.request);
        store.cursors.erase(found);
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Cursor: カーソルの表示・ロック・位置の読み書きと、所有する要求の管理。
ManagedBridgeStatus RunCursor(const RuntimeCall& c, CursorStore& store, ManagedServiceResult& output)
{
    if (!DeclaredSelector(c)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto selector = static_cast<CursorSelector>(c.request.index);
    if (selector >= CursorSelector::GET_REQUESTED_VISIBLE) {
        return RunCursorState(c, output);
    }
    // 要求の登録・更新・解放に加えて、要求が有効かの問い合わせ (IS_REQUEST_ACTIVE、読み取り) も Play 中だけ受け付ける。
    // 読み取りの実行条件は表では ANY なので、表の判定では置き換えられず、この判定を残す。
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (selector == CursorSelector::PUSH_REQUEST) {
        return RunCursorPush(c, store, output);
    }
    return RunCursorRequest(c, store, output);
}
/// @brief Light の値を読み取る。
ManagedBridgeStatus ReadLight(const RuntimeCall& c, const LightComponent& light, ManagedServiceResult& output)
{
    if (!c.p.empty() || c.integer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (static_cast<LightSelector>(c.request.index)) {
    case LightSelector::GET_COLOR:
        output.values = {light.color.x, light.color.y, light.color.z};
        break;
    case LightSelector::GET_TYPE:
        output.integer = static_cast<int>(light.type);
        break;
    case LightSelector::GET_INTENSITY:
        output.values = {light.intensity};
        break;
    case LightSelector::GET_RANGE:
        output.values = {light.range};
        break;
    case LightSelector::GET_INNER_CONE:
        output.values = {light.innerCone};
        break;
    case LightSelector::GET_OUTER_CONE:
        output.values = {light.outerCone};
        break;
    case LightSelector::GET_ENABLED:
        output.integer = light.enabled;
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief スポット角 (内側・外側) が非負で、内側が外側以下かつ外側が 180 度以下かを返す。
bool IsValidSpotAngles(std::span<const float> p)
{
    return p.size() == 2 && Nonnegative(p[0]) && Nonnegative(p[1]) && p[0] <= p[1] && p[1] <= 180;
}
/// @brief Light の値を書き込む。
ManagedBridgeStatus WriteLight(const RuntimeCall& c, LightComponent& light)
{
    const auto selector = static_cast<LightSelector>(c.request.index);
    const auto& p = c.p;
    switch (selector) {
    case LightSelector::SET_COLOR:
        if (c.integer || p.size() != 3 || !std::all_of(p.begin(), p.end(), Nonnegative)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        light.color = {p[0], p[1], p[2]};
        break;
    case LightSelector::SET_TYPE:
        if (!p.empty() || c.integer < 0 || c.integer > 5) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        light.type = static_cast<LightComponent::Type>(c.integer);
        break;
    case LightSelector::SET_INTENSITY:
    case LightSelector::SET_RANGE:
        if (c.integer || p.size() != 1 || !Nonnegative(p[0])) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        (selector == LightSelector::SET_INTENSITY ? light.intensity : light.range) = p[0];
        break;
    case LightSelector::SET_SPOT_ANGLES:
        if (c.integer || !IsValidSpotAngles(p)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        light.innerCone = p[0];
        light.outerCone = p[1];
        break;
    case LightSelector::SET_ENABLED:
        if (!p.empty() || !Flag(c.integer)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        light.enabled = c.integer != 0;
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Light: 色・種類・強度・範囲・スポット角・有効状態の読み書き。実行条件は契約の属性表で全て ANY。
ManagedBridgeStatus RunLight(const RuntimeCall& c, ManagedServiceResult& output)
{
    LightComponent* light = nullptr;
    const ManagedBridgeStatus entered = EnterComponent(c, ManagedNativeComponentKind::LIGHT, light);
    if (entered != ManagedBridgeStatus::OK) {
        return entered;
    }
    return c.read ? ReadLight(c, *light, output) : WriteLight(c, *light);
}
/// @brief Particle の有効状態・再生中か・粒子数・放出レート・寿命・再生時間を読み取る。
ManagedBridgeStatus ReadParticle(const RuntimeCall& c, const ParticleEmitter& particle, ManagedServiceResult& output)
{
    if (!c.p.empty() || c.integer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (static_cast<ParticleSelector>(c.request.index)) {
    case ParticleSelector::GET_ENABLED:
        output.integer = particle.settings.enabled;
        break;
    case ParticleSelector::GET_IS_PLAYING:
        output.integer = particle.settings.playing;
        break;
    case ParticleSelector::GET_PARTICLE_COUNT:
        output.integer = static_cast<int64_t>(particle.runtime.particles.size());
        break;
    case ParticleSelector::GET_EMISSION_RATE:
        output.values = {particle.settings.emitRate};
        break;
    case ParticleSelector::GET_LIFETIME:
        output.values = {particle.settings.lifetime};
        break;
    case ParticleSelector::GET_PLAYBACK_TIME:
        output.values = {particle.runtime.playTime};
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief バーストの粒子数が int に収まり、保留中の数に足しても溢れないかを返す。
bool IsValidBurstCount(int64_t count, int pending)
{
    constexpr int64_t MAX_COUNT = std::numeric_limits<int>::max();
    return count >= 0 && count <= MAX_COUNT && pending >= 0 && count <= MAX_COUNT - pending;
}
/// @brief Particle の再生・停止・有効化・バースト・クリア・放出レートと寿命の設定。
ManagedBridgeStatus WriteParticle(const RuntimeCall& c, ParticleEmitter& particle)
{
    const auto selector = static_cast<ParticleSelector>(c.request.index);
    const auto& p = c.p;
    switch (selector) {
    // 再生・停止・有効化は、整数の引数だけを受け付ける。
    case ParticleSelector::PLAY:
    case ParticleSelector::STOP:
    case ParticleSelector::SET_ENABLED:
        if (!p.empty() || !Flag(c.integer)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (selector == ParticleSelector::PLAY) {
            particle.Play(c.integer != 0);
        } else if (selector == ParticleSelector::STOP) {
            particle.Stop(c.integer != 0);
        } else {
            particle.settings.enabled = c.integer != 0;
        }
        break;
    // バーストは、保留数が溢れないことを確かめてから指示する。
    case ParticleSelector::BURST:
        if (!p.empty() || !IsValidBurstCount(c.integer, particle.runtime.burstPending)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        particle.Burst(static_cast<int>(c.integer));
        break;
    // 粒子をすべて消す。
    case ParticleSelector::CLEAR:
        if (!p.empty() || c.integer) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        particle.ClearParticles();
        break;
    // 放出レートと寿命は、非負の数 1 つを受け付ける。
    case ParticleSelector::SET_EMISSION_RATE:
    case ParticleSelector::SET_LIFETIME:
        if (c.integer || p.size() != 1 || !Nonnegative(p[0]) || (selector == ParticleSelector::SET_LIFETIME && p[0] < 0.01f)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        (selector == ParticleSelector::SET_EMISSION_RATE ? particle.settings.emitRate : particle.settings.lifetime) = p[0];
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Particle: 基本の再生操作 (selector 0〜12)。13 以降の設定は RunParticleServices が扱う。書き込みは契約の属性表で Play 中だけ。
ManagedBridgeStatus RunParticle(const RuntimeCall& c, ManagedServiceResult& output)
{
    ParticleEmitter* particle = nullptr;
    const ManagedBridgeStatus entered = EnterComponent(c, ManagedNativeComponentKind::PARTICLE_SYSTEM, particle);
    if (entered != ManagedBridgeStatus::OK) {
        return entered;
    }
    return c.read ? ReadParticle(c, *particle, output) : WriteParticle(c, *particle);
}
} // namespace
/// @brief op ごとの処理関数へ振り分け、成功時だけ result を確定する。
ManagedBridgeStatus ManagedRuntimeServices::Run(const ManagedServiceCall& input, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = input.request;
    if (request.flags > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const RuntimeCall call{input.scene, input.caller, input.target, request, input.integer, input.values, input.text, request.flags == 1};
    ManagedServiceResult output;
    ManagedBridgeStatus status = ManagedBridgeStatus::UNSUPPORTED;
    switch (request.op) {
    case ManagedBridgeOp::SERVICE_APPLICATION:
        status = RunApplication(call, output);
        break;
    case ManagedBridgeOp::SERVICE_SCENE:
        status = RunScene(call, output);
        break;
    case ManagedBridgeOp::SERVICE_CURSOR:
        status = RunCursor(call, *m_impl, output);
        break;
    case ManagedBridgeOp::SERVICE_LIGHT:
        status = RunLight(call, output);
        break;
    case ManagedBridgeOp::SERVICE_PARTICLE:
        status = RunParticle(call, output);
        break;
    default:
        break;
    }
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
