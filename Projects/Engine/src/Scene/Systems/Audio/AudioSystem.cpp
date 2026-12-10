/// @file    AudioSystem.cpp
/// @brief   AudioSource と AudioListener を突き合わせ、空間の効きを voice へ転送する。
/// @author  Hasegawa Jin
/// @date    2025-01-01
#include "Engine/Scene/Systems/Audio/AudioSystem.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Systems/Scripting/ScriptSystem.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/GameObject.hpp"
#include "Engine/Scene/Components/Audio/AudioListenerComponent.hpp"
#include "Engine/Scene/Components/Audio/AudioSourceComponent.hpp"
#include "Engine/Scene/Components/Audio/AudioSpatialComponents.hpp"
#include "Engine/Audio/AudioManager.hpp"
#include <Physics/Collision/Filtering/Layer.hpp>
#include <Physics/World/World.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace fbzz::scene {
namespace {

/// @note 乾いた 20°C の空気での音速 (m/s)。Doppler の基準。
constexpr float kSpeedOfSound = 343.0f;

/// @note 背後の音を曇らせる量。左右のパンだけでは前後が区別できない。
/// @note 音量を変えないのは、振り向くたびに大きさが変わると距離を見誤るため。
constexpr float kBehindDamping = 0.2f;

/// @note 音源に付いたコンポーネントから決まる補正。
struct SourceEffects {
    float gain    = 1.0f;
    float lowPass = 1.0f;
    std::string_view sendBus;
    float sendLevel = 0.0f;
};

/// 距離減衰とパンの計算に使う、音源側の設定。
struct SpatialParams {
    float spatialBlend = 0.0f; ///< 0 で 2D、1 で完全な 3D。
    float minDistance = 0.0f; ///< 減衰が始まる距離 [m]。
    float maxDistance = 0.0f; ///< 無音になる距離 [m]。
    float rolloff = 0.0f; ///< 減衰曲線の指数。
    float airAbsorption = 0.0f; ///< 空気吸収の強さ (0..1)。
};

/// 距離減衰・パン・音色の結果。
struct SpatialResult {
    float attenuation = 1.0f; ///< 距離による音量の倍率。
    float pan = 0.0f; ///< 左右の配分 (−1 が左、1 が右)。
    float lowPass = 1.0f; ///< ローパスの開き具合 (1 で素通し)。
};

} // namespace

/// 1 回の Update の間だけ生きる作業状態。Listener の探索から、音源ごとの再生と効果の反映までを受け持つ。
class AudioSystem::Frame {
public:
    Frame(SystemContext& context, audio::AudioManager& manager, std::vector<OwnedVoice>& owned)
        : ctx(context), audioManager(manager), ownedVoices(owned) {}

    void RetireVoices(uint64_t& sceneGeneration);
    void FindListener();
    void UpdateReverb();
    void UpdateSources();
    void PlayPositional();

private:
    void TrackVoice(EntityID owner, uint32_t voiceId, bool oneShot);
    void StopOwned(EntityID id, AudioSourceComponent& source);
    void DiscardPending(AudioSourceComponent& source);
    SpatialResult Spatialize(const math::Vector3& worldPosition, const SpatialParams& params) const;
    float DopplerRatio(const math::Vector3& worldPosition, const math::Vector3& sourceVelocity, float level) const;
    SourceEffects EvaluateEffects(GameObject* sourceObject, const Transform& sourceTransform);
    void ApplyVoiceParameters(uint32_t voiceId, const AudioSourceComponent& source, const Transform& sourceTransform,
                              const SourceEffects& effects, const math::Vector3& sourceVelocity, float volumeScale = 1.0f);
    bool PrepareSource(EntityID id, AudioSourceComponent& source, GameObject& sourceObject);
    void FadeLowPass(AudioSourceComponent& source) const;
    math::Vector3 MeasureSourceVelocity(AudioSourceComponent& source, const Transform& transform) const;
    void ApplyTransportRequests(EntityID id, AudioSourceComponent& source);
    void StartPendingPlayback(EntityID id, AudioSourceComponent& source, audio::BusIndex bus,
                              const audio::AudioManager::PlayParams& params);
    void StartOneShots(EntityID id, AudioSourceComponent& source, audio::BusIndex bus, const audio::AudioManager::PlayParams& params);
    void UpdateSource(EntityID id, AudioSourceComponent& source, GameObject& sourceObject);

