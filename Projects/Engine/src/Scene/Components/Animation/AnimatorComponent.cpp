/// @file    AnimatorComponent.cpp
/// @brief   AnimatorComponent のうち、ヘッダーへ置くと依存が重くなる診断だけを実装する。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>

#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_set>

namespace fbzz::scene {

namespace {

/// @note 既に報告した (API, レイヤー名) の組。
/// @note 名前引きに失敗する呼び出しは «毎フレーム» 来る。SetLayerWeight を Update から流している
/// @note       Script が名前を間違えると、抑止が無ければログが毎フレーム埋まり、他の手掛かりごと
/// @note       流してしまうため覚える。同じ Controller を使う敵が 20 体いても原因は 1 つで、
/// @note       20 行出しても情報は増えないため、プロセス全体で 1 つに持つ。
std::mutex& ReportedMutex()
{
    static std::mutex mutex;
    return mutex;
}

std::unordered_set<std::string>& ReportedKeys()
{
    static std::unordered_set<std::string> keys;
    return keys;
}

} // namespace

const asset::AnimationClip& AnimatorComponent::ClipAt(std::size_t index) const
{
    static const asset::AnimationClip empty;
    if (!clips.empty()) {
        return index < clips.size() ? clips[index] : empty;
    }
    if (index >= sharedClips.size()) {
        return empty;
    }
    const auto& reference = sharedClips[index];
    if (const auto* clip = asset::AssetManager::Get(reference.clip)) {
        return *clip;
    }
    const auto* model = asset::AssetManager::Get(reference.model);
    return model && reference.modelClipIndex < model->clips.size()
        ? model->clips[reference.modelClipIndex] : empty;
}

bool AnimatorComponent::SetUpdateLod(bool enabledValue, float nearDistance, float farDistance, float midInterval, float farInterval)
{
    // 距離と間隔が有限であることを確認した後、それぞれの値域と順序を検証する。
    if (!std::isfinite(nearDistance) || !std::isfinite(farDistance) || !std::isfinite(midInterval)
        || !std::isfinite(farInterval)) {
        return false;
    }
    if (nearDistance < 0 || farDistance < nearDistance) {
        return false;
    }
    if (midInterval < 0 || farInterval < midInterval || farInterval > 1.0f) {
        return false;
    }

    poseLodEnabled = enabledValue;
    poseLodNearDistance = nearDistance;
    poseLodFarDistance = farDistance;
    poseLodMidInterval = midInterval;
    poseLodFarInterval = farInterval;
    poseUpdateElapsed = farInterval;
    return true;
}

void AnimatorComponent::Reflect(IReflector& r)
{
    r.Field("enabled",          enabled);
    r.Field("controllerPath",   controllerPath);
    r.Field("speed",            speed);
    r.Field("playing",          playing);
    r.Field("externalPose",     externalPose);
    r.Field("poseLodEnabled", poseLodEnabled);
    r.Field("boneBakeMode", boneBakeMode);
    r.Field("boneBakeSampleRate", boneBakeSampleRate);
    r.Field("boneBakeMinDistance", boneBakeMinDistance);
    r.Field("boneBakeRequireCpuBones", boneBakeRequireCpuBones);
    r.Field("poseLodNearDistance", poseLodNearDistance);
    r.Field("poseLodFarDistance", poseLodFarDistance);
    r.Field("poseLodMidInterval", poseLodMidInterval);
    r.Field("poseLodFarInterval", poseLodFarInterval);
    int mode = static_cast<int>(rootMotion.mode);
    int source = static_cast<int>(rootMotion.source);
    int poseMode = static_cast<int>(rootMotion.poseMode);
    r.Field("rootMotionMode", mode);
    r.Field("rootMotionSource", source);
    r.Field("rootMotionPoseMode", poseMode);
    rootMotion.mode = static_cast<RootMotionMode>(mode);
    rootMotion.source = static_cast<RootMotionSource>(source);
    rootMotion.poseMode = static_cast<RootMotionPoseMode>(poseMode);
    r.Field("rootMotionNodeName", rootMotion.nodeName);
    r.Field("rootMotionTarget",   rootMotion.targetPath);
    int applyXZ = static_cast<int>(rootMotion.applyXZ);
    int applyY = static_cast<int>(rootMotion.applyY);
    int applyRotation = static_cast<int>(rootMotion.applyRotation);
    r.Field("rootMotionApplyXZ", applyXZ);
    r.Field("rootMotionApplyY", applyY);
    r.Field("rootMotionApplyRotation", applyRotation);
    rootMotion.applyXZ = static_cast<RootMotionAxisOverride>(applyXZ);
    rootMotion.applyY = static_cast<RootMotionAxisOverride>(applyY);
    rootMotion.applyRotation = static_cast<RootMotionAxisOverride>(applyRotation);
    r.Field("rootMotionPositionScale", rootMotion.positionScale);
    r.Field("rootMotionRotationScale", rootMotion.rotationScale);
    r.Field("defaultStateName", defaultStateName);
}

void AnimatorComponent::SetFloat(std::string_view name, float v)
{
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Float)
            { p.floatValue = v; return; }
}

