/// @file    SequenceSystem.cpp
/// @brief   .sequence の評価 — 時刻で解き、開始時にスナップショットし、停止時に戻す
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Scene/Systems/Animation/SequenceSystem.hpp>
#include "AnimationClipHelpers.hpp"

#include <Engine/Asset/Animation/Clips/AnimationSampling.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Scene/Animation/AnimationPropertyBinding.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Animation/SequencePlayerComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptEvent.hpp>
#include <Engine/Scene/Systems/Audio/AudioSystem.hpp>
#include <Engine/Scene/Systems/Scripting/ScriptSystem.hpp>
#include <Engine/Scene/Systems/VFX/VFXSystem.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace fbzz::scene {
namespace {

/// @note 半開区間 (tPrev, t] の下端を、再生開始時に「時刻 0 のキーも入る」よう少しだけ下げる。
constexpr double kEventEpsilon = 1.0e-6;

/// @name バインディングの解決

GameObject* ResolveBinding(Scene& scene,
                           GameObject& owner,
                           const SequencePlayerComponent& player,
                           const asset::SequenceTrack& track)
{
    if (track.binding.empty()) {
        return nullptr;
    }
    // 予約キー。単体オブジェクトの演出をバインド無しで書ける。
    if (track.binding == "$self") {
        return &owner;
    }
    for (const auto& binding : player.bindings) {
        if (binding.key != track.binding) {
            continue;
        }
        return binding.target.IsAssigned() ? binding.target.Resolve(scene) : nullptr;
    }
    return nullptr;
}

/// @brief 解決できないキーは、そのトラックだけを黙らせて警告を 1 回出す。
/// @note 演出の一部が欠けても、全体を止めるより被害が小さい。
GameObject* ResolveTrackTarget(Scene& scene,
                               GameObject& owner,
                               const SequencePlayerComponent& player,
                               const asset::SequenceTrack& track,
                               SequenceTrackRuntime& runtime)
{
    GameObject* target = ResolveBinding(scene, owner, player, track);
    if (target && target->IsValid()) {
        runtime.target = target->GetID();
        return target;
    }
    if (!runtime.warnedUnresolved) {
        runtime.warnedUnresolved = true;
        FBZZ_LOG_WARN("SequenceSystem: target of binding '%s' not found "
                      "(track '%s' / player '%s')",
                      track.binding.c_str(), track.name.c_str(), owner.name.c_str());
    }
    runtime.target = EntityID::INVALID;
    return nullptr;
}

/// @name 変換

math::Vector3 DivideComponents(const math::Vector3& value, const math::Vector3& divisor)
{
    const auto safe = [](float a, float b) { return std::abs(b) > 1.0e-6f ? a / b : a; };
    return { safe(value.x, divisor.x), safe(value.y, divisor.y), safe(value.z, divisor.z) };
}

math::Vector3 MultiplyComponents(const math::Vector3& a, const math::Vector3& b)
{
    return { a.x * b.x, a.y * b.y, a.z * b.z };
}

/// @brief ワールド指定の姿勢を、親を考慮したローカル値へ落とす。
/// @note worldPosition へ直接書いても TransformLateUpdate が local から作り直すため、
/// @note 書いた値は同じフレームのうちに捨てられる。
void ApplyWorldPose(GameObject& target,
                    const math::Vector3& worldPosition,
                    const math::Quaternion& worldRotation,
                    bool hasPosition,
                    bool hasRotation)
{
    GameObject* parent = target.GetParent();
    if (!parent) {
        if (hasPosition) {
            target.transform.position = worldPosition;
        }
        if (hasRotation) {
            target.transform.rotation = worldRotation;
        }
        return;
    }
    const math::Quaternion inverseParent = parent->transform.worldRotation.Inverse();
    if (hasPosition) {
        const math::Vector3 delta = worldPosition - parent->transform.worldPosition;
        target.transform.position =
            DivideComponents(inverseParent * delta, parent->transform.worldScale);
    }
    if (hasRotation) {
        target.transform.rotation = inverseParent * worldRotation;
    }
}

void ApplyTransformTrack(const asset::SequenceTrack& track,
                         const SequenceTrackRuntime& runtime,
                         GameObject& target,
                         double t)
{
    const bool hasPosition = !track.positions.empty();
    const bool hasRotation = !track.rotations.empty();
    const bool hasScale    = !track.scales.empty();
    if (!hasPosition && !hasRotation && !hasScale) {
        return;
    }

    const math::Vector3 position =
        asset::SampleVectorKeys(track.positions, t, math::Vector3::ZERO, track.interp);
    const math::Quaternion rotation =
        asset::SampleQuaternionKeys(track.rotations, t, math::Quaternion::Identity(), track.interp);
    const math::Vector3 scale =
        asset::SampleVectorKeys(track.scales, t, math::Vector3::ONE, track.interp);

    switch (track.space) {
    case asset::SequenceTransformSpace::Local:
        if (hasPosition) {
            target.transform.position = position;
        }
        if (hasRotation) {
            target.transform.rotation = rotation;
        }
        if (hasScale) {
            target.transform.scale    = scale;
        }
        break;
    case asset::SequenceTransformSpace::World:
        ApplyWorldPose(target, position, rotation, hasPosition, hasRotation);
        if (hasScale) {
            target.transform.scale = scale;
        }
        break;
    case asset::SequenceTransformSpace::RelativeToStart:
        if (hasPosition) {
            target.transform.position = runtime.basePosition + position;
        }
        if (hasRotation) {
            target.transform.rotation = runtime.baseRotation * rotation;
        }
        if (hasScale) {
            target.transform.scale    = MultiplyComponents(runtime.scale, scale);
        }
        break;
    }
}

/// @name アニメーション



/// @brief このトラックが参照するクリップを Animator のロード対象へ加える。
/// @note LoadClips はステートから辿れるクリップしか読まない。演出専用のクリップはどの
/// @note ステートからも参照されないため、宣言しておかないと Slot が空振りする。
void RegisterClipSources(AnimatorComponent& animator, const asset::SequenceTrack& track)
{
    bool added = false;
    for (const auto& clip : track.animationClips) {
        if (clip.sourcePath.empty()) {
            continue;
        }
        const auto& sources = animator.externalClipSources;
        if (std::find(sources.begin(), sources.end(), clip.sourcePath) != sources.end()) {
            continue;
        }
        animator.externalClipSources.push_back(clip.sourcePath);
        added = true;
    }
    if (added) {
        animator.clipsLoaded = false;
    }
}

double ClipRegionEnd(const asset::SequenceTrack& track,
                     size_t index,
                     double clipLength,
                     double sequenceDuration)
{
    const auto& clip = track.animationClips[index];
    if (clip.duration > 0.0) {
        return clip.start + clip.duration;
    }
    if (index + 1 < track.animationClips.size()) {
        return track.animationClips[index + 1].start;
    }
    if (clipLength > 0.0) {
        const double speed = clip.speed != 0.0f ? std::abs(static_cast<double>(clip.speed)) : 1.0;
        return clip.start + (clipLength - clip.clipIn) / speed;
    }
    return sequenceDuration;
}

void ReleaseSlot(AnimatorComponent& animator,
                 const std::string& layerName,
                 SequenceTrackRuntime& runtime,
                 bool fadeOut)
{
    AnimationLayer* layer = animator.FindLayer(layerName);
    if (layer) {
        layer->slot.driven = false;
        if (fadeOut && layer->slot.active) {
            layer->slot.stopping = true;
        } else {
            layer->slot.active   = false;
            layer->slot.stopping = false;
            layer->slot.weight   = 0.0f;
        }
    }
    runtime.slotActive = false;
    runtime.activeClip = -1;
}

/// @note 時刻 t を含むクリップの区間。active が負なら該当なし。
struct ClipRegion {
    int    active = -1;   ///< 区間に入ったクリップの添字。無ければ -1。
    double start  = 0.0;  ///< 区間の開始 (秒)。
    double end    = 0.0;  ///< 区間の終了 (秒)。
    double length = 0.0;  ///< クリップ自身の長さ (秒)。
};

/// @note 現在の時刻を含むクリップの区間を探す。
ClipRegion FindClipRegion(AnimatorComponent& animator,
                          const asset::SequenceTrack& track,
                          double t,
                          double sequenceDuration)
{
    ClipRegion region;
    for (size_t i = 0; i < track.animationClips.size(); ++i) {
        const auto& clip = track.animationClips[i];
        const asset::AnimationClip* loaded =
            animation_clip_detail::FindClipBySource(animator, clip.sourcePath, clip.clipName);
        const double length = loaded ? loaded->GetDurationSeconds() : 0.0;
        const double end = ClipRegionEnd(track, i, length, sequenceDuration);
        if (t < clip.start || t >= end) {
            continue;
        }
        region.active = static_cast<int>(i);
        region.start  = clip.start;
        region.end    = end;
        region.length = length;
        break;
    }
    return region;
}

/// @note クリップが切り替わったときに、レイヤーのスロットへ設定を写す。
void SwitchSlotClip(AnimationLayer& layer,
                    SequenceTrackRuntime& runtime,
                    const asset::SequenceAnimationClip& clip,
                    int active)
{
    layer.slot.sourcePath      = clip.sourcePath;
    layer.slot.clipName        = clip.clipName;
    layer.slot.speed           = clip.speed;
    layer.slot.loop            = clip.loop;
    layer.slot.fadeInDuration  = clip.blendIn;
    layer.slot.fadeOutDuration = clip.blendOut;
    layer.slot.stopping        = false;
    layer.slot.active          = true;
    runtime.activeClip = active;
    runtime.slotActive = true;
}

/// @note 区間内の時刻から、クリップ内の時刻を求める。ループなら巻き戻し、そうでなければ端で止める。
double ClipLocalTime(const asset::SequenceAnimationClip& clip, double t, const ClipRegion& region)
{
    double local = (t - region.start) * static_cast<double>(clip.speed) + clip.clipIn;
    if (region.length > 0.0) {
        if (clip.loop) {
            local = std::fmod(local, region.length);
            if (local < 0.0) {
                local += region.length;
            }
        } else {
            local = std::clamp(local, 0.0, region.length);
        }
    }
    return local;
}

/// @note 区間の両端のフェードイン・フェードアウトから、スロットの重みを求める。
float ClipSlotWeight(const asset::SequenceAnimationClip& clip, double t, const ClipRegion& region)
{
    float weight = 1.0f;
    if (clip.blendIn > 0.0f) {
        weight = (std::min)(weight, static_cast<float>((t - region.start) / clip.blendIn));
    }
    if (clip.blendOut > 0.0f) {
        weight = (std::min)(weight, static_cast<float>((region.end - t) / clip.blendOut));
    }
    return std::clamp(weight, 0.0f, 1.0f);
}

void ApplyAnimationTrack(const asset::SequenceTrack& track,
                         SequenceTrackRuntime& runtime,
                         GameObject& target,
                         double t,
                         double sequenceDuration)
{
    AnimatorComponent* animator = target.GetComponent<AnimatorComponent>();
    if (!animator) {
        return;
    }
    RegisterClipSources(*animator, track);

    AnimationLayer* layer = animator->FindLayer(track.layerName);
    if (!layer) {
        if (!runtime.warnedContract) {
            runtime.warnedContract = true;
            // Base Layer は animator.layers に入らない。Slot はレイヤーごとの機構なので、
            // 演出でクリップを差し込むレイヤーは Controller 側に用意しておく必要がある。
            FBZZ_LOG_WARN("SequenceSystem: Animator has no layer '%s' "
                          "(track '%s')", track.layerName.c_str(), track.name.c_str());
        }
        return;
    }

    const ClipRegion region = FindClipRegion(*animator, track, t, sequenceDuration);

    // 区間に入っているクリップが無ければ、スロットを解放する。
    if (region.active < 0) {
        if (runtime.slotActive) {
            ReleaseSlot(*animator, track.layerName, runtime, false);
        }
        return;
    }

    const auto& clip = track.animationClips[static_cast<size_t>(region.active)];
    if (runtime.activeClip != region.active) {
        SwitchSlotClip(*layer, runtime, clip, region.active);
    }

    // 時刻とフェードは演出が持つ。Animator に進めさせない。
    layer->slot.driven = true;
    layer->slot.time   = static_cast<float>(ClipLocalTime(clip, t, region));
    layer->slot.weight = ClipSlotWeight(clip, t, region);
}

/// @name 音声

void PushOneShot(AudioSourceComponent& source, const asset::SequenceAudioClip& clip)
{
    if (source.m_pendingOneShots.size() >= AudioSourceComponent::MAX_PENDING_ONE_SHOTS) {
        return;
    }
    AudioSourceComponent::OneShotRequest request;
    request.path        = clip.clipPath;
    request.volumeScale = clip.volume;
    source.m_pendingOneShots.push_back(std::move(request));
}

/// @name スナップショットと復帰

/// @note 復帰に要るトラック情報を runtime へ写す。キーは持ち込まない (復帰には識別だけあればよい)。
void CaptureRestoreBinding(const asset::SequenceTrack& track, SequenceTrackRuntime& runtime)
{
    runtime.type          = track.type;
    runtime.restoreOnStop = track.restoreOnStop;
    runtime.layerName     = track.layerName;

    asset::PropertyAnimationTrack binding;
    binding.targetType    = track.property.targetType;
    binding.valueType     = track.property.valueType;
    binding.componentType = track.property.componentType;
    binding.propertyName  = track.property.propertyName;
    binding.materialSlot  = track.property.materialSlot;
    binding.meshIndex     = track.property.meshIndex;
    runtime.propertyBinding = std::move(binding);
}

void SnapshotTrack(const asset::SequenceTrack& track,
                   SequenceTrackRuntime& runtime,
                   GameObject* target)
{
    CaptureRestoreBinding(track, runtime);
    runtime.hasSnapshot = false;
    if (!target) {
        return;
    }

    switch (track.type) {
    case asset::SequenceTrackType::Transform:
        // SequenceSystem は AnimatorSystem より前に走るため、ボーンへ書いても
        // 同じフレームのうちに上書きされる。黙って効かないより言う。
        if (target->GetComponent<BoneComponent>() && !runtime.warnedContract) {
            runtime.warnedContract = true;
            FBZZ_LOG_WARN("SequenceSystem: TransformTrack '%s': target '%s' is a bone. "
                          "It has no effect because AnimatorSystem overwrites it in the same frame",
                          track.name.c_str(), target->name.c_str());
        }
        runtime.position     = target->transform.position;
        runtime.rotation     = target->transform.rotation;
        runtime.scale        = target->transform.scale;
        runtime.basePosition = target->transform.position;
        runtime.baseRotation = target->transform.rotation;
        runtime.hasSnapshot  = true;
        break;
    case asset::SequenceTrackType::Activation:
        runtime.active      = target->activeSelf();
        runtime.hasSnapshot = true;
        break;
    case asset::SequenceTrackType::Property:
        if (track.property.targetType == asset::AnimTargetType::MaterialProperty) {
            runtime.hadMaterialOverride =
                CaptureMaterialProperty(*target, track.property, runtime.materialValues);
        } else {
            const AnimationPropertySample sample =
                CaptureComponentProperty(*target, track.property);
            runtime.propertyFound = sample.found;
            runtime.propertyType  = sample.type;
            runtime.propertyInt   = sample.intValue;
            runtime.propertyBool  = sample.boolValue;
            for (int i = 0; i < 4; ++i) {
                runtime.propertyValue[i] = sample.floats[i];
            }
        }
        runtime.hasSnapshot = true;
        break;
    default:
        break;
    }
}

/// @note 復帰はアセットを一切見ない。runtime に撮ってある「元の値」と「戻す先」だけで完結する。
void RestoreTrack(SequenceTrackRuntime& runtime, GameObject* target)
{
    if (!target) {
        runtime.slotActive = false;
        runtime.loopingClip = -1;
        return;
    }

    switch (runtime.type) {
    case asset::SequenceTrackType::Animation:
        // 差し込んだクリップはフェードアウトさせる。切ると姿勢が 1 フレームで飛ぶ。
        if (auto* animator = target->GetComponent<AnimatorComponent>()) {
            ReleaseSlot(*animator, runtime.layerName, runtime, true);
        }
        break;
    case asset::SequenceTrackType::Transform:
        if (!runtime.restoreOnStop || !runtime.hasSnapshot) {
            break;
        }
        target->transform.position = runtime.position;
        target->transform.rotation = runtime.rotation;
        target->transform.scale    = runtime.scale;
        break;
    case asset::SequenceTrackType::Activation:
        if (!runtime.restoreOnStop || !runtime.hasSnapshot) {
            break;
        }
        target->SetActive(runtime.active);
        break;
    case asset::SequenceTrackType::Property: {
        if (!runtime.restoreOnStop || !runtime.hasSnapshot) {
            break;
        }
        if (runtime.propertyBinding.targetType == asset::AnimTargetType::MaterialProperty) {
            RestoreMaterialProperty(*target, runtime.propertyBinding,
                                    runtime.materialValues, runtime.hadMaterialOverride);
            break;
        }
        AnimationPropertySample sample;
        sample.found     = runtime.propertyFound;
        sample.type      = runtime.propertyType;
        sample.intValue  = runtime.propertyInt;
        sample.boolValue = runtime.propertyBool;
        for (int i = 0; i < 4; ++i) {
            sample.floats[i] = runtime.propertyValue[i];
        }
        RestoreComponentProperty(*target, runtime.propertyBinding, sample);
        break;
    }
    case asset::SequenceTrackType::Audio:
        // 鳴らしっぱなしのループだけは責任があるので止める。
        // 一度鳴った one-shot は戻せない出来事なので何もしない。
        if (runtime.loopingClip >= 0) {
            if (auto* source = target->GetComponent<AudioSourceComponent>()) {
                source->m_pendingStop = true;
                source->m_pendingPlay = false;
            }
            runtime.loopingClip = -1;
        }
        break;
    case asset::SequenceTrackType::VFX:
        if (auto* vfx = target->GetComponent<VFXComponent>()) {
            vfx->Stop();
            vfx->editorScrubTime = -1.0f;
        }
        break;
    case asset::SequenceTrackType::Event:
        break;
    }
}

/// @name イベント配送

void DispatchSequenceEvent(GameObject* target,
                           const asset::SequenceEventKey& key,
                           double t,
                           const std::string& sequenceName)
{
    if (target) {
        // 無効な GameObject・無効なスクリプトには配らない (Update と同じ規則)。
        if (!target->activeInHierarchy()) {
            return;
        }
        const SequenceEventInfo info{
            key.name.c_str(), key.intParam, key.floatParam,
            static_cast<float>(t), sequenceName.c_str() };
        if (ScriptComponent* scripts = target->GetComponent<ScriptComponent>())
            for (auto& entry : scripts->scripts)
                if (entry.script && entry.script->enabled) {
                    entry.script->ExecuteProfiledCallback(&Script::OnSequenceEvent, info, ScriptCallbackKind::SEQUENCE_EVENT, "OnSequenceEvent");
                }
        return;
    }
    const SequenceEvent event{
        key.name.c_str(), key.intParam, key.floatParam,
        static_cast<float>(t), sequenceName.c_str() };
    ScriptEventBus::PublishRaw(SequenceEvent::EVENT_NAME, &event);
}

void DispatchSequenceFinished(GameObject& owner, const std::string& sequenceName)
{
    if (!owner.activeInHierarchy()) {
        return;
    }
    if (ScriptComponent* scripts = owner.GetComponent<ScriptComponent>())
        for (auto& entry : scripts->scripts)
            if (entry.script && entry.script->enabled) {
                entry.script->ExecuteProfiledCallback(&Script::OnSequenceFinished,
                                              sequenceName.c_str(), ScriptCallbackKind::SEQUENCE_FINISHED, "OnSequenceFinished");
            }
}

/// @name 1 プレイヤー分の評価

struct PlayerContext {
    Scene&                       scene;
    GameObject&                  owner;
    SequencePlayerComponent&     player;
    const asset::SequenceAsset&  sequence;
    double                       duration = 0.0;
    std::string                  displayName;
    std::uint64_t                frameCount = 0; ///< 評価中のフレーム番号 (SystemContext::frameCount)。VFX スクラブの鮮度に使う。
};

GameObject* TrackTarget(PlayerContext& pc, size_t index)
{
    const asset::SequenceTrack& track = pc.sequence.tracks[index];
    SequenceTrackRuntime& runtime = pc.player.trackRuntime[index];
    if (track.binding.empty()) {
        return nullptr;
    }
    // 世代まで見る。破棄されたスロットが再利用されると、同じ index が別の
    // GameObject を指したまま「有効」になり、無関係なオブジェクトを動かす。
    if (runtime.target.IsValid() && pc.scene.IsValid(runtime.target)) {
        if (GameObject* cached = pc.scene.GetGameObject(runtime.target)) {
            return cached;
        }
    }
    return ResolveTrackTarget(pc.scene, pc.owner, pc.player, track, runtime);
}

/// @note 連続トラック (t だけの関数) を解く。
void EvaluateContinuous(PlayerContext& pc, double t, bool scrubbing)
{
    for (size_t i = 0; i < pc.sequence.tracks.size(); ++i) {
        const asset::SequenceTrack& track = pc.sequence.tracks[i];
        if (track.muted) {
            continue;
        }
        SequenceTrackRuntime& runtime = pc.player.trackRuntime[i];
        GameObject* target = TrackTarget(pc, i);
        if (!target) {
            continue;
        }

        switch (track.type) {
        case asset::SequenceTrackType::Transform:
            ApplyTransformTrack(track, runtime, *target, t);
            break;
        case asset::SequenceTrackType::Animation:
            ApplyAnimationTrack(track, runtime, *target, t, pc.duration);
            break;
        case asset::SequenceTrackType::Property:
            if (track.property.targetType == asset::AnimTargetType::MaterialProperty) {
                ApplyMaterialProperty(*target, track.property, t);
            }
            else {
                ApplyComponentProperty(*target, track.property, t);
            }
            break;
        case asset::SequenceTrackType::Activation: {
            // 状態なので tPrev を見ない。区間に入っていれば表示、外れていれば非表示。
            bool inside = false;
            for (const auto& range : track.ranges) {
                if (t >= range.start && t < range.end) {
                    inside = true;
                    break;
                }
            }
            if (target->activeSelf() != inside) {
                target->SetActive(inside);
            }
            break;
        }
        case asset::SequenceTrackType::VFX:
            // スクラブ中も絵を出したいので、区間内なら決定論スクラブへ書く。
            if (!scrubbing) {
                break;
            }
            if (auto* vfx = target->GetComponent<VFXComponent>()) {
                bool inside = false;
                for (const auto& clip : track.vfxClips) {
                    const double end = clip.end > 0.0 ? clip.end : pc.duration;
                    if (t < clip.start || t >= end) {
                        continue;
                    }
                    vfx->editorScrubTime = static_cast<float>(t - clip.start);
                    // VFXSystem は «書き込みが途絶えたスクラブ» を手放すため、
                    // 時刻と一緒に鮮度も更新しないと 2 フレームで通常再生へ戻る。
                    vfx->editorScrubFrame = pc.frameCount;
                    inside = true;
                    break;
                }
                if (!inside) {
                    vfx->editorScrubTime = -1.0f;
                }
            }
            break;
        case asset::SequenceTrackType::Audio:
        case asset::SequenceTrackType::Event:
            break;
        }
    }
}

/// @note イベントトラック: 区間 (from, to] にあるキーを全部発火する。
void FireEventTrack(PlayerContext& pc, size_t index, const asset::SequenceTrack& track,
                    double from, double to)
{
    GameObject* target = track.binding.empty() ? nullptr : TrackTarget(pc, index);
    if (!track.binding.empty() && !target) {
        return;
    }
    // 1 フレームで複数キーをまたいだら全部発火する。落ちたフレームで
    // 「戻す合図」だけが消えると、操作が返ってこない形で壊れる。
    for (const auto& key : track.eventKeys) {
        if (key.time <= from || key.time > to) {
            continue;
        }
        DispatchSequenceEvent(target, key, key.time, pc.displayName);
    }
}

/// @note 音声クリップの開始で再生を始める。ループするクリップは再生要求を立て、そうでなければワンショットを積む。
void StartAudioClip(AudioSourceComponent& source, SequenceTrackRuntime& runtime,
                    const asset::SequenceAudioClip& clip, size_t clipIndex)
{
    if (!clip.bus.empty()) {
        source.busName = clip.bus;
    }
    if (!clip.loop) {
        PushOneShot(source, clip);
        return;
    }
    source.clipPath      = clip.clipPath;
    source.volume        = clip.volume;
    source.enabled       = true;
    source.m_pendingPlay = true;
    source.m_pendingStop = false;
    runtime.loopingClip  = static_cast<int>(clipIndex);
}

/// @note 音声トラック: クリップの開始で再生を始め、ループするクリップは終了時刻で止める。
void FireAudioTrack(PlayerContext& pc, size_t index, const asset::SequenceTrack& track,
                    double from, double to)
{
    GameObject* target = TrackTarget(pc, index);
    auto* source = target ? target->GetComponent<AudioSourceComponent>() : nullptr;
    if (!source) {
        return;
    }
    SequenceTrackRuntime& runtime = pc.player.trackRuntime[index];
    for (size_t clipIndex = 0; clipIndex < track.audioClips.size(); ++clipIndex) {
        const auto& clip = track.audioClips[clipIndex];
        if (clip.start > from && clip.start <= to) {
            StartAudioClip(*source, runtime, clip, clipIndex);
        }
        if (clip.loop && clip.end > 0.0 && clip.end > from && clip.end <= to &&
            runtime.loopingClip == static_cast<int>(clipIndex)) {
            source->m_pendingStop = true;
            source->m_pendingPlay = false;
            runtime.loopingClip   = -1;
        }
    }
}

/// @note VFX トラック: クリップの開始で再開 (または最初から再生) し、終了時刻で停止する。
void FireVfxTrack(PlayerContext& pc, size_t index, const asset::SequenceTrack& track,
                  double from, double to)
{
    GameObject* target = TrackTarget(pc, index);
    auto* vfx = target ? target->GetComponent<VFXComponent>() : nullptr;
    if (!vfx) {
        return;
    }
    for (const auto& clip : track.vfxClips) {
        if (clip.start > from && clip.start <= to) {
            vfx->editorScrubTime = -1.0f;
            if (clip.restart) {
                vfx->Restart();
            }
            else {
                vfx->Resume();
            }
        }
        if (clip.end > 0.0 && clip.end > from && clip.end <= to) {
            vfx->Stop();
        }
    }
}

/// @note 離散トラックを半開区間 (from, to] で発火する。
void EvaluateDiscrete(PlayerContext& pc, double from, double to)
{
    if (to <= from) {
        return;
    }

    // 時間 (from, to] の間に開始・終了を迎えた離散的なキー (イベント・音声・VFX) を発火する。
    // 連続値の補間とは別に、フレームの境目をまたいだキーを取りこぼさないよう区間で判定する。
    for (size_t i = 0; i < pc.sequence.tracks.size(); ++i) {
        const asset::SequenceTrack& track = pc.sequence.tracks[i];
        if (track.muted) {
            continue;
        }
        switch (track.type) {
        case asset::SequenceTrackType::Event:
            FireEventTrack(pc, i, track, from, to);
            break;
        case asset::SequenceTrackType::Audio:
            FireAudioTrack(pc, i, track, from, to);
            break;
        case asset::SequenceTrackType::VFX:
            FireVfxTrack(pc, i, track, from, to);
            break;
        default:
            break;
        }
    }
}

void SnapshotAll(PlayerContext& pc)
{
    for (size_t i = 0; i < pc.sequence.tracks.size(); ++i) {
        SequenceTrackRuntime& runtime = pc.player.trackRuntime[i];
        runtime.target           = EntityID::INVALID;
        runtime.warnedUnresolved = false;
        runtime.warnedContract   = false;
        runtime.activeClip       = -1;
        runtime.slotActive       = false;
        runtime.loopingClip      = -1;
        SnapshotTrack(pc.sequence.tracks[i], runtime, TrackTarget(pc, i));
    }
}

/// @note アセットを引数に取らない。差し替わった後でも触ったものを戻せる唯一の形。
void RestoreAll(Scene& scene, SequencePlayerComponent& player)
{
    for (auto& runtime : player.trackRuntime) {
        GameObject* target = (runtime.target.IsValid() && scene.IsValid(runtime.target))
            ? scene.GetGameObject(runtime.target)
            : nullptr;
        RestoreTrack(runtime, target);
    }
}

void StopPlayback(PlayerContext& pc)
{
    RestoreAll(pc.scene, pc.player);
    pc.player.playing  = false;
    pc.player.paused   = false;
    pc.player.time     = 0.0;
    pc.player.timePrev = 0.0;
}

void BeginPlayback(PlayerContext& pc)
{
    // 前の再生が残っていたら、まず元へ戻してから撮り直す。
    if (pc.player.playing) {
        RestoreAll(pc.scene, pc.player);
    }
    SnapshotAll(pc);
    pc.player.playing  = true;
    pc.player.paused   = false;
    pc.player.time     = 0.0;
    // 時刻 0 に置いたキーを (timePrev, t] へ含める。
    pc.player.timePrev = -kEventEpsilon;
}

/// @note 再生するシーケンス資産を決める。編集中の中身が正本で、無ければディスクの .sequence を引く。
/// パスも中身も無ければ、触ったものが残っていれば戻して nullptr を返す。
const asset::SequenceAsset* ResolveSequenceAsset(Scene& scene, SequencePlayerComponent& player)
{
    if (const asset::SequenceAsset* authoring = player.authoringSequence.get()) {
        return authoring;
    }
    if (player.sequencePath.empty()) {
        // パスも編集中の中身も無い。触ったものが残っていれば戻す。
        if (player.appliedSequence) {
            RestoreAll(scene, player);
            player.trackRuntime.clear();
            player.appliedSequence = nullptr;
            player.playing = false;
            player.editorSnapshot = false;
        }
        return nullptr;
    }
    const auto handle = asset::AssetManager::Load<asset::SequenceAsset>(player.sequencePath);
    return asset::AssetManager::Get<asset::SequenceAsset>(handle);
}

/// @note 参照先が入れ替わったら、まず「前の演出が触ったもの」を戻してから撮り直す。復帰は
/// アセットを見ないので差し替え後でも正しく戻せる。世代の比較は再生中には効かせない
/// (アセット世代は無関係な .mat の再読込でも進み、再生中に畳むとシェーダーを 1 枚
/// 直しただけで演出が途中で止まる。世代は「編集中の取りこぼし防止」に限る)。
void ResyncAppliedSequence(Scene& scene,
                           SequencePlayerComponent& player,
                           const asset::SequenceAsset& sequence,
                           int assetGeneration)
{
    const bool sequenceChanged =
        player.appliedSequence != static_cast<const void*>(&sequence) ||
        player.appliedAuthoringRevision != player.authoringRevision ||
        player.trackRuntime.size() != sequence.tracks.size() ||
        (!player.playing && player.appliedAssetGeneration != assetGeneration);
    if (!sequenceChanged) {
        return;
    }
    RestoreAll(scene, player);
    player.trackRuntime.assign(sequence.tracks.size(), SequenceTrackRuntime{});
    player.appliedSequence          = &sequence;
    player.appliedAuthoringRevision = player.authoringRevision;
    player.appliedAssetGeneration   = assetGeneration;
    player.playing        = false;
    player.editorSnapshot = false;
}

/// @note 編集中 (Play していない) の表示。スクラブ位置があればその時刻の絵を出し、無ければ元へ戻す。
void UpdateEditorPreview(PlayerContext& pc)
{
    SequencePlayerComponent& player = pc.player;
    player.awakeHandled = false;
    player.pendingPlay  = false;
    player.pendingStop  = false;
    if (player.editorScrubTime >= 0.0f) {
        // スクラブは「見るだけ」。撮り直しは 1 回きりにする。毎フレーム撮り直すと、
        // 2 フレーム目のスナップショットが「演出が書き替えた後の姿勢」になり、
        // 編集中のシーンが戻せなくなる。
        if (!player.editorSnapshot) {
            SnapshotAll(pc);
            player.editorSnapshot = true;
        }
        const double t = std::clamp(static_cast<double>(player.editorScrubTime),
                                    0.0, pc.duration);
        EvaluateContinuous(pc, t, true);
        player.time = t;
    } else if (player.editorSnapshot) {
        RestoreAll(pc.scene, pc.player);
        player.editorSnapshot = false;
        player.time = 0.0;
    }
}

/// @note Play セッション中の再生・停止・シーク要求を、この順で処理する。
void HandlePlayRequests(PlayerContext& pc)
{
    SequencePlayerComponent& player = pc.player;
    if (!player.awakeHandled) {
        player.awakeHandled = true;
        if (player.playOnAwake) {
            player.pendingPlay = true;
        }
    }

    if (player.pendingStop) {
        player.pendingStop = false;
        if (player.playing) {
            StopPlayback(pc);
        }
    }
    if (player.pendingPlay) {
        player.pendingPlay = false;
        BeginPlayback(pc);
    }
    if (player.pendingSeek >= 0.0) {
        // シークは「その時刻の絵」だけを出す。跨いだ合図は発火しない。
        player.time     = std::clamp(player.pendingSeek, 0.0, pc.duration);
        player.timePrev = player.time;
        player.pendingSeek = -1.0;
    }
}

/// @note 時間を進めた結果。
struct PlaybackStep {
    double t        = 0.0;    ///< 進めた後の時刻。
    bool   wrapped  = false;  ///< ループで終端を越えたか。
    bool   finished = false;  ///< Once で終端に達したか。
};

/// @note 時刻に delta を足し、ラップモードに従って範囲内へ収める。
PlaybackStep StepPlaybackTime(double time,
                              double delta,
                              double duration,
                              asset::SequenceWrapMode wrapMode)
{
    PlaybackStep step;
    step.t = time + delta;
    if (duration <= 0.0) {
        step.t = 0.0;
    } else if (wrapMode == asset::SequenceWrapMode::Loop) {
        if (step.t >= duration) {
            step.wrapped = true;
            step.t = std::fmod(step.t, duration);
        } else if (step.t < 0.0) {
            step.t = std::fmod(step.t, duration) + duration;
        }
    } else if (step.t >= duration) {
        step.t = duration;
        step.finished = wrapMode == asset::SequenceWrapMode::Once;
    } else if (step.t < 0.0) {
        step.t = 0.0;
    }
    return step;
}

/// @note 時間を delta 進め、連続値の評価と、跨いだ離散キーの発火を行う。終端に達した Once は停止する。
void AdvancePlayback(PlayerContext& pc, double delta, asset::SequenceWrapMode wrapMode)
{
    SequencePlayerComponent& player = pc.player;
    const double from = player.timePrev;
    const PlaybackStep step = StepPlaybackTime(player.time, delta, pc.duration, wrapMode);
    const double t = step.t;

    player.time = t;
    EvaluateContinuous(pc, t, false);

    // 逆再生・巻き戻しでは離散トラックを発火しない (合図は巻き戻せない)。
    if (step.wrapped) {
        EvaluateDiscrete(pc, from, pc.duration);
        EvaluateDiscrete(pc, -kEventEpsilon, t);
        player.timePrev = t;
    } else if (t > from) {
        EvaluateDiscrete(pc, from, t);
        player.timePrev = t;
    } else {
        player.timePrev = t;
    }

    if (step.finished) {
        StopPlayback(pc);
        DispatchSequenceFinished(pc.owner, pc.displayName);
    }
}

void UpdatePlayer(SystemContext& ctx, GameObject& owner, SequencePlayerComponent& player)
{
    const int assetGeneration = asset::AssetManager::GetAssetGeneration();
    const asset::SequenceAsset* sequence = ResolveSequenceAsset(ctx.scene, player);
    if (!sequence) {
        return;
    }
    ResyncAppliedSequence(ctx.scene, player, *sequence, assetGeneration);

    PlayerContext pc{ ctx.scene, owner, player, *sequence,
                      sequence->GetDurationSeconds(),
                      sequence->name.empty() ? player.sequencePath : sequence->name,
                      ctx.frameCount };

    if (!ctx.playing) {
        UpdateEditorPreview(pc);
        return;
    }

    HandlePlayRequests(pc);
    if (!player.playing) {
        return;
    }

    if (player.paused || !ctx.simulating) {
        // 止まっている間も絵は保つ。他のシステムが上書きした姿勢を毎フレーム引き戻す。
        EvaluateContinuous(pc, player.time, false);
        return;
    }

    const asset::SequenceWrapMode wrapMode =
        player.overrideAssetSettings ? player.wrapMode : sequence->wrapMode;
    const asset::SequenceTimeMode timeMode =
        player.overrideAssetSettings ? player.timeMode : sequence->timeMode;

    // Unscaled は「止まっている画面の上で進めたい」演出専用。
    // シーケンスから timeScale は書かない — 書き手を 2 つにすると、どちらが最後に
    // 書いたかで結果が決まる。スローをかけるのは TimeManager 側の仕事。
    const float rawDt = timeMode == asset::SequenceTimeMode::Unscaled
        ? ctx.unscaledDeltaTime
        : ctx.dt;
    const double delta = static_cast<double>(rawDt) * static_cast<double>(player.speed);
    AdvancePlayback(pc, delta, wrapMode);
}

} // namespace