    SystemContext& ctx; ///< 実行中の Scene と時間を持つ文脈。
    audio::AudioManager& audioManager; ///< 音声の再生を依頼する先。
    std::vector<OwnedVoice>& ownedVoices; ///< AudioSystem が開始して、まだ終わっていない音声。
    AudioListenerComponent* listener = nullptr; ///< 受聴点に選んだ Listener。無ければ null。
    const Transform* listenerTransform = nullptr; ///< 受聴点の変換。
    math::Vector3 listenerVelocity = math::Vector3::ZERO; ///< 受聴点の速度 [m/s]。Doppler の相対速度に使う。
    float listenerVolume = 1.0f; ///< Listener の音量。
};

ComponentAccess AudioSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<Transform, AudioMixerSendComponent, AudioReverbZoneComponent>()
        .Writes<AudioSourceComponent, AudioListenerComponent, AudioOcclusionComponent>();
}

OrderingHints AudioSystem::GetOrder() const
{
    return OrderingHints{}.After<LateScriptSystem>();
}

void AudioSystem::Frame::RetireVoices(uint64_t& sceneGeneration)
{
    const uint64_t generation = ctx.scene.GetRenderSceneGeneration();
    if (sceneGeneration != generation) {
        for (const auto& owned : ownedVoices) {
            audioManager.StopVoice(owned.voiceId);
        }
        ownedVoices.clear();
        sceneGeneration = generation;
    }
    // owner の削除・Component の差し替え・無効化を検出する。停止フェードを毎フレーム再開始しない。
    std::erase_if(ownedVoices, [&](const OwnedVoice& owned) {
        if (!audioManager.IsVoicePlaying(owned.voiceId)) {
            return true;
        }
        const auto* object = ctx.scene.GetGameObject(owned.owner);
        const auto* source = ctx.scene.GetComponent<AudioSourceComponent>(owned.owner);
        const bool associated = source && (owned.oneShot
            ? std::any_of(source->m_activeOneShots.begin(), source->m_activeOneShots.end(),
                [&](const auto& voice) { return voice.voiceId == owned.voiceId; })
            : source->m_voiceId == owned.voiceId);
        if (associated && source->enabled && object && object->activeInHierarchy()) {
            return false;
        }
        audioManager.StopVoice(owned.voiceId);
        return true;
    });
}

void AudioSystem::Frame::TrackVoice(EntityID owner, uint32_t voiceId, bool oneShot)
{
    if (voiceId == 0) {
        return;
    }
    std::erase_if(ownedVoices, [&](const OwnedVoice& owned) {
        return !audioManager.IsVoicePlaying(owned.voiceId);
    });
    if (std::none_of(ownedVoices.begin(), ownedVoices.end(),
        [&](const OwnedVoice& owned) { return owned.voiceId == voiceId; })) {
        ownedVoices.push_back({owner, voiceId, oneShot});
    }
}

void AudioSystem::Frame::StopOwned(EntityID id, AudioSourceComponent& source)
{
    audioManager.StopVoice(source.m_voiceId);
    for (const auto& voice : source.m_activeOneShots) {
        audioManager.StopVoice(voice.voiceId);
    }
    source.m_voiceId = 0;
    source.m_activeOneShots.clear();
    source.m_isPlaying = false;
    source.m_isPaused = false;
    std::erase_if(ownedVoices, [id](const OwnedVoice& owned) { return owned.owner == id; });
}

void AudioSystem::Frame::DiscardPending(AudioSourceComponent& source)
{
    if (source.m_pendingClipId != 0) {
        audioManager.ReleaseClip(source.m_pendingClipId);
    }
    source.m_pendingClipId = 0;
    for (const auto& request : source.m_pendingOneShots)
        if (request.clipId != 0) {
            audioManager.ReleaseClip(request.clipId);
        }
    source.m_pendingOneShots.clear();
    source.m_pendingPlay = source.m_pendingStop = source.m_pendingPause = source.m_pendingResume = false;
}