void AnimatorComponent::SetInt(std::string_view name, int v)
{
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Int)
            { p.intValue = v; return; }
}

void AnimatorComponent::SetBool(std::string_view name, bool v)
{
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Bool)
            { p.boolValue = v; return; }
}

void AnimatorComponent::SetTrigger(std::string_view name)
{
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Trigger)
            { p.boolValue = true; return; }
}

float AnimatorComponent::GetFloat(std::string_view name) const
{
    for (const auto& p : parameters)
        if (p.name == name && p.type == ParamType::Float) {
            return p.floatValue;
        }
    return 0.0f;
}

int AnimatorComponent::GetInt(std::string_view name) const
{
    for (const auto& p : parameters)
        if (p.name == name && p.type == ParamType::Int) {
            return p.intValue;
        }
    return 0;
}

bool AnimatorComponent::GetBool(std::string_view name) const
{
    for (const auto& p : parameters)
        if (p.name == name &&
            (p.type == ParamType::Bool || p.type == ParamType::Trigger)) {
            return p.boolValue;
        }
    return false;
}

void AnimatorComponent::SetLayerWeight(std::string_view layerName, float w)
{
    AnimationLayer* l = FindLayer(layerName);
    if (!l) { ReportUnknownAnimationLayer("SetLayerWeight", layerName, layers); return; }
    l->weight = std::clamp(w, 0.0f, MAX_LAYER_WEIGHT);
}

std::string AnimatorComponent::GetLayerState(std::string_view layerName) const
{
    const AnimationLayer* l = FindLayer(layerName);
    if (!l) {
        return {};
    }
    return l->runtime.currentStateName;
}

float AnimatorComponent::GetLayerNormalizedTime(std::string_view layerName) const
{
    const AnimationLayer* layer = FindLayer(layerName);
    if (!layer || layer->runtime.currentStateName.empty()) {
        return 0.0f;
    }

    const AnimationState* state = nullptr;
    for (const auto& candidate : layer->states) {
        if (candidate.name == layer->runtime.currentStateName) {
            state = &candidate;
            break;
        }
    }
    if (!state) {
        return 0.0f;
    }
    if (state->mode != AnimationStateMode::Clip) {
        return layer->runtime.blendDuration > 0.0f
            ? std::clamp(layer->runtime.stateTime / layer->runtime.blendDuration, 0.0f, 1.0f)
            : 0.0f;
    }

    const asset::AnimationClip* clip = nullptr;
    if (!state->sourcePath.empty()) {
        for (size_t i = 0; i < ClipCount(); ++i) {
            if (i >= clipSourcePaths.size() || clipSourcePaths[i] != state->sourcePath) {
                continue;
            }
            if (!clip) {
                clip = &ClipAt(i);
            }
            if (!state->clipName.empty() && ClipAt(i).name == state->clipName) {
                clip = &ClipAt(i);
                break;
            }
        }
    }
    if (!clip && !state->clipName.empty()) {
        for (const auto& candidate : Clips())
            if (candidate.name == state->clipName) {
                clip = &candidate;
                break;
            }
    }
    if (!clip && state->clipIndex >= 0 &&
        state->clipIndex < static_cast<int>(ClipCount())) {
        clip = &ClipAt(static_cast<size_t>(state->clipIndex));
    }
    if (!clip) {
        return 0.0f;
    }

    const float duration = static_cast<float>(clip->GetDurationSeconds());
    return duration > 0.0f
        ? std::clamp(layer->runtime.stateTime / duration, 0.0f, 1.0f)
        : 0.0f;
}

void AnimatorComponent::PlayLayerState(std::string_view layerName, std::string_view stateName)
{
    AnimationLayer* l = FindLayer(layerName);
    if (!l) { ReportUnknownAnimationLayer("PlayLayerState", layerName, layers); return; }
    // Controller 初回ロード前でも要求をランタイム状態へ保持する。Script は
    // AnimatorSystem より先に実行されるため、states がまだ空だと無言で消えうる。
    // ApplyAnimatorControllerAsset が同名 Layer の runtime を引き継ぎ、ロード後に実行する。
    if (stateName.empty()) {
        return;
    }
    l->runtime.currentStateName = std::string(stateName);
    l->runtime.stateTime   = 0.0f;
    l->runtime.blendToState.clear();
    l->runtime.blendWeight = 0.0f;
}

