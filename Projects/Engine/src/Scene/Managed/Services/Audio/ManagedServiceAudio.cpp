/// @file    ManagedServiceAudio.cpp
/// @brief   音声操作、合成パケット、クリップとループの解放。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "ManagedServiceAudio.hpp"
#include "ManagedAudioSourceServices.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServiceSelectors.hpp"

#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Audio/ScriptAudioProxy.hpp>
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <iterator>
#include <span>
#include <string>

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

/// @brief integer の下位 32 ビットのシードと、上位 32 ビットのプリセット番号を取り出す。
struct PackedSynthArgs {
    uint32_t seed;   ///< 下位 32 ビット。
    uint32_t preset; ///< 上位 32 ビット。spec を渡す selector ではサンプルレート。
};
/// @brief integer からシードとプリセット番号を取り出す。
PackedSynthArgs UnpackSynthArgs(int64_t integer)
{
    const uint64_t packed = std::bit_cast<uint64_t>(integer);
    return {static_cast<uint32_t>(packed), static_cast<uint32_t>(packed >> 32)};
}
/// @brief Spec の生成・変更・読み込み (状態を持たない操作)。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus RunSpecQuery(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto& values = call.values;
    const auto& text = call.text;
    const auto [seed, preset] = UnpackSynthArgs(call.integer);
    audio::SynthSpec spec;
    switch (static_cast<AudioSelector>(call.request.index)) {
    case AudioSelector::MAKE_SPEC:
        if (!values.empty() || !text.empty() || preset > 6) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        EncodeSpec(ScriptProxyFor<ScriptAudioProxy>(call.view).MakeSpec(static_cast<audio::SynthPreset>(preset), seed), output);
        return ManagedBridgeStatus::OK;
    case AudioSelector::MUTATE_SPEC: {
        if (values.size() != 20 || text.size() != 1 || values[19] < 0 || values[19] > 1 || !DecodeSpec(values, call.integer, spec)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        uint32_t mutationSeed = 0;
        const auto parsed = std::from_chars(text[0].data(), text[0].data() + text[0].size(), mutationSeed);
        if (parsed.ec != std::errc{} || parsed.ptr != text[0].data() + text[0].size()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        EncodeSpec(ScriptProxyFor<ScriptAudioProxy>(call.view).MutateSpec(spec, values[19], mutationSeed), output);
        return ManagedBridgeStatus::OK;
    }
    case AudioSelector::LOAD_SPEC:
        if (!values.empty() || text.size() != 1 || call.integer) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (ScriptProxyFor<ScriptAudioProxy>(call.view).LoadSpec(text[0], spec)) {
            EncodeSpec(spec, output);
        }
        return ManagedBridgeStatus::OK;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief 合成音を即座に再生する (Spec・プリセット・2D)。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus RunSynthPlay(const ManagedServiceCall& call)
{
    const auto selector = static_cast<AudioSelector>(call.request.index);
    if (selector != AudioSelector::PLAY_SYNTH_SPEC && selector != AudioSelector::PLAY_SYNTH_PRESET && selector != AudioSelector::PLAY_SYNTH_2D) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const auto& values = call.values;
    const auto& text = call.text;
    const auto [seed, preset] = UnpackSynthArgs(call.integer);
    audio::SynthSpec spec;
    const bool is2D = selector == AudioSelector::PLAY_SYNTH_2D;
    const bool fromPreset = selector == AudioSelector::PLAY_SYNTH_PRESET;
    if ((is2D ? text.size() != 1 : !text.empty())
        || (fromPreset ? !values.empty() || preset > 6 : values.size() != 19 || !DecodeSpec(values, call.integer, spec))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!is2D && !call.target.GetComponent<AudioSourceComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    auto proxy = ScriptProxyFor<ScriptAudioProxy>(call.view);
    if (selector == AudioSelector::PLAY_SYNTH_SPEC) {
        proxy.PlaySynth(spec);
    } else if (fromPreset) {
        proxy.PlaySynth(static_cast<audio::SynthPreset>(preset), seed);
    } else {
        proxy.PlaySynth2D(spec, text[0]);
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 呼び出し元の Script が、対象オブジェクト自身かを返す。ループ音の操作は自分自身に対してだけ許す。
bool CallerIsTarget(const ManagedServiceCall& call)
{
    return ScriptProxyFor<ScriptSceneProxy>(call.caller).Self() == &call.target;
}
using AudioProxy = ScriptAudioProxy;
using AudioValues = std::span<const float>;
using AudioText = std::span<const std::string>;
using AudioOutput = ManagedServiceResult;
/// @brief プロキシ・数値引数・文字列引数・出力を受け取って 1 つの selector を実行する処理。
using AudioAction = void (*)(AudioProxy&, AudioValues, AudioText, AudioOutput&);
/// @brief AudioSource の selector と、引数の形 (フラグ・数値と文字列の個数) と、その処理の対応。整数の引数は取らない。
struct AudioEntry {
    AudioSelector selector; ///< 対象の selector。
    uint32_t flags;         ///< 期待するフラグ (読み取りなら 1、書き込みなら 0)。
    size_t floatCount;      ///< 期待する数値引数の個数。
    size_t stringCount;     ///< 期待する文字列引数の個数。
    AudioAction action;     ///< 引数の形が合ったときに実行する処理。
};
/// @brief 引数の形が単純な selector の表。再生・読み取り・音量やバスの設定・BGM。
constexpr AudioEntry AUDIO_TABLE[] = {
    {AudioSelector::PLAY, 0, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput&) { p.Play(); }},
    {AudioSelector::STOP, 0, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput&) { p.Stop(); }},
    {AudioSelector::PAUSE, 0, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput&) { p.Pause(); }},
    {AudioSelector::RESUME, 0, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput&) { p.Resume(); }},
    {AudioSelector::IS_PLAYING, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.integer = static_cast<int64_t>(p.IsPlaying()); }},
    {AudioSelector::GET_VOLUME, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.values = {p.GetVolume()}; }},
    {AudioSelector::GET_PITCH, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.values = {p.GetPitch()}; }},
    {AudioSelector::GET_LOOP, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.integer = static_cast<int64_t>(p.GetLoop()); }},
    {AudioSelector::IS_PAUSED, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.integer = static_cast<int64_t>(p.IsPaused()); }},
    {AudioSelector::GET_SPATIAL_BLEND, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.values = {p.GetSpatialBlend()}; }},
    {AudioSelector::GET_BUS, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.text.emplace_back(p.GetBus()); }},
    {AudioSelector::IS_BGM_PLAYING, 1, 0, 0, [](AudioProxy& p, AudioValues, AudioText, AudioOutput& o) { o.integer = static_cast<int64_t>(p.IsBGMPlaying()); }},
    {AudioSelector::PLAY_PATH, 0, 0, 1, [](AudioProxy& p, AudioValues, AudioText t, AudioOutput&) { p.Play(t[0]); }},
    {AudioSelector::PRELOAD, 0, 0, 1, [](AudioProxy& p, AudioValues, AudioText t, AudioOutput& o) { o.integer = static_cast<int64_t>(p.Preload(t[0])); }},
    {AudioSelector::SET_VOLUME, 0, 1, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.SetVolume(v[0]); }},
    {AudioSelector::SET_PITCH, 0, 1, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.SetPitch(v[0]); }},
    {AudioSelector::SET_SPATIAL_BLEND, 0, 1, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.SetSpatialBlend(v[0]); }},
    {AudioSelector::SET_3D_DISTANCES, 0, 3, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.Set3DDistances(v[0], v[1], v[2]); }},
    {AudioSelector::PLAY_ONE_SHOT, 0, 1, 1, [](AudioProxy& p, AudioValues v, AudioText t, AudioOutput&) { p.PlayOneShot(t[0], v[0]); }},
    {AudioSelector::PLAY_AT_POINT, 0, 4, 1, [](AudioProxy& p, AudioValues v, AudioText t, AudioOutput&) {
        p.PlayAtPoint(t[0], math::Vector3{v[0], v[1], v[2]}, v[3]);
    }},
    {AudioSelector::STOP_BGM, 0, 1, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.StopBGM(v[0]); }},
    {AudioSelector::FADE_TO, 0, 2, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.FadeTo(v[0], v[1]); }},
    {AudioSelector::FADE_OUT_AND_STOP, 0, 1, 0, [](AudioProxy& p, AudioValues v, AudioText, AudioOutput&) { p.FadeOutAndStop(v[0]); }},
    {AudioSelector::SET_BUS, 0, 0, 1, [](AudioProxy& p, AudioValues, AudioText t, AudioOutput&) { p.SetBus(t[0]); }},
    {AudioSelector::SET_BUS_VOLUME, 0, 1, 1, [](AudioProxy& p, AudioValues v, AudioText t, AudioOutput&) { p.SetBusVolume(t[0], v[0]); }},
    {AudioSelector::GET_BUS_VOLUME, 1, 0, 1, [](AudioProxy& p, AudioValues, AudioText t, AudioOutput& o) { o.values = {p.GetBusVolume(t[0])}; }},
    {AudioSelector::SET_BUS_LOW_PASS, 0, 1, 1, [](AudioProxy& p, AudioValues v, AudioText t, AudioOutput&) { p.SetBusLowPass(t[0], v[0]); }},
};
/// @brief BGM を再生する (PLAY_BGM)。整数は BGM のループの有無 (0 か 1)、数値は音量、文字列はパス。
ManagedBridgeStatus PlayBgm(const ManagedServiceCall& call, const ManagedServiceArguments& arguments)
{
    if (call.request.flags != 0u || call.values.size() != 1 || call.text.size() != 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if ((call.integer != 0 && call.integer != 1) || arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ScriptProxyFor<ScriptAudioProxy>(call.view).PlayBGM(call.text[0], call.integer != 0, call.values[0]);
    return ManagedBridgeStatus::OK;
}
/// @brief 表にある selector を、引数の形を確かめてから実行する。表に無ければ UNSUPPORTED。
ManagedBridgeStatus RunAudioTable(const ManagedServiceCall& call, const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto selector = static_cast<AudioSelector>(call.request.index);
    for (const AudioEntry& entry : AUDIO_TABLE) {
        if (entry.selector != selector) {
            continue;
        }
        return RunWithArguments(call.request, arguments, entry.flags, entry.floatCount, entry.stringCount, [&] {
            auto proxy = ScriptProxyFor<ScriptAudioProxy>(call.view);
            entry.action(proxy, arguments.values, arguments.text, output);
        });
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}
/// @brief 記録の所有者・世代・シーンが呼び出しと一致するかを返す。
template <class Record>
bool OwnedRecord(const Record& record, const ManagedServiceCall& call)
{
    return record.generation == call.request.generation && record.owner == call.request.ownerId
        && record.scene == call.scene.GetRenderSceneGeneration();
}
}

bool IsAudioSourceSelector(uint32_t selectorNumber)
{
    // AudioSourceComponent を必要とする selector の一覧。
    static constexpr AudioSelector SOURCE_SELECTORS[] = {
        AudioSelector::PLAY,
        AudioSelector::STOP,
        AudioSelector::PAUSE,
        AudioSelector::RESUME,
        AudioSelector::IS_PLAYING,
        AudioSelector::GET_VOLUME,
        AudioSelector::GET_PITCH,
        AudioSelector::GET_LOOP,
        AudioSelector::IS_PAUSED,
        AudioSelector::GET_SPATIAL_BLEND,
        AudioSelector::GET_BUS,
        AudioSelector::PLAY_PATH,
        AudioSelector::SET_VOLUME,
        AudioSelector::SET_LOOP,
        AudioSelector::SET_PITCH,
        AudioSelector::SET_SPATIAL_BLEND,
        AudioSelector::SET_3D_DISTANCES,
        AudioSelector::PLAY_ONE_SHOT,
        AudioSelector::FADE_TO,
        AudioSelector::FADE_OUT_AND_STOP,
        AudioSelector::SET_BUS,
        AudioSelector::PLAY_CLIP,
        AudioSelector::PLAY_CLIP_AS_SOURCE,
        AudioSelector::PLAY_SYNTH_SPEC,
        AudioSelector::PLAY_SYNTH_PRESET
    };
    const auto selector = static_cast<AudioSelector>(selectorNumber);
    return std::find(std::begin(SOURCE_SELECTORS), std::end(SOURCE_SELECTORS), selector) != std::end(SOURCE_SELECTORS);
}

/// @brief 合成したクリップを作り、ハンドルを output.integer へ書く (SYNTHESIZE_SPEC・SYNTHESIZE_PRESET)。
ManagedBridgeStatus ManagedServiceAudio::RunSynthesize(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto selector = static_cast<AudioSelector>(call.request.index);
    const auto& values = call.values;
    const auto [seed, preset] = UnpackSynthArgs(call.integer);
    audio::SynthSpec spec;
    const bool fromSpec = selector == AudioSelector::SYNTHESIZE_SPEC;
    if (!call.text.empty() || (fromSpec ? values.size() != 19 || !DecodeSpec(values, call.integer, spec) : !values.empty() || preset > 6)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (m_nextHandle == INT64_MAX) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    auto proxy = ScriptProxyFor<ScriptAudioProxy>(call.view);
    const SynthClip clip = fromSpec ? proxy.Synthesize(spec) : proxy.Synthesize(static_cast<audio::SynthPreset>(preset), seed);
    if (!clip.IsValid()) {
        return ManagedBridgeStatus::OK;
    }
    output.integer = m_nextHandle++;
    m_clips.emplace(output.integer, ClipRecord{call.request.generation, call.request.ownerId, call.scene.GetRenderSceneGeneration(), clip});
    return ManagedBridgeStatus::OK;
}
/// @brief 呼び出し元が所有するクリップを返す。ハンドルが無効・不在・他の所有者・他のシーンなら nullptr。
ManagedServiceAudio::ClipRecord* ManagedServiceAudio::FindOwnedClip(const ManagedServiceCall& call)
{
    const auto found = m_clips.find(call.integer);
    if (call.integer <= 0 || found == m_clips.end() || !OwnedRecord(found->second, call)) {
        return nullptr;
    }
    return &found->second;
}
/// @brief 呼び出し元が所有するループ音を返す。ハンドルが無効・不在・他の所有者・他のシーンなら nullptr。
ManagedServiceAudio::LoopRecord* ManagedServiceAudio::FindOwnedLoop(const ManagedServiceCall& call)
{
    const auto found = m_loops.find(call.integer);
    if (call.integer <= 0 || found == m_loops.end() || !OwnedRecord(found->second, call)) {
        return nullptr;
    }
    return &found->second;
}
/// @brief クリップの解放と、クリップの再生 (AudioSource・2D・指定位置)。扱わない selector は UNSUPPORTED。
ManagedBridgeStatus ManagedServiceAudio::RunClip(const ManagedServiceCall& call)
{
    const auto selector = static_cast<AudioSelector>(call.request.index);
    const auto& values = call.values;
    const auto& text = call.text;
    auto proxy = ScriptProxyFor<ScriptAudioProxy>(call.view);
    switch (selector) {
    case AudioSelector::RELEASE_CLIP: {
        if (!values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!call.integer) {
            return ManagedBridgeStatus::OK;
        }
        ClipRecord* clip = FindOwnedClip(call);
        if (!clip) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        proxy.ReleaseClip(clip->clip);
        m_clips.erase(call.integer);
        return ManagedBridgeStatus::OK;
    }
    case AudioSelector::PLAY_CLIP:
    case AudioSelector::PLAY_CLIP_AS_SOURCE: {
        if (!values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ClipRecord* clip = FindOwnedClip(call);
        if (!clip || !call.target.GetComponent<AudioSourceComponent>()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (selector == AudioSelector::PLAY_CLIP) {
            proxy.PlayClip(clip->clip);
        } else {
            proxy.PlayClipAsSource(clip->clip);
        }
        return ManagedBridgeStatus::OK;
    }
    case AudioSelector::PLAY_CLIP_2D:
    case AudioSelector::PLAY_CLIP_AT_POINT: {
        const bool is2D = selector == AudioSelector::PLAY_CLIP_2D;
        if (is2D ? !values.empty() || text.size() != 1 : values.size() != 4 || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ClipRecord* clip = FindOwnedClip(call);
        if (!clip) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (is2D) {
            proxy.PlayClip2D(clip->clip, text[0]);
        } else {
            proxy.PlayClipAtPoint(clip->clip, {values[0], values[1], values[2]}, values[3]);
        }
        return ManagedBridgeStatus::OK;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief ループ音を作るか更新する (UPDATE_LOOP)。ハンドルを output.text へ書く。
ManagedBridgeStatus ManagedServiceAudio::RunUpdateLoop(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto& values = call.values;
    const auto& text = call.text;
    const int64_t integer = call.integer;
    LoopRecord* existing = integer ? FindOwnedLoop(call) : nullptr;
    if (values.size() != 5 || text.size() != 3 || (integer && !existing)) {
        return integer ? ManagedBridgeStatus::NOT_FOUND : ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!CallerIsTarget(call)) {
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
    AudioLoop loop = existing ? existing->loop : AudioLoop{};
    const bool succeeded = ScriptProxyFor<ScriptAudioProxy>(call.caller).UpdateLoop(loop, text[0], values[0], values[1], settings);
    output.integer = succeeded ? 1 : 0;
    if (!succeeded) {
        return ManagedBridgeStatus::OK;
    }
    const int64_t handle = integer ? integer : m_nextHandle++;
    if (existing) {
        existing->loop = loop;
    } else {
        m_loops.emplace(handle, LoopRecord{call.request.generation, call.request.ownerId, call.scene.GetRenderSceneGeneration(), loop});
    }
    output.text = {std::to_string(handle)};
    return ManagedBridgeStatus::OK;
}
/// @brief ループ音の停止・解放・有効確認 (STOP_LOOP・RELEASE_LOOP・IS_LOOP_VALID)。
ManagedBridgeStatus ManagedServiceAudio::RunLoopControl(const ManagedServiceCall& call, ManagedServiceResult& output)
{
    if (!call.values.empty() || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!CallerIsTarget(call)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (!call.integer) {
        output.integer = 0;
        return ManagedBridgeStatus::OK;
    }
    LoopRecord* record = FindOwnedLoop(call);
    if (!record) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto selector = static_cast<AudioSelector>(call.request.index);
    auto proxy = ScriptProxyFor<ScriptAudioProxy>(call.caller);
    if (selector == AudioSelector::STOP_LOOP) {
        output.integer = proxy.StopLoop(record->loop) ? 1 : 0;
    } else if (selector == AudioSelector::RELEASE_LOOP) {
        proxy.ReleaseLoop(record->loop);
        m_loops.erase(call.integer);
    } else {
        output.integer = record->loop.IsValid() ? 1 : 0;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Spec とクリップ・合成音・ループ音の高度な操作。宣言された selector だけを、読み書きの種別と一致するときに処理する。
ManagedBridgeStatus ManagedServiceAudio::RunAdvanced(const ManagedServiceCall& call, const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto& request = call.request;
    // 関連オブジェクトは受け付けない。
    if (arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 読み取りか書き込みかは契約の属性表で決める。この関数に届く selector は全て宣言済み。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const bool readOnly = info->access == ManagedSelectorAccess::READ;
    if (request.flags != (readOnly ? 1u : 0u)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (static_cast<AudioSelector>(request.index)) {
    case AudioSelector::MAKE_SPEC:
    case AudioSelector::MUTATE_SPEC:
    case AudioSelector::LOAD_SPEC:
        return RunSpecQuery(call, output);
    case AudioSelector::SYNTHESIZE_SPEC:
    case AudioSelector::SYNTHESIZE_PRESET:
        return RunSynthesize(call, output);
    case AudioSelector::RELEASE_CLIP:
    case AudioSelector::PLAY_CLIP:
    case AudioSelector::PLAY_CLIP_AS_SOURCE:
    case AudioSelector::PLAY_CLIP_2D:
    case AudioSelector::PLAY_CLIP_AT_POINT:
        return RunClip(call);
    case AudioSelector::PLAY_SYNTH_SPEC:
    case AudioSelector::PLAY_SYNTH_PRESET:
    case AudioSelector::PLAY_SYNTH_2D:
        return RunSynthPlay(call);
    case AudioSelector::UPDATE_LOOP:
        return RunUpdateLoop(call, output);
    case AudioSelector::STOP_LOOP:
    case AudioSelector::RELEASE_LOOP:
    case AudioSelector::IS_LOOP_VALID:
        return RunLoopControl(call, output);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief selector の範囲ごとに、AudioSource の設定・高度な操作・表引きの操作へ振り分ける。
ManagedBridgeStatus ManagedServiceAudio::Run(const ManagedServiceCall& call, const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto& request = call.request;
    // selector の範囲ごとに、AudioSource の設定・高度な操作 (Spec とクリップ) の処理へ回す。
    if (request.index >= SelectorNumber(AudioSelector::GET_PRIORITY)) {
        return RunAudioSourceSettings(call, arguments.relatedId, output);
    }
    if (request.index >= SelectorNumber(AudioSelector::MAKE_SPEC)) {
        return RunAdvanced(call, arguments, output);
    }
    // AudioSource の設定を操作する selector は、対象に AudioSourceComponent が無ければ NOT_FOUND にする。
    if (IsAudioSourceSelector(request.index) && !call.target.GetComponent<AudioSourceComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    switch (static_cast<AudioSelector>(request.index)) {
    case AudioSelector::SET_LOOP:
        return RunWithBoolArgument(request, arguments, 0, 0,
            [&] { ScriptProxyFor<ScriptAudioProxy>(call.view).SetLoop(arguments.integer != 0); });
    case AudioSelector::PLAY_BGM:
        return PlayBgm(call, arguments);
    default:
        return RunAudioTable(call, arguments, output);
    }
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