void AudioSystem::Frame::FindListener()
{
    // priority 最大の有効な Listener を受聴点にする。同値なら Scene 登録順。
    int bestPriority = (std::numeric_limits<int>::min)();
    for (EntityID id : ctx.scene.GetEntities<AudioListenerComponent>()) {
        auto* candidate = ctx.scene.GetComponent<AudioListenerComponent>(id);
        const auto* go = ctx.scene.GetGameObject(id);
        if (!candidate || !candidate->enabled || !go || !go->activeInHierarchy()
            || candidate->priority <= bestPriority) {
            continue;
        }
        listener = candidate;
        listenerTransform = &go->transform;
        bestPriority = candidate->priority;
    }

    // Doppler は相対速度で決まるので、受聴点側の速度も要る。
    if (listener && listenerTransform) {
        if (listener->m_hasPreviousPosition && ctx.dt > 0.0f) {
            listenerVelocity =
                (listenerTransform->worldPosition - listener->m_previousPosition) / ctx.dt;
        }
        listener->m_previousPosition    = listenerTransform->worldPosition;
        listener->m_hasPreviousPosition = true;
    }
    listenerVolume = listener ? (std::max)(listener->volume, 0.0f) : 1.0f;
}

void AudioSystem::Frame::UpdateReverb()
{
    // 残響は「聴いている部屋」の性質。重なるゾーンは最も wet が強い 1 つが勝つ。
    float zoneWet       = 0.0f;
    float zoneDecay     = 1.5f;
    float zoneHfRatio   = 1.0f;
    if (listenerTransform) {
        // View は GameObject を返さないので、親ごと無効化されたゾーンを外すために実体から引く。
        for (const EntityID id : ctx.scene.GetEntities<AudioReverbZoneComponent>()) {
            const GameObject* zoneObject = ctx.scene.GetGameObject(id);
            const auto* zonePtr = ctx.scene.GetComponent<AudioReverbZoneComponent>(id);
            if (!zoneObject || !zonePtr || !zonePtr->enabled || !zoneObject->activeInHierarchy()) {
                continue;
            }
            const auto& zone = *zonePtr;
            const float distance = (listenerTransform->worldPosition - zoneObject->transform.worldPosition).Length();
            if (distance > zone.outerRadius) {
                continue;
            }
            const float blend = distance <= zone.innerRadius ? 1.0f
                : 1.0f - (distance - zone.innerRadius)
                    / (std::max)(zone.outerRadius - zone.innerRadius, 0.001f);
            if (zone.wetLevel * blend > zoneWet) {
                zoneWet     = zone.wetLevel * blend;
                zoneDecay   = zone.decayTime;
                zoneHfRatio = zone.highFrequencyRatio;
            }
        }
    }
    audioManager.SetEnvironmentReverb(zoneWet, zoneDecay, zoneHfRatio);
}

/// @brief 減衰・パン・音色。AudioSource 経由と PlayAtPoint の両方がここを通る。
SpatialResult AudioSystem::Frame::Spatialize(const math::Vector3& worldPosition, const SpatialParams& params) const
{
    SpatialResult result;
    const float blend = std::clamp(params.spatialBlend, 0.0f, 1.0f);
    if (!listener || !listenerTransform) {
        result.attenuation = 1.0f - blend;
        return result;
    }
    if (blend <= 0.0f) {
        return result;
    }

    const math::Vector3 offset = worldPosition - listenerTransform->worldPosition;
    const float distance = offset.Length();
    const float minDistance = (std::max)(params.minDistance, 0.0f);
    const float maxDistance = (std::max)(params.maxDistance, minDistance + 0.001f);
    const float normalized = std::clamp(
        (distance - minDistance) / (maxDistance - minDistance), 0.0f, 1.0f);
    const float rolloff = (std::max)(params.rolloff, 0.01f);
    const float distanceGain = std::pow(1.0f - normalized, rolloff);

    result.attenuation = (1.0f - blend) + blend * distanceGain;

    if (distance <= 0.0001f) {
        return result;
    }
    const math::Vector3 direction = offset / distance;
    // 音源が聞き手の真右なら内積は 1、真正面なら 0、真左なら −1。これを左右の音量配分に使う。
    result.pan = math::Vector3::Dot(direction, listenerTransform->Right()) * blend;

    // 空気吸収。距離そのものは rolloff が受け持つ。
    float cutoff = 1.0f - std::clamp(params.airAbsorption, 0.0f, 1.0f) * normalized * blend;
    const float behind = (std::max)(
        0.0f, -math::Vector3::Dot(direction, listenerTransform->Forward()));
    cutoff -= kBehindDamping * behind * blend;
    result.lowPass = (std::max)(cutoff, 0.05f);
    return result;
}