void AnimatorComponent::PlaySlot(std::string_view layerName,
                                 std::string_view sourcePath,
                                 std::string_view clipName,
                                 float fadeIn,
                                 float fadeOut,
                                 float slotSpeed,
                                 bool  slotLoop)
{
    AnimationLayer* l = FindLayer(layerName);
    if (!l) { ReportUnknownAnimationLayer("PlaySlot", layerName, layers); return; }
    l->slot.sourcePath      = std::string(sourcePath);
    l->slot.clipName        = std::string(clipName);
    l->slot.fadeInDuration  = (std::max)(fadeIn, 0.0f);
    l->slot.fadeOutDuration = (std::max)(fadeOut, 0.0f);
    l->slot.speed           = slotSpeed;
    l->slot.loop            = slotLoop;
    l->slot.time            = 0.0f;
    l->slot.stopping        = false;
    l->slot.active          = true;
}

void AnimatorComponent::StopSlot(std::string_view layerName, float fadeOut)
{
    AnimationLayer* l = FindLayer(layerName);
    if (!l) { ReportUnknownAnimationLayer("StopSlot", layerName, layers); return; }
    // 鳴っていない Slot を止めるのは通常の使い方であり、報告対象の異常ではない。
    if (!l->slot.active) {
        return;
    }
    if (fadeOut >= 0.0f) {
        l->slot.fadeOutDuration = fadeOut;
    }
    l->slot.stopping = true;
}

float AnimatorComponent::GetNormalizedTime() const
{
    return NormalizedTimeForState(currentStateName, stateTime);
}

float AnimatorComponent::GetBlendToNormalizedTime() const
{
    return NormalizedTimeForState(blendToState, blendToTime);
}

float AnimatorComponent::NormalizedTimeForState(const std::string& stateName, float time) const
{
    if (stateName.empty()) {
        return 0.0f;
    }
    const AnimationState* st = nullptr;
    for (const auto& s : states)
        if (s.name == stateName) { st = &s; break; }
    if (!st) {
        return 0.0f;
    }
    if (st->mode != AnimationStateMode::Clip) {
        return currentBlendDuration > 0.0f
            ? std::clamp(time / currentBlendDuration, 0.0f, 1.0f)
            : 0.0f;
    }
    // 再生側と同じく、名前の完全一致 → 大文字小文字無視部分一致 → index で解決する。
    const asset::AnimationClip* clip = nullptr;
    if (!st->sourcePath.empty()) {
        for (size_t i = 0; i < ClipCount(); ++i) {
            if (i >= clipSourcePaths.size() ||
                clipSourcePaths[i] != st->sourcePath) {
                continue;
            }
            if (!clip) {
                clip = &ClipAt(i);
            }
            if (!st->clipName.empty() && ClipAt(i).name == st->clipName) {
                clip = &ClipAt(i);
                break;
            }
        }
    }
    if (!clip && !st->clipName.empty()) {
        for (const auto& c : Clips())
            if (c.name == st->clipName) { clip = &c; break; }
    }
    if (!clip && !st->clipName.empty()) {
        auto toLower = [](std::string value) {
            for (char& ch : value) {
                ch = static_cast<char>(
                    std::tolower(static_cast<unsigned char>(ch)));
            }
            return value;
        };
        const std::string target = toLower(st->clipName);
        for (const auto& c : Clips())
            if (toLower(c.name).find(target) != std::string::npos)
                { clip = &c; break; }
    }
    if (!clip && st->clipIndex >= 0 &&
        st->clipIndex < static_cast<int>(ClipCount())) {
        clip = &ClipAt(static_cast<size_t>(st->clipIndex));
    }
    if (!clip) {
        return 0.0f;
    }
    const float dur = static_cast<float>(clip->GetDurationSeconds());
    return dur > 0.0f ? std::clamp(time / dur, 0.0f, 1.0f) : 0.0f;
}

void ReportUnknownAnimationLayer(const char* api,
                                 std::string_view layerName,
                                 const std::vector<AnimationLayer>& available)
{
    // レイヤーが 1 本も無いのは «名前の間違い» ではなく «まだ何も入っていない» で、
    // Controller の読み込みが済む前に Script が先に走った瞬間に起きる (Script は
    // AnimatorSystem より前に動く)。ここで鳴らすと、正しい名前を書いていても
    // 起動直後に必ず警告が出る。名前の取り違えは «候補があるのに一致しない» ときだけ
    // 判定できるので、空のときは黙る。
    if (available.empty()) {
        return;
    }

    const char* apiName = api ? api : "?";
    // string_view は終端されているとは限らないので、書式へ渡す前に必ず std::string にする。
    const std::string requested(layerName);

    {
        std::scoped_lock lock(ReportedMutex());
        if (!ReportedKeys().insert(std::string(apiName) + '|' + requested).second) {
            return;
        }
    }

    // 打ち間違いは «そのレイヤーが無い» ではなく «正しい名前が何か» を出さないと直せない。
    std::string names;
    for (const auto& layer : available) {
        if (!names.empty()) {
            names += ", ";
        }
        names += layer.name;
    }
    if (names.empty()) {
        names = "(none)";
    }

    FBZZ_LOG_WARN(
        "AnimatorComponent::%s: no layer named '%s' - the call did nothing. "
        "Layers on this Animator: %s",
        apiName, requested.c_str(), names.c_str());
}

} // namespace fbzz::scene