ComponentAccess SequenceSystem::GetAccess() const
{
    // 触る先はアセットが決めるため静的には宣言できない。PropertyTrack は任意の
    // コンポーネントへ Reflect 経由で書くため、書き込み型を並べ切れない以上、
    // 並列バッチから外すのが正しい。
    return ComponentAccess{}.Unrestricted();
}

OrderingHints SequenceSystem::GetOrder() const
{
    return OrderingHints{}
        .After<LateScriptSystem>()
        .Before<VFXSystem>()
        .Before<AudioSystem>();
}

void SequenceSystem::Update(SystemContext& ctx)
{
    // EventTrack の配送はスクリプトを呼び、その中で GameObject が増減しうる。
    // ComponentArray の span を握ったまま回すと、途中で無効化された領域を読む。
    const auto entities = ctx.scene.GetEntities<SequencePlayerComponent>();
    if (entities.empty()) {
        return;
    }
    std::vector<EntityID> owners(entities.begin(), entities.end());

    for (const EntityID id : owners) {
        GameObject* owner = ctx.scene.GetGameObject(id);
        // 親ごと無効化されたプレイヤーは止める (activeInHierarchy で判定する)。回し続けると対象の表示・音・VFX を裏で切り替え続ける。
        if (!owner || !owner->activeInHierarchy()) {
            continue;
        }
        auto* player = ctx.scene.GetComponent<SequencePlayerComponent>(id);
        if (!player || !player->enabled) {
            continue;
        }
        UpdatePlayer(ctx, *owner, *player);
    }
}

} // namespace fbzz::scene