/// @brief 相対速度からピッチ倍率を出す。
float AudioSystem::Frame::DopplerRatio(const math::Vector3& worldPosition,
                                       const math::Vector3& sourceVelocity, float level) const
{
    if (level <= 0.0f || !listenerTransform) {
        return 1.0f;
    }
    const math::Vector3 offset = worldPosition - listenerTransform->worldPosition;
    const float distance = offset.Length();
    if (distance < 0.0001f) {
        return 1.0f;
    }

    // direction は受聴点から音源へ向く。音源側の正は「遠ざかる」、受聴点側の正は「近づく」。
    const math::Vector3 direction = offset / distance;
    // 座標差分ゆえテレポートで音速を超え、分母が 0 を跨いで暴れる。
    const float limit   = kSpeedOfSound * 0.5f;
    const float away    = std::clamp(math::Vector3::Dot(sourceVelocity, direction), -limit, limit);
    const float closing = std::clamp(math::Vector3::Dot(listenerVelocity, direction), -limit, limit);
    const float ratio   = (kSpeedOfSound + closing) / (kSpeedOfSound + away);
    return 1.0f + (std::clamp(ratio, 0.5f, 2.0f) - 1.0f) * std::clamp(level, 0.0f, 1.0f);
}

/// @brief 遮蔽とセンド。レイキャストを含むので音源ごとに 1 フレーム 1 回だけ呼ぶ。
SourceEffects AudioSystem::Frame::EvaluateEffects(GameObject* sourceObject, const Transform& sourceTransform)
{
    SourceEffects effects;
    if (!sourceObject) {
        return effects;
    }

    if (const auto* send = sourceObject->GetComponent<AudioMixerSendComponent>();
        send && send->enabled) {
        effects.sendBus = send->busName;
        effects.sendLevel = send->sendLevel;
    }

    auto* occlusion = sourceObject->GetComponent<AudioOcclusionComponent>();
    if (!occlusion || !occlusion->enabled || !listenerTransform) {
        return effects;
    }

    occlusion->updateTimer -= ctx.dt;
    if (occlusion->updateTimer <= 0.0f) {
        const math::Vector3 offset =
            listenerTransform->worldPosition - sourceTransform.worldPosition;
        const float distance = offset.Length();
        const LayerMask mask = static_cast<LayerMask>(occlusion->obstacleLayerMask);
        physics::RaycastHit hit{};
        const bool blocked = distance > 0.001f
            && ctx.world.Query().Raycast(sourceTransform.worldPosition, offset / distance,
                                 distance - 0.001f, hit,
                                 [mask](const physics::ColliderInstance& instance) {
                                     // トリガーは通り抜ける形状なので音も遮らない。
                                     return !instance.isTrigger
                                         && Layer::Contains(mask, instance.layer);
                                 });
        occlusion->m_targetOcclusion = blocked ? 1.0f : 0.0f;
        occlusion->updateTimer = (std::max)(occlusion->updateInterval, 0.01f);
    }

    // レイキャストは 0/1 の二値。そのまま当てると物陰を横切るたびに音が跳ぶ。
    const float transition = (std::max)(occlusion->transitionTime, 0.0f);
    const float step = transition > 0.0f ? (std::min)(ctx.dt / transition, 1.0f) : 1.0f;
    occlusion->currentOcclusion +=
        (occlusion->m_targetOcclusion - occlusion->currentOcclusion) * step;

    effects.gain *= 1.0f - occlusion->currentOcclusion
        * std::clamp(occlusion->volumeAttenuation, 0.0f, 1.0f);
    effects.lowPass = (std::min)(effects.lowPass, 1.0f - occlusion->currentOcclusion
        * std::clamp(occlusion->lowPass, 0.0f, 1.0f));
    return effects;
}

