/// @file    ManagedRuntimeServices.cpp
/// @brief   値検証・実 Component 操作・所有要求 cleanup と deferred 終了/Scene intent。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#include "ManagedRuntimeServices.hpp"
#include "ManagedServiceSelectors.hpp"
#include "ManagedServiceSelectors.hpp"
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
/// @brief Light と Particle の selector が契約の表に宣言され、読み取りの区別と実行条件が合っているかを検査する。
/// @param[in] request 検査する要求。op と index を見る。
/// @param[in] read 要求の flags が読み取りを示すなら true。
/// @return 宣言が無い・読み取りの区別が違う場合は INVALID_ARGUMENT、実行条件を満たさない場合は INVALID_SCOPE、通れば OK。
ManagedBridgeStatus CheckLightParticleSelector(const ManagedBridgeRequest& request, bool read)
{
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    return ManagedBridgeStatus::OK;
}
bool Policy(std::span<const float> values)
{
    return values.size() == 2 && std::isfinite(values[0]) && values[0] >= 0 && values[0] <= 2
        && std::trunc(values[0]) == values[0] && (values[1] == 0 || values[1] == 1);
}

} // namespace

struct ManagedRuntimeServices::Impl {
    struct CursorRecord {
        uint64_t generation;
        uint64_t owner;
        uint64_t scene;
        EntityID entity;
        core::CursorRequestId request;
    };
    int64_t nextCursor = 1;
    std::unordered_map<int64_t, CursorRecord> cursors;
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
ManagedBridgeStatus ManagedRuntimeServices::Run(Scene& scene, Script& caller, GameObject& target,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> p,
    std::span<const std::string> t, ManagedServiceResult& result)
{
    // 読み取りか書き込みかを判定し、op ごとのサービスへ振り分ける。
    const bool read = request.flags == 1;
    if (request.flags > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ManagedServiceResult output;
    switch (request.op) {
    // Application: 終了要求・フレーム情報・実行環境の問い合わせ。
    case ManagedBridgeOp::SERVICE_APPLICATION: {
        // 宣言された selector だけを受け付け、読み取りか書き込みかは属性表と一致しなければならない。
        const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
        if (!p.empty() || !t.empty() || integer || !info || read != (info->access == ManagedSelectorAccess::READ)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        switch (static_cast<ApplicationSelector>(request.index)) {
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
            if (!ScriptRuntime::RequestQuit(scene.GetRenderSceneGeneration())) {
                return ManagedBridgeStatus::INVALID_SCOPE;
            }
            break;
        }
        break;
    }
    // Scene: シーンの読み込みと遷移、現在のシーン情報。
    case ManagedBridgeOp::SERVICE_SCENE: {
        // 宣言された selector だけを受け付け、読み取りか書き込みかは属性表と一致しなければならない。
        const ManagedSelectorInfo* sceneInfo = FindManagedSelector(request.op, request.index);
        if (!sceneInfo || read != (sceneInfo->access == ManagedSelectorAccess::READ)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto sceneSelector = static_cast<SceneSelector>(request.index);
        if (sceneSelector == SceneSelector::TRY_GET_TERRAIN_FLOOR_AT || sceneSelector == SceneSelector::TRY_GET_TERRAIN_CEILING_AT) {
            if (integer || p.size() != 4 || !t.empty() || p[3] < 0 || !std::all_of(p.begin(), p.end(), [](float value) { return std::isfinite(value); })) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            math::Vector3 position, normal;
            const math::Vector3 reference{p[0], p[1], p[2]};
            output.integer = sceneSelector == SceneSelector::TRY_GET_TERRAIN_FLOOR_AT
                ? ScriptProxyFor<ScriptSceneProxy>(caller).TryGetTerrainFloorAt(reference, p[3], position, normal)
                : ScriptProxyFor<ScriptSceneProxy>(caller).TryGetTerrainCeilingAt(reference, p[3], position, normal);
            if (output.integer) {
                output.values = {position.x, position.y, position.z, normal.x, normal.y, normal.z};
            }
            break;
        }
        if (!p.empty() || integer || t.size() != (read ? 0U : 1U)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        SceneManager* manager = ScriptRuntime::GetCurrent().sceneManager;
        if (!manager || manager->GetActive() != &scene) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        if (read) {
            output.text.push_back(manager->ActiveSceneName());
        }
        else {
            // TRY_LOAD_REGISTERED の実行条件 (Play 中だけ) は属性表から引く。
            if (!IsManagedSelectorScopeAllowed(sceneInfo->scope, false)) {
                return ManagedBridgeStatus::INVALID_SCOPE;
            }
            if (t[0].empty() || t[0].find('\0') != std::string::npos) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = manager->LoadScene(t[0]);
        }
        break;
    }
    // Cursor: カーソルの表示・ロック・位置の読み書き。
    case ManagedBridgeOp::SERVICE_CURSOR: {
        // 宣言された selector だけを受け付け、読み取りか書き込みかは属性表と一致しなければならない。
        const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
        if (!info || read != (info->access == ManagedSelectorAccess::READ)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto selector = static_cast<CursorSelector>(request.index);
        // GET_REQUESTED_VISIBLE 以降は Cursor 全体の状態の読み取りで、Play 中でなくても答える。
        if (selector >= CursorSelector::GET_REQUESTED_VISIBLE) {
            if (integer || !p.empty() || !t.empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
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
            break;
        }
        // 要求の登録・更新・解放に加えて、要求が有効かの問い合わせ (IS_REQUEST_ACTIVE、読み取り) も Play 中だけ受け付ける。
        // 読み取りの実行条件は表では ANY なので、表の判定では置き換えられず、この判定を残す。
        if (!Script::IsInPlayMode()) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        if (selector == CursorSelector::PUSH_REQUEST) {
            int priority = 0;
            if (!Policy(p) || t.size() != 1 || !util::ParseInteger(t[0], priority) || std::bit_cast<uint64_t>(integer) != request.ownerId
                || !ScriptProxyFor<ScriptSceneProxy>(caller).IsActiveAndEnabled() || caller.RequirementsBlocked()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (m_impl->nextCursor == std::numeric_limits<int64_t>::max()) {
                return ManagedBridgeStatus::CAPACITY_LIMIT;
            }
            const auto id = core::Cursor::Push({static_cast<core::CursorLockMode>(static_cast<int>(p[0])), p[1] != 0}, priority,
                target.GetID().index + 1, caller.GetTypeName());
            const int64_t token = m_impl->nextCursor++;
            m_impl->cursors.emplace(token, Impl::CursorRecord{request.generation, request.ownerId, scene.GetRenderSceneGeneration(), target.GetID(), id});
            output.integer = token;
        } else {
            if (integer <= 0 || t.size() != 1 || (selector == CursorSelector::UPDATE_REQUEST ? !Policy(p) : !p.empty())) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const auto found = m_impl->cursors.find(integer);
            const bool valid = found != m_impl->cursors.end() && found->second.owner == request.ownerId
                && found->second.generation == request.generation && found->second.scene == scene.GetRenderSceneGeneration()
                && found->second.entity == target.GetID() && core::Cursor::IsRequestActive(found->second.request);
            output.integer = valid ? 1 : 0;
            if (valid && selector == CursorSelector::UPDATE_REQUEST) {
                core::Cursor::UpdateRequest(found->second.request,
                    {static_cast<core::CursorLockMode>(static_cast<int>(p[0])), p[1] != 0});
            }
            if (selector != CursorSelector::IS_REQUEST_ACTIVE && found != m_impl->cursors.end()
                && (!valid || selector == CursorSelector::RELEASE_REQUEST)) {
                if (found->second.owner != request.ownerId || found->second.generation != request.generation) {
                    return ManagedBridgeStatus::INVALID_SCOPE;
                }
                core::Cursor::Release(found->second.request);
                m_impl->cursors.erase(found);
            }
        }
        break;
    }
    // Light: 色・種類・強度・範囲・スポット角・有効状態の読み書き。実行条件は契約の属性表で全て ANY。
    case ManagedBridgeOp::SERVICE_LIGHT: {
        constexpr auto kind = static_cast<uint32_t>(ManagedNativeComponentKind::LIGHT);
        auto* light = target.GetComponent<LightComponent>();
        if (!light || ManagedObjectControls::IsPendingComponentRemoval(target, kind)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (!t.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedBridgeStatus selectorStatus = CheckLightParticleSelector(request, read);
        if (selectorStatus != ManagedBridgeStatus::OK) {
            return selectorStatus;
        }
        const auto selector = static_cast<LightSelector>(request.index);
        // 読み取り: 色・種類・強度・範囲・スポット角・有効状態。
        if (read) {
            if (!p.empty() || integer) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            // ライトの値を読み取る。
            switch (selector) {
            case LightSelector::GET_COLOR:
                output.values = {light->color.x, light->color.y, light->color.z};
                break;
            case LightSelector::GET_TYPE:
                output.integer = static_cast<int>(light->type);
                break;
            case LightSelector::GET_INTENSITY:
                output.values = {light->intensity};
                break;
            case LightSelector::GET_RANGE:
                output.values = {light->range};
                break;
            case LightSelector::GET_INNER_CONE:
                output.values = {light->innerCone};
                break;
            case LightSelector::GET_OUTER_CONE:
                output.values = {light->outerCone};
                break;
            case LightSelector::GET_ENABLED:
                output.integer = light->enabled;
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        } else {
            // ライトの値を書き込む。
            switch (selector) {
            case LightSelector::SET_COLOR:
                if (integer || p.size() != 3 || !std::all_of(p.begin(), p.end(), Nonnegative)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                light->color = {p[0], p[1], p[2]};
                break;
            case LightSelector::SET_TYPE:
                if (!p.empty() || integer < 0 || integer > 5) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                light->type = static_cast<LightComponent::Type>(integer);
                break;
            case LightSelector::SET_INTENSITY:
            case LightSelector::SET_RANGE:
                if (integer || p.size() != 1 || !Nonnegative(p[0])) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                if (selector == LightSelector::SET_INTENSITY) {
                    light->intensity = p[0];
                } else {
                    light->range = p[0];
                }
                break;
            case LightSelector::SET_SPOT_ANGLES:
                if (integer || p.size() != 2 || !Nonnegative(p[0]) || !Nonnegative(p[1]) || p[0] > p[1] || p[1] > 180) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                light->innerCone = p[0];
                light->outerCone = p[1];
                break;
            case LightSelector::SET_ENABLED:
                if (!p.empty() || !Flag(integer)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                light->enabled = integer != 0;
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        }
        break;
    }
    // Particle: 基本の再生操作 (selector 0〜12)。13 以降の設定は RunParticleServices が扱う。書き込みは契約の属性表で Play 中だけ。
    case ManagedBridgeOp::SERVICE_PARTICLE: {
        // Particle の基本操作: 対象と selector を検査する。
        constexpr auto kind = static_cast<uint32_t>(ManagedNativeComponentKind::PARTICLE_SYSTEM);
        auto* particle = target.GetComponent<ParticleEmitter>();
        if (!particle || ManagedObjectControls::IsPendingComponentRemoval(target, kind)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (!t.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedBridgeStatus selectorStatus = CheckLightParticleSelector(request, read);
        if (selectorStatus != ManagedBridgeStatus::OK) {
            return selectorStatus;
        }
        const auto selector = static_cast<ParticleSelector>(request.index);
        // 読み取り: 有効状態・再生中か・粒子数・放出レート・寿命・再生時間。
        if (read) {
            if (!p.empty() || integer) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
            case ParticleSelector::GET_ENABLED:
                output.integer = particle->settings.enabled;
                break;
            case ParticleSelector::GET_IS_PLAYING:
                output.integer = particle->settings.playing;
                break;
            case ParticleSelector::GET_PARTICLE_COUNT:
                output.integer = static_cast<int64_t>(particle->runtime.particles.size());
                break;
            case ParticleSelector::GET_EMISSION_RATE:
                output.values = {particle->settings.emitRate};
                break;
            case ParticleSelector::GET_LIFETIME:
                output.values = {particle->settings.lifetime};
                break;
            case ParticleSelector::GET_PLAYBACK_TIME:
                output.values = {particle->runtime.playTime};
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        } else {
            // 書き込み: 再生・停止・有効化・バースト・クリア・放出レートの設定。
            switch (selector) {
            // 再生・停止・有効化は、整数の引数だけを受け付ける。
            case ParticleSelector::PLAY:
            case ParticleSelector::STOP:
            case ParticleSelector::SET_ENABLED:
                if (!p.empty() || !Flag(integer)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                if (selector == ParticleSelector::PLAY) {
                    particle->Play(integer != 0);
                } else if (selector == ParticleSelector::STOP) {
                    particle->Stop(integer != 0);
                } else {
                    particle->settings.enabled = integer != 0;
                }
                break;
            // バーストは、保留数が溢れないことを確かめてから指示する。
            case ParticleSelector::BURST:
                if (!p.empty() || integer < 0 || integer > std::numeric_limits<int>::max()
                    || particle->runtime.burstPending < 0 || integer > std::numeric_limits<int>::max() - particle->runtime.burstPending) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                particle->Burst(static_cast<int>(integer));
                break;
            // 粒子をすべて消す。
            case ParticleSelector::CLEAR:
                if (!p.empty() || integer) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                particle->ClearParticles();
                break;
            // 放出レートと寿命は、非負の数 1 つを受け付ける。
            case ParticleSelector::SET_EMISSION_RATE:
            case ParticleSelector::SET_LIFETIME:
                if (integer || p.size() != 1 || !Nonnegative(p[0]) || (selector == ParticleSelector::SET_LIFETIME && p[0] < 0.01f)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                if (selector == ParticleSelector::SET_EMISSION_RATE) {
                    particle->settings.emitRate = p[0];
                } else {
                    particle->settings.lifetime = p[0];
                }
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        }
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
