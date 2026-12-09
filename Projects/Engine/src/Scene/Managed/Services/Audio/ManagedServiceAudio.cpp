/// @file    ManagedServiceAudio.cpp
/// @brief   音声操作、合成パケット、クリップとループの解放。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "ManagedServiceAudio.hpp"
#include "ManagedAudioSourceServices.hpp"
#include "../ManagedServiceSelectors.hpp"

#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Audio/ScriptAudioProxy.hpp>
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <span>

namespace fbzz::scene::managed_detail {

namespace {

/// @note 下位 32 ビットはシード、上位 32 ビットはサンプルレート [Hz]。
bool DecodeSpec(std::span<const float> values, int64_t integer, audio::SynthSpec& spec)
{
    if (values.size() < 19 || values[0] < 0 || values[0] > 4 || std::floor(values[0]) != values[0]) {
        return false;
    }
    spec.wave = static_cast<audio::SynthWave>(static_cast<uint32_t>(values[0]));
    spec.attack = values[1];
    spec.sustain = values[2];
    spec.decay = values[3];
    spec.punch = values[4];
    spec.startFrequency = values[5];
    spec.minFrequency = values[6];
    spec.slide = values[7];
    spec.vibratoDepth = values[8];
    spec.vibratoRate = values[9];
    spec.dutyCycle = values[10];
    spec.dutySweep = values[11];
    spec.lowPassCutoff = values[12];
    spec.lowPassSweep = values[13];
    spec.highPassCutoff = values[14];
    spec.bitCrush = values[15];
    spec.repeatRate = values[16];
    spec.arpeggioMod = values[17];
    spec.amplitude = values[18];
    const uint64_t packed = std::bit_cast<uint64_t>(integer);
    spec.seed = static_cast<uint32_t>(packed);
    spec.sampleRate = static_cast<uint32_t>(packed >> 32);
    return true;
}
void EncodeSpec(const audio::SynthSpec& spec, ManagedServiceResult& result)
{
    result.values = {static_cast<float>(spec.wave), spec.attack, spec.sustain, spec.decay, spec.punch, spec.startFrequency, spec.minFrequency, spec.slide, spec.vibratoDepth, spec.vibratoRate, spec.dutyCycle, spec.dutySweep, spec.lowPassCutoff, spec.lowPassSweep, spec.highPassCutoff, spec.bitCrush, spec.repeatRate, spec.arpeggioMod, spec.amplitude};
    result.integer = std::bit_cast<int64_t>((static_cast<uint64_t>(spec.sampleRate) << 32) | spec.seed);
}

}

bool IsAudioSourceSelector(uint32_t selectorNumber)
{
    switch (static_cast<AudioSelector>(selectorNumber)) {
    case AudioSelector::PLAY:
    case AudioSelector::STOP:
    case AudioSelector::PAUSE:
    case AudioSelector::RESUME:
    case AudioSelector::IS_PLAYING:
    case AudioSelector::GET_VOLUME:
    case AudioSelector::GET_PITCH:
    case AudioSelector::GET_LOOP:
    case AudioSelector::IS_PAUSED:
    case AudioSelector::GET_SPATIAL_BLEND:
    case AudioSelector::GET_BUS:
    case AudioSelector::PLAY_PATH:
    case AudioSelector::SET_VOLUME:
    case AudioSelector::SET_LOOP:
    case AudioSelector::SET_PITCH:
    case AudioSelector::SET_SPATIAL_BLEND:
    case AudioSelector::SET_3D_DISTANCES:
    case AudioSelector::PLAY_ONE_SHOT:
    case AudioSelector::FADE_TO:
    case AudioSelector::FADE_OUT_AND_STOP:
    case AudioSelector::SET_BUS:
    case AudioSelector::PLAY_CLIP:
    case AudioSelector::PLAY_CLIP_AS_SOURCE:
    case AudioSelector::PLAY_SYNTH_SPEC:
    case AudioSelector::PLAY_SYNTH_PRESET:
        return true;
    default:
        return false;
    }
}

ManagedBridgeStatus ManagedServiceAudio::RunAdvanced(Scene& scene, Script& caller, Script& view, GameObject& target,
    const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    // 関連オブジェクトは受け付けない。
    if (arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto selector = static_cast<AudioSelector>(request.index);
    // 読み取りか書き込みかは契約の属性表で決める。この関数に届く selector は全て宣言済み。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const bool readOnly = info->access == ManagedSelectorAccess::READ;
    if (request.flags != (readOnly ? 1u : 0u)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint64_t sceneId = scene.GetRenderSceneGeneration();
    const auto clipRecord = m_clips.find(integer);
    const auto loopRecord = m_loops.find(integer);
    const auto owned = [&](const auto& record) {
        return record.generation == request.generation && record.owner == request.ownerId && record.scene == sceneId;
    };
    const auto requireClip = [&]() { return integer > 0 && clipRecord != m_clips.end() && owned(clipRecord->second); };
    const auto requireLoop = [&]() { return integer > 0 && loopRecord != m_loops.end() && owned(loopRecord->second); };
    audio::SynthSpec spec;
    // integer の下位 32 ビットがシード、上位 32 ビットがプリセット番号 (spec を渡す selector ではサンプルレート)。
    const uint64_t packed = std::bit_cast<uint64_t>(integer);
    const uint32_t seed = static_cast<uint32_t>(packed);
    const uint32_t preset = static_cast<uint32_t>(packed >> 32);
    // Spec の生成・変更・読み込み・合成を処理する。
    switch (selector) {
    case AudioSelector::MAKE_SPEC:
        if (!values.empty() || !text.empty() || preset > 6) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        EncodeSpec(ScriptProxyFor<ScriptAudioProxy>(view).MakeSpec(static_cast<audio::SynthPreset>(preset), seed), output);
        return ManagedBridgeStatus::OK;
    case AudioSelector::MUTATE_SPEC: {
        if (values.size() != 20 || text.size() != 1 || values[19] < 0 || values[19] > 1 || !DecodeSpec(values, integer, spec)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        uint32_t mutationSeed = 0;
        const auto parsed = std::from_chars(text[0].data(), text[0].data() + text[0].size(), mutationSeed);
        if (parsed.ec != std::errc{} || parsed.ptr != text[0].data() + text[0].size()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        EncodeSpec(ScriptProxyFor<ScriptAudioProxy>(view).MutateSpec(spec, values[19], mutationSeed), output);
        return ManagedBridgeStatus::OK;
    }
    case AudioSelector::LOAD_SPEC:
        if (!values.empty() || text.size() != 1 || integer) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (ScriptProxyFor<ScriptAudioProxy>(view).LoadSpec(text[0], spec)) {
            EncodeSpec(spec, output);
        }
        return ManagedBridgeStatus::OK;
    case AudioSelector::SYNTHESIZE_SPEC:
    case AudioSelector::SYNTHESIZE_PRESET: {
        const bool fromSpec = selector == AudioSelector::SYNTHESIZE_SPEC;
        if (!text.empty() || (fromSpec ? values.size() != 19 || !DecodeSpec(values, integer, spec) : !values.empty() || preset > 6)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (m_nextHandle == INT64_MAX) {
            return ManagedBridgeStatus::PENDING_LIMIT;
        }
        const SynthClip clip = fromSpec
            ? ScriptProxyFor<ScriptAudioProxy>(view).Synthesize(spec)
            : ScriptProxyFor<ScriptAudioProxy>(view).Synthesize(static_cast<audio::SynthPreset>(preset), seed);
        if (!clip.IsValid()) {
            return ManagedBridgeStatus::OK;
        }
        output.integer = m_nextHandle++;
        m_clips.emplace(output.integer, ClipRecord{request.generation, request.ownerId, sceneId, clip});
        return ManagedBridgeStatus::OK;
    }
    // クリップの解放と、クリップ・合成音の再生。
    case AudioSelector::RELEASE_CLIP:
        if (!values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!integer) {
            return ManagedBridgeStatus::OK;
        }
        if (!requireClip()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).ReleaseClip(clipRecord->second.clip);
        m_clips.erase(clipRecord);
        return ManagedBridgeStatus::OK;
    case AudioSelector::PLAY_CLIP:
    case AudioSelector::PLAY_CLIP_AS_SOURCE:
        if (!values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!requireClip()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (!target.GetComponent<AudioSourceComponent>()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (selector == AudioSelector::PLAY_CLIP) {
            ScriptProxyFor<ScriptAudioProxy>(view).PlayClip(clipRecord->second.clip);
        } else {
            ScriptProxyFor<ScriptAudioProxy>(view).PlayClipAsSource(clipRecord->second.clip);
        }
        return ManagedBridgeStatus::OK;
    case AudioSelector::PLAY_SYNTH_SPEC:
    case AudioSelector::PLAY_SYNTH_PRESET:
    case AudioSelector::PLAY_SYNTH_2D: {
        const bool is2D = selector == AudioSelector::PLAY_SYNTH_2D;
        const bool fromPreset = selector == AudioSelector::PLAY_SYNTH_PRESET;
        if ((is2D ? text.size() != 1 : !text.empty())
            || (fromPreset ? !values.empty() || preset > 6 : values.size() != 19 || !DecodeSpec(values, integer, spec))) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!is2D && !target.GetComponent<AudioSourceComponent>()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (selector == AudioSelector::PLAY_SYNTH_SPEC) {
            ScriptProxyFor<ScriptAudioProxy>(view).PlaySynth(spec);
        } else if (fromPreset) {
            ScriptProxyFor<ScriptAudioProxy>(view).PlaySynth(static_cast<audio::SynthPreset>(preset), seed);
        } else {
            ScriptProxyFor<ScriptAudioProxy>(view).PlaySynth2D(spec, text[0]);
        }
        return ManagedBridgeStatus::OK;
    }
    case AudioSelector::PLAY_CLIP_2D:
    case AudioSelector::PLAY_CLIP_AT_POINT: {
        const bool is2D = selector == AudioSelector::PLAY_CLIP_2D;
        if (is2D ? !values.empty() || text.size() != 1 : values.size() != 4 || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!requireClip()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (is2D) {
            ScriptProxyFor<ScriptAudioProxy>(view).PlayClip2D(clipRecord->second.clip, text[0]);
        } else {
            ScriptProxyFor<ScriptAudioProxy>(view).PlayClipAtPoint(clipRecord->second.clip, {values[0], values[1], values[2]}, values[3]);
        }
        return ManagedBridgeStatus::OK;
    }
    // ループ音の更新・停止・解放・有効確認。
    case AudioSelector::UPDATE_LOOP: {
        if (values.size() != 5 || text.size() != 3 || (integer && !requireLoop())) {
            return integer ? ManagedBridgeStatus::NOT_FOUND : ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (ScriptProxyFor<ScriptSceneProxy>(caller).Self() != &target) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        if (m_nextHandle == INT64_MAX || !std::isfinite(std::max(values[3], 0.0f) + 0.001f)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        AudioLoopSettings settings;
        settings.label = text[1];
        settings.bus = text[2];
        settings.spatialBlend = values[2];
        settings.minDistance = values[3];
        settings.maxDistance = values[4];
        AudioLoop loop = integer ? loopRecord->second.loop : AudioLoop{};
        const bool succeeded = ScriptProxyFor<ScriptAudioProxy>(caller).UpdateLoop(loop, text[0], values[0], values[1], settings);
        output.integer = succeeded ? 1 : 0;
        if (succeeded) {
            const int64_t handle = integer ? integer : m_nextHandle++;
            if (integer) {
                loopRecord->second.loop = loop;
            } else {
                m_loops.emplace(handle, LoopRecord{request.generation, request.ownerId, sceneId, loop});
            }
            output.text = {std::to_string(handle)};
        }
        return ManagedBridgeStatus::OK;
    }
    case AudioSelector::STOP_LOOP:
    case AudioSelector::RELEASE_LOOP:
    case AudioSelector::IS_LOOP_VALID:
        if (!values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (ScriptProxyFor<ScriptSceneProxy>(caller).Self() != &target) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        if (!integer) {
            output.integer = 0;
            return ManagedBridgeStatus::OK;
        }
        if (!requireLoop()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (selector == AudioSelector::STOP_LOOP) {
            output.integer = ScriptProxyFor<ScriptAudioProxy>(caller).StopLoop(loopRecord->second.loop) ? 1 : 0;
        } else if (selector == AudioSelector::RELEASE_LOOP) {
            ScriptProxyFor<ScriptAudioProxy>(caller).ReleaseLoop(loopRecord->second.loop);
            m_loops.erase(loopRecord);
        } else {
            output.integer = loopRecord->second.loop.IsValid() ? 1 : 0;
        }
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

ManagedBridgeStatus ManagedServiceAudio::Run(Scene& scene, Script& caller, Script& view, GameObject& target,
    const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    // selector の範囲ごとに、AudioSource の設定・高度な操作 (Spec とクリップ) の処理へ回す。
    if (request.index >= SelectorNumber(AudioSelector::GET_PRIORITY)) {
        return RunAudioSourceSettings(target, request, integer, values, text, arguments.relatedId, output);
    }
    if (request.index >= SelectorNumber(AudioSelector::MAKE_SPEC)) {
        return RunAdvanced(scene, caller, view, target, request, arguments, output);
    }
    // AudioSource の設定を操作する selector は、対象に AudioSourceComponent が無ければ NOT_FOUND にする。
    if (IsAudioSourceSelector(request.index) && !target.GetComponent<AudioSourceComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    switch (static_cast<AudioSelector>(request.index)) {
    // 再生・停止・一時停止・再開。
    case AudioSelector::PLAY: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).Play();
        break;
    }
    case AudioSelector::STOP: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).Stop();
        break;
    }
    case AudioSelector::PAUSE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).Pause();
        break;
    }
    case AudioSelector::RESUME: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).Resume();
        break;
    }
    // 再生状態・音量・ピッチ・ループ・空間ブレンド・バスの読み取り。
    case AudioSelector::IS_PLAYING: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAudioProxy>(view).IsPlaying());
        break;
    }
    case AudioSelector::GET_VOLUME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAudioProxy>(view).GetVolume()};
        break;
    }
    case AudioSelector::GET_PITCH: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAudioProxy>(view).GetPitch()};
        break;
    }
    case AudioSelector::GET_LOOP: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAudioProxy>(view).GetLoop());
        break;
    }
    case AudioSelector::IS_PAUSED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAudioProxy>(view).IsPaused());
        break;
    }
    case AudioSelector::GET_SPATIAL_BLEND: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAudioProxy>(view).GetSpatialBlend()};
        break;
    }
    case AudioSelector::GET_BUS: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text.emplace_back(ScriptProxyFor<ScriptAudioProxy>(view).GetBus());
        break;
    }
    case AudioSelector::IS_BGM_PLAYING: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAudioProxy>(view).IsBGMPlaying());
        break;
    }
    // パス指定の再生とプリロード。
    case AudioSelector::PLAY_PATH: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).Play(text[0]);
        break;
    }
    case AudioSelector::PRELOAD: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAudioProxy>(view).Preload(text[0]));
        break;
    }
    // 音量・ループ・ピッチ・空間ブレンド・3D 距離の設定。
    case AudioSelector::SET_VOLUME: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetVolume(values[0]);
        break;
    }
    case AudioSelector::SET_LOOP: {
        if (request.flags != 0u || !values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetLoop(integer != 0);
        break;
    }
    case AudioSelector::SET_PITCH: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetPitch(values[0]);
        break;
    }
    case AudioSelector::SET_SPATIAL_BLEND: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetSpatialBlend(values[0]);
        break;
    }
    case AudioSelector::SET_3D_DISTANCES: {
        if (!MatchesServiceArguments(request, arguments, 0u, 3, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).Set3DDistances(values[0], values[1], values[2]);
        break;
    }
    // ワンショットと、指定位置での再生。
    case AudioSelector::PLAY_ONE_SHOT: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).PlayOneShot(text[0], values[0]);
        break;
    }
    case AudioSelector::PLAY_AT_POINT: {
        if (!MatchesServiceArguments(request, arguments, 0u, 4, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).PlayAtPoint(text[0], math::Vector3{values[0], values[1], values[2]}, values[3]);
        break;
    }
    // BGM の再生・停止と、音量のフェード。
    case AudioSelector::PLAY_BGM: {
        if (request.flags != 0u || values.size() != 1 || text.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).PlayBGM(text[0], integer != 0, values[0]);
        break;
    }
    case AudioSelector::STOP_BGM: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).StopBGM(values[0]);
        break;
    }
    case AudioSelector::FADE_TO: {
        if (!MatchesServiceArguments(request, arguments, 0u, 2, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).FadeTo(values[0], values[1]);
        break;
    }
    case AudioSelector::FADE_OUT_AND_STOP: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).FadeOutAndStop(values[0]);
        break;
    }
    // バスの設定と、バスごとの音量・ローパス。
    case AudioSelector::SET_BUS: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetBus(text[0]);
        break;
    }
    case AudioSelector::SET_BUS_VOLUME: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetBusVolume(text[0], values[0]);
        break;
    }
    case AudioSelector::GET_BUS_VOLUME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAudioProxy>(view).GetBusVolume(text[0])};
        break;
    }
    case AudioSelector::SET_BUS_LOW_PASS: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).SetBusLowPass(text[0], values[0]);
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

void ManagedServiceAudio::CancelOwner(uint64_t ownerId, Script* caller, Script& view)
{
    for (auto it = m_clips.begin(); it != m_clips.end();) {
        if (it->second.owner != ownerId) {
            ++it;
            continue;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).ReleaseClip(it->second.clip);
        it = m_clips.erase(it);
    }
    for (auto it = m_loops.begin(); it != m_loops.end();) {
        if (it->second.owner != ownerId) {
            ++it;
            continue;
        }
        if (caller) {
            ScriptProxyFor<ScriptAudioProxy>(caller).ReleaseLoop(it->second.loop);
        }
        it = m_loops.erase(it);
    }
}

void ManagedServiceAudio::RetireGeneration(uint64_t generation, Script& view)
{
    for (auto it = m_clips.begin(); it != m_clips.end();) {
        if (it->second.generation != generation) {
            ++it;
            continue;
        }
        ScriptProxyFor<ScriptAudioProxy>(view).ReleaseClip(it->second.clip);
        it = m_clips.erase(it);
    }
    std::erase_if(m_loops, [generation](const auto& entry) { return entry.second.generation == generation; });
}

}