/// @brief ボイスへ音量・ピッチ・パン・センド・ローパスを反映する。距離減衰とパンは音源の位置とリスナーから求める。
void AudioSystem::Frame::ApplyVoiceParameters(uint32_t voiceId, const AudioSourceComponent& source,
                                              const Transform& sourceTransform, const SourceEffects& effects,
                                              const math::Vector3& sourceVelocity, float volumeScale)
{
    if (voiceId == 0) {
        return;
    }

    const SpatialResult spatial = Spatialize(sourceTransform.worldPosition,
        {source.spatialBlend, source.minDistance, source.maxDistance, source.rolloffFactor, source.airAbsorption});

    const float pitch = (std::max)(source.pitch, 0.01f)
        * DopplerRatio(sourceTransform.worldPosition, sourceVelocity, source.dopplerLevel);

    audioManager.SetVoiceVolume(
        voiceId, (std::max)(source.volume, 0.0f) * (std::max)(volumeScale, 0.0f)
                     * spatial.attenuation * listenerVolume * effects.gain);
    audioManager.SetVoicePitch(voiceId, pitch);
    audioManager.SetVoicePan(voiceId, spatial.pan);
    audioManager.SetVoiceSend(voiceId, effects.sendBus, effects.sendLevel);
    const float localCutoff = std::isfinite(source.lowPassCutoff)
        ? std::clamp(source.lowPassCutoff, 0.0f, 1.0f) : 1.0f;
    audioManager.SetVoiceLowPass(voiceId, (std::min)({spatial.lowPass, effects.lowPass, localCutoff}));
}

/// @brief 音源の状態を整理する。スクリプトのループ寿命切れ・無効化で止めたら false。
bool AudioSystem::Frame::PrepareSource(EntityID id, AudioSourceComponent& source, GameObject& sourceObject)
{
    if (source.m_scriptLoopLifetime && !source.m_scriptLoopLifetime->active) {
        StopOwned(id, source);
        DiscardPending(source);
        GameObject::Destroy(sourceObject);
        return false;
    }
    if (source.m_voiceId != 0 && !audioManager.IsVoicePlaying(source.m_voiceId)) {
        source.m_voiceId = 0;
        source.m_isPlaying = false;
    }

    if (!source.enabled || !sourceObject.activeInHierarchy()) {
        StopOwned(id, source);
        DiscardPending(source);
        source.m_hasPreviousPosition = false;
        return false;
    }

    std::erase_if(source.m_activeOneShots, [&](const auto& voice) {
        return !audioManager.IsVoicePlaying(voice.voiceId);
    });
    if (source.m_voiceId == 0 && source.m_activeOneShots.empty()) {
        source.m_isPaused = false;
    }
    return true;
}

/// @brief ローパスのカットオフを、目標へ時間をかけて動かす。
void AudioSystem::Frame::FadeLowPass(AudioSourceComponent& source) const
{
    if (source.m_lowPassFading && std::isfinite(ctx.dt) && ctx.dt > 0.0f) {
        source.m_lowPassElapsed = (std::min)(source.m_lowPassElapsed + ctx.dt, source.m_lowPassDuration);
        const float t = source.m_lowPassElapsed / source.m_lowPassDuration;
        source.lowPassCutoff = source.m_lowPassFrom + (source.m_lowPassTarget - source.m_lowPassFrom) * t;
        if (t >= 1.0f) {
            source.m_lowPassFading = false;
        }
    }
}

/// @brief ドップラー用の音源速度を位置の差分から求める。
/// @note 無効の間は履歴を捨てる。残すと再有効化した最初のフレームが巨大な速度になる。
math::Vector3 AudioSystem::Frame::MeasureSourceVelocity(AudioSourceComponent& source, const Transform& transform) const
{
    math::Vector3 sourceVelocity = math::Vector3::ZERO;
    if (source.dopplerLevel > 0.0f) {
        if (source.m_hasPreviousPosition && ctx.dt > 0.0f) {
            sourceVelocity = (transform.worldPosition - source.m_previousPosition) / ctx.dt;
        }
        source.m_previousPosition    = transform.worldPosition;
        source.m_hasPreviousPosition = true;
    } else {
        source.m_hasPreviousPosition = false;
    }
    return sourceVelocity;
}

/// @brief 停止・一時停止・再開の要求を、ボイスと OneShot の両方へ適用する。
void AudioSystem::Frame::ApplyTransportRequests(EntityID id, AudioSourceComponent& source)
{
    if (source.m_pendingStop) {
        // 明示 Stop はまだ発火していない PlayOnAwake も取り消す。後の明示 Play は可能。
        source.m_played = true;
        StopOwned(id, source);
        DiscardPending(source);
    }
    // 音源の OneShot も Pause/Resume に従い、同じ voice と再生位置を保つ。
    if (source.m_pendingPause) {
        audioManager.PauseVoice(source.m_voiceId);
        for (const auto& voice : source.m_activeOneShots) {
            audioManager.PauseVoice(voice.voiceId);
        }
        source.m_isPlaying = false;
        source.m_isPaused = source.m_voiceId != 0 || !source.m_activeOneShots.empty();
        source.m_pendingPause = false;
    }
    if (source.m_pendingResume) {
        audioManager.ResumeVoice(source.m_voiceId);
        for (const auto& voice : source.m_activeOneShots) {
            audioManager.ResumeVoice(voice.voiceId);
        }
        source.m_isPaused = false;
        source.m_isPlaying = source.m_voiceId != 0;
        source.m_pendingResume = false;
    }
}

/// @brief 再生の要求 (クリップ・パス・PlayOnAwake) を処理して、新しいボイスを開始する。
void AudioSystem::Frame::StartPendingPlayback(EntityID id, AudioSourceComponent& source, audio::BusIndex bus,
                                              const audio::AudioManager::PlayParams& params)
{
    // 生成クリップの要求は clipPath より優先。要求が握った参照は起動失敗時も手放す。
    const bool playOnAwake = source.playOnAwake && !source.m_played;
    if (source.m_pendingClipId != 0) {
        source.m_played = true;
        source.m_pendingPlay = false;
        source.m_isPaused = false;
        audioManager.StopVoice(source.m_voiceId);
        source.m_voiceId =
            audioManager.PlayClipVoice(source.m_pendingClipId, source.loop, bus, params);
        source.m_isPlaying = source.m_voiceId != 0;
        audioManager.ReleaseClip(source.m_pendingClipId);
        source.m_pendingClipId = 0;
    } else if ((source.m_pendingPlay || playOnAwake) && !source.clipPath.empty()) {
        source.m_played = true;
        source.m_pendingPlay = false;
        source.m_isPaused = false;
        audioManager.StopVoice(source.m_voiceId);
        source.m_voiceId = audioManager.PlayVoice(source.clipPath, source.loop, bus, params);
        source.m_isPlaying = source.m_voiceId != 0;
    }

    TrackVoice(id, source.m_voiceId, false);
    if (source.m_voiceId != 0 && source.m_scriptLoopLifetime) {
        audioManager.BindVoiceLifetime(source.m_voiceId, source.m_scriptLoopLifetime);
    }
}

/// @brief 溜まった OneShot の要求を、上限まで開始する。上限による拒否・起動失敗でも要求が握っていた参照を返す。
void AudioSystem::Frame::StartOneShots(EntityID id, AudioSourceComponent& source, audio::BusIndex bus,
                                       const audio::AudioManager::PlayParams& params)
{
    for (const auto& request : source.m_pendingOneShots) {
        if (source.m_activeOneShots.size() < AudioSourceComponent::MAX_ACTIVE_ONE_SHOTS) {
            const uint32_t oneShot = request.clipId != 0
                ? audioManager.PlayClipVoice(request.clipId, false, bus, params)
                : audioManager.PlayVoice(request.path, false, bus, params);
            if (oneShot != 0) {
                source.m_activeOneShots.push_back({oneShot, request.volumeScale});
                TrackVoice(id, oneShot, true);
                if (source.m_isPaused) {
                    audioManager.PauseVoice(oneShot);
                }
            }
        }
        // 上限による拒否・起動失敗でも要求が握っていた参照を返す。
        if (request.clipId != 0) {
            audioManager.ReleaseClip(request.clipId);
        }
    }
    source.m_pendingOneShots.clear();
}

/// @brief 1 つの AudioSource について、要求の適用・再生の開始・効果の反映を行う。
void AudioSystem::Frame::UpdateSource(EntityID id, AudioSourceComponent& source, GameObject& sourceObject)
{
    Transform& transform = sourceObject.transform;
    if (!PrepareSource(id, source, sourceObject)) {
        return;
    }
    FadeLowPass(source);
    const math::Vector3 sourceVelocity = MeasureSourceVelocity(source, transform);

    ApplyTransportRequests(id, source);
    const audio::BusIndex bus = audioManager.FindBus(source.busName);
    audio::AudioManager::PlayParams params;
    params.priority = source.priority;
    params.streaming = source.streaming;
    StartPendingPlayback(id, source, bus, params);

    // 現在のボイスと OneShot へ、音源ごとの効果を反映する。
    const SourceEffects effects = EvaluateEffects(&sourceObject, transform);
    StartOneShots(id, source, bus, params);

    for (const auto& voice : source.m_activeOneShots) {
        ApplyVoiceParameters(voice.voiceId, source, transform, effects, sourceVelocity, voice.volumeScale);
    }
    ApplyVoiceParameters(source.m_voiceId, source, transform, effects, sourceVelocity);
}

void AudioSystem::Frame::UpdateSources()
{
    // AudioSource ごとに、ボイスの状態の整理・有効状態の確認・ドップラー用の速度の算出を行う。
    for (EntityID id : ctx.scene.GetEntities<AudioSourceComponent>()) {
        auto* sourcePointer = ctx.scene.GetComponent<AudioSourceComponent>(id);
        GameObject* sourceObject = ctx.scene.GetGameObject(id);
        if (!sourcePointer || !sourceObject) {
            continue;
        }
        UpdateSource(id, *sourcePointer, *sourceObject);
    }
}

void AudioSystem::Frame::PlayPositional()
{
    // AudioSource を持たない使い捨て再生 (PlayAtPoint)。
    // 減衰とパンは一度だけ焼き込むので、鳴っている間に音像は動かない。
    for (auto& request : audioManager.TakePositional()) {
        audio::AudioManager::PlayParams params;
        params.priority = request.priority;
        const uint32_t voiceId = request.clip != 0
            ? audioManager.PlayClipVoice(request.clip, false, request.bus, params)
            : audioManager.PlayVoice(request.path, false, request.bus, params);
        if (request.clip != 0) {
            audioManager.ReleaseClip(request.clip);
        }
        if (voiceId == 0) {
            continue;
        }

        const SpatialResult spatial = Spatialize({ request.x, request.y, request.z },
            {1.0f, request.minDistance, request.maxDistance, request.rolloff, request.airAbsorption});

        audioManager.SetVoiceVolume(
            voiceId, (std::max)(request.volume, 0.0f) * spatial.attenuation * listenerVolume);
        audioManager.SetVoicePan(voiceId, spatial.pan);
        audioManager.SetVoiceLowPass(voiceId, spatial.lowPass);
    }
}

void AudioSystem::Update(SystemContext& ctx)
{
    if (!ctx.audioManager) {
        return;
    }
    Frame frame(ctx, *ctx.audioManager, m_ownedVoices);
    frame.RetireVoices(m_sceneGeneration);
    frame.FindListener();
    frame.UpdateReverb();
    frame.UpdateSources();
    frame.PlayPositional();
}

} // namespace fbzz::scene
