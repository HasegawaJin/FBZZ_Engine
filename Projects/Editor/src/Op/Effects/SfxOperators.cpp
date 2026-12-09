/// @file    SfxOperators.cpp
/// @brief   手続き効果音 (.synth) の Operator。
/// @author  Hasegawa Jin
/// @date    2026-08-23
///
/// @note 専用 MCP ツールでなく Operator にする理由: editor.op.list/invoke/query が登録簿を総当たりで公開するため、専用ツールだと contracts/tools.ts/C++ ハンドラの 3 箇所へ同じ意味を書く二重管理になる。
/// @note 必須引数を持つ操作はコマンドパレットが自動で除外するので、sfx.set_param のような AI 向けの粒度を登録しても人の面は汚れない (EditorApp_CommandPalette.cpp の singleEnumParam/hasRequiredParam)。
/// @note 対象を編集中の下書きに固定する理由: パスを引数にしてファイルへ直接書くと SFX Editor の編集中の値と 2 つの真実ができる。編集中の実体は EditorContext::sfxEditorSpec のみ。
#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/EditorContext.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Audio/SynthAsset.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Audio/Synthesis/Synth.hpp>
#include <Engine/Application.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

/// @brief set_param が受け付ける名前。SynthSpec の float フィールドと 1:1 で対応する。
/// @note enumValues として宣言すると op.list が候補をそのまま返し、AI が綴りを推測せずに済む。範囲も同じ表から引くので検問との食い違いが起きない。
struct SpecField {
    const char* name; ///< パラメーター名。
    float       min; ///< 設定できる最小値。
    float       max; ///< 設定できる最大値。
    float audio::SynthSpec::* member; ///< SynthSpec の対応するメンバーへのポインター。
};

constexpr SpecField kSpecFields[] = {
    { "attack",          0.0f,     5.0f,  &audio::SynthSpec::attack },
    { "sustain",         0.0f,     5.0f,  &audio::SynthSpec::sustain },
    { "decay",           0.0f,     5.0f,  &audio::SynthSpec::decay },
    { "punch",           0.0f,     2.0f,  &audio::SynthSpec::punch },
    { "startFrequency", 20.0f, 18000.0f,  &audio::SynthSpec::startFrequency },
    { "minFrequency",    0.0f, 18000.0f,  &audio::SynthSpec::minFrequency },
    { "slide",         -32.0f,    32.0f,  &audio::SynthSpec::slide },
    { "vibratoDepth",    0.0f,     1.0f,  &audio::SynthSpec::vibratoDepth },
    { "vibratoRate",     0.0f,   200.0f,  &audio::SynthSpec::vibratoRate },
    { "dutyCycle",       0.01f,    0.99f, &audio::SynthSpec::dutyCycle },
    { "dutySweep",      -8.0f,     8.0f,  &audio::SynthSpec::dutySweep },
    { "lowPassCutoff",   0.0f,     1.0f,  &audio::SynthSpec::lowPassCutoff },
    { "lowPassSweep",   -8.0f,     8.0f,  &audio::SynthSpec::lowPassSweep },
    { "highPassCutoff",  0.0f,     1.0f,  &audio::SynthSpec::highPassCutoff },
    { "bitCrush",        0.0f,     1.0f,  &audio::SynthSpec::bitCrush },
    { "repeatRate",      0.0f,   200.0f,  &audio::SynthSpec::repeatRate },
    { "arpeggioMod",     0.0f,     8.0f,  &audio::SynthSpec::arpeggioMod },
    { "amplitude",       0.0f,     1.0f,  &audio::SynthSpec::amplitude },
};

std::vector<std::string> SpecFieldNames()
{
    std::vector<std::string> names;
    names.reserve(std::size(kSpecFields));
    for (const SpecField& field : kSpecFields) {
        names.emplace_back(field.name);
    }
    return names;
}

std::vector<std::string> PresetNames()
{
    std::vector<std::string> names;
    for (int i = 0; i < static_cast<int>(audio::SynthPreset::Count); ++i) {
        names.emplace_back(audio::PresetToString(static_cast<audio::SynthPreset>(i)));
    }
    return names;
}

const SpecField* FindSpecField(const std::string& name)
{
    for (const SpecField& field : kSpecFields)
        if (name == field.name) {
            return &field;
        }
    return nullptr;
}

OpData SpecToData(const audio::SynthSpec& spec)
{
    OpData data = OpData::MakeObject();
    data.Set("wave", std::string(audio::WaveToString(spec.wave)));
    for (const SpecField& field : kSpecFields) {
        data.Set(field.name, spec.*(field.member));
    }
    data.Set("seed", static_cast<int>(spec.seed));
    return data;
}

OpData AnalysisToData(const audio::SynthAnalysis& analysis)
{
    OpData data = OpData::MakeObject();
    data.Set("durationSeconds",   analysis.durationSeconds);
    data.Set("peakAmplitude",     analysis.peakAmplitude);
    data.Set("rmsAmplitude",      analysis.rmsAmplitude);
    data.Set("brightnessHz",      analysis.brightnessHz);
    data.Set("zeroCrossingHz",    analysis.zeroCrossingHz);
    data.Set("timeToPeakSeconds", analysis.timeToPeakSeconds);
    data.Set("clippedRatio",      analysis.clippedRatio);
    data.Set("sampleRate",        static_cast<int>(analysis.sampleRate));
    data.Set("sampleCount",       static_cast<int>(analysis.sampleCount));
    return data;
}

void PreviewSpec(const audio::SynthSpec& spec)
{
    auto* manager = core::Application::Get().GetAudioManager();
    if (!manager) {
        return;
    }
    const auto clip = manager->AcquireGeneratedClip(spec);
    if (clip == 0) {
        return;
    }
    (void)manager->PlayClipVoice(clip, false, manager->FindBus("UI"));
    // 再生中は voice が実体を押さえる。Application::Update が終了後に回収する。
    manager->ReleaseClip(clip);
}

/// "Assets/..." もプロジェクト外の絶対パスも受け取れるようにする。
std::string ResolveSavePath(const EditorContext& ctx, const std::string& path)
{
    if (path.empty()) {
        return {};
    }
    const bool absolute = (path.size() > 1 && path[1] == ':') || path[0] == '/';
    if (absolute || ctx.projectRoot.empty()) {
        return path;
    }
    return ctx.projectRoot + "/" + path;
}

/// 呼ぶたびに違う結果が欲しい探索操作 (Randomize / Mutate) の既定シード。
uint32_t NextExplorationSeed()
{
    static uint32_t seed = 1;
    return seed++;
}

OpParam MakeSeedParam()
{
    OpParam param;
    param.name     = "seed";
    param.type     = OpParamType::Int;
    param.desc     = "With 0 or omitted, each call gives a different result";
    param.required = false;
    param.defaultValue = OpValue{ 0 };
    param.hasRange = true;
    param.minValue = 0.0f;
    param.maxValue = 999999.0f;
    return param;
}

} // namespace

void RegisterSfxOperators(OperatorRegistry& registry)
{
    // 下書きは常に存在する (既定構築の SynthSpec)。「開いていないから使えない」を
    // 作らないことで、AI はパネルを開かずに音を作って保存まで到達できる。
    const auto hasSavePath = [](const OpContext& c, const OpArgs& args) {
        return !args.GetString("path").empty() || !c.ctx.sfxEditorPath.empty();
    };

    {
        EditorOperator op;
        op.id       = "sfx.load_preset";
        op.label    = "Load SFX Preset";
        op.category = "SFX";
        op.desc     = "Replaces the procedural sound effect being edited with the base parameters of the specified preset.";
        op.caution  = "Unsaved values being edited are lost.";
        op.kind     = OpKind::Action;

        OpParam presetParam;
        presetParam.name       = "preset";
        presetParam.type       = OpParamType::String;
        presetParam.desc       = "Preset name";
        presetParam.enumValues = PresetNames();
        op.params = { presetParam, MakeSeedParam() };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            const std::string name = args.GetString("preset");
            const auto preset = audio::PresetFromString(name.c_str(), audio::SynthPreset::Blip);
            c.ctx.sfxEditorSpec =
                audio::MakePreset(preset, static_cast<uint32_t>(args.GetInt("seed", 0)));
            c.ctx.sfxEditorPresetName = audio::PresetToString(preset);
            c.ctx.sfxEditorDirty      = true;
            return OpResult::Data(SpecToData(c.ctx.sfxEditorSpec));
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "sfx.set_wave";
        op.label    = "Set SFX Wave";
        op.category = "SFX";
        op.desc     = "Changes the base waveform. With Noise, startFrequency acts as 'roughness'.";
        op.kind     = OpKind::Action;

        OpParam waveParam;
        waveParam.name       = "wave";
        waveParam.type       = OpParamType::String;
        waveParam.desc       = "Waveform name";
        waveParam.enumValues = { "sine", "square", "saw", "triangle", "noise" };
        op.params = { waveParam };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            const std::string name = args.GetString("wave");
            c.ctx.sfxEditorSpec.wave =
                audio::WaveFromString(name.c_str(), c.ctx.sfxEditorSpec.wave);
            c.ctx.sfxEditorPresetName.clear();
            c.ctx.sfxEditorDirty = true;
            return OpResult::Data(SpecToData(c.ctx.sfxEditorSpec));
        };
        op.checked = [](const OpContext& c, const OpArgs& args) {
            if (!args.Has("wave")) {
                return false;
            }
            return args.GetString("wave") == audio::WaveToString(c.ctx.sfxEditorSpec.wave);
        };
        registry.Register(std::move(op));
    }

    {
        // 必須引数が 2 つあるためコマンドパレットには出ない (AI 向けの粒度)。
        EditorOperator op;
        op.id       = "sfx.set_param";
        op.label    = "Set SFX Parameter";
        op.category = "SFX";
        op.desc     = "Rewrites one parameter of the procedural sound effect being edited,"
                      "and returns all parameters after the rewrite. No round trip to re-read is needed.";
        op.kind     = OpKind::Action;

        OpParam nameParam;
        nameParam.name       = "name";
        nameParam.type       = OpParamType::String;
        nameParam.desc       = "Parameter name";
        nameParam.enumValues = SpecFieldNames();

        // 許容範囲は name ごとに違い、1 つの range 宣言では表せないので exec 側で表を引いて弾く。
        OpParam valueParam;
        valueParam.name = "value";
        valueParam.type = OpParamType::Float;
        valueParam.desc = "Value. The allowed range differs per name; going outside it gives BAD_ARG";
        op.params = { nameParam, valueParam };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            const std::string name = args.GetString("name");
            const SpecField* field = FindSpecField(name);
            if (!field) {
                return OpResult::Err("BAD_ARG", "Unknown parameter: " + name);
            }

            const float value = args.GetFloat("value");
            if (value < field->min || value > field->max) {
                // クランプせず弾く: 黙って丸めると受理値が指定値と食い違い、AI が誤った前提で次の一手を決める。
                return OpResult::Err(
                    "BAD_ARG", name + " must be within " + std::to_string(field->min) + " to "
                                   + std::to_string(field->max));
            }
            c.ctx.sfxEditorSpec.*(field->member) = value;
            c.ctx.sfxEditorPresetName.clear();
            c.ctx.sfxEditorDirty = true;
            return OpResult::Data(SpecToData(c.ctx.sfxEditorSpec));
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "sfx.randomize";
        op.label    = "Randomize SFX";
        op.category = "SFX";
        op.desc     = "Re-randomizes all parameters. For exploring to find a good one.";
        op.caution  = "Unsaved values being edited are lost.";
        op.kind     = OpKind::Action;
        op.params   = { MakeSeedParam() };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            const auto requested = static_cast<uint32_t>(args.GetInt("seed", 0));
            c.ctx.sfxEditorSpec =
                audio::Randomize(requested != 0 ? requested : NextExplorationSeed());
            c.ctx.sfxEditorPresetName.clear();
            c.ctx.sfxEditorDirty = true;
            return OpResult::Data(SpecToData(c.ctx.sfxEditorSpec));
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "sfx.mutate";
        op.label    = "Mutate SFX";
        op.category = "SFX";
        op.desc     = "Creates a variation with the current values slightly perturbed."
                      "Use this when you want a variation of the same kind.";
        op.kind     = OpKind::Action;

        OpParam amountParam;
        amountParam.name         = "amount";
        amountParam.type         = OpParamType::Float;
        amountParam.desc         = "Perturbation amount 0-1";
        amountParam.required     = false;
        amountParam.defaultValue = OpValue{ 0.15f };
        amountParam.hasRange     = true;
        amountParam.minValue     = 0.0f;
        amountParam.maxValue     = 1.0f;
        op.params = { amountParam, MakeSeedParam() };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            const auto requested = static_cast<uint32_t>(args.GetInt("seed", 0));
            c.ctx.sfxEditorSpec = audio::Mutate(
                c.ctx.sfxEditorSpec, args.GetFloat("amount", 0.15f),
                requested != 0 ? requested : NextExplorationSeed());
            c.ctx.sfxEditorDirty = true;
            return OpResult::Data(SpecToData(c.ctx.sfxEditorSpec));
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "sfx.preview";
        op.label    = "Preview SFX";
        op.category = "SFX";
        op.desc     = "Plays the sound being edited once. It plays even outside Play mode.";
        op.kind     = OpKind::Action;
        op.exec     = [](OpContext& c, const OpArgs&) -> OpResult {
            if (!core::Application::Get().GetAudioManager()) {
                return OpResult::Err("NO_AUDIO", "The audio device is not initialized.");
            }
            PreviewSpec(c.ctx.sfxEditorSpec);
            return OpResult::Ok();
        };
        registry.Register(std::move(op));
    }

    {
        // Query。パレットには出ず、AI の read 権限で呼べる。
        EditorOperator op;
        op.id       = "sfx.inspect";
        op.label    = "Inspect SFX";
        op.category = "SFX";
        op.desc     = "Returns the parameters of the sound being edited (or of the .synth given by path) and"
                      "features of the synthesized result. Since an AI cannot listen, tune using brightnessHz (brightness) / "
                      "rmsAmplitude (perceived loudness) / timeToPeakSeconds (impact feel) / "
                      "zeroCrossingHz (noisiness) as cues."
                      "If clippedRatio is greater than 0, amplitude is too large.";
        op.kind     = OpKind::Query;

        OpParam pathParam;
        pathParam.name     = "path";
        pathParam.type     = OpParamType::String;
        pathParam.desc     = "Defaults to the draft being edited";
        pathParam.required = false;
        op.params = { pathParam };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            audio::SynthSpec spec   = c.ctx.sfxEditorSpec;
            std::string      source = c.ctx.sfxEditorPath.empty()
                ? std::string("(draft)") : c.ctx.sfxEditorPath;
            std::string      preset = c.ctx.sfxEditorPresetName;
            bool             dirty  = c.ctx.sfxEditorDirty;

            if (const std::string path = args.GetString("path"); !path.empty()) {
                asset::SynthAsset loaded;
                const std::string resolved = asset::AssetManager::ResolveAssetPath(path);
                if (!asset::LoadSynthAssetFromFile(resolved.empty() ? path : resolved, loaded)) {
                    return OpResult::Err("ASSET_NOT_FOUND", "Cannot read the .synth: " + path);
                }
                spec   = loaded.spec;
                source = path;
                preset = loaded.presetName;
                dirty  = false;
            }

            OpData data = OpData::MakeObject();
            data.Set("source", source);
            data.Set("preset", preset.empty() ? std::string("(custom)") : preset);
            data.Set("dirty", dirty);
            data.Set("spec", SpecToData(spec));
            data.Set("analysis", AnalysisToData(audio::Analyze(spec)));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "sfx.save";
        op.label    = "Save SFX";
        op.category = "SFX";
        op.desc     = "Saves the sound being edited to a .synth. If path is given, the save destination changes,"
                      "and later edits target that file.";
        // ファイル I/O。Undo には載せない
        op.kind     = OpKind::Action;

        OpParam pathParam;
        pathParam.name     = "path";
        pathParam.type     = OpParamType::String;
        pathParam.desc     = "Save destination (\"Assets/Sounds/laser.synth\"). Defaults to the current edit target";
        pathParam.required = false;
        op.params = { pathParam };

        op.poll = hasSavePath;
        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            const std::string requested = args.GetString("path");
            const std::string target = requested.empty()
                ? c.ctx.sfxEditorPath : ResolveSavePath(c.ctx, requested);
            if (target.empty()) {
                return OpResult::Err("NO_PATH", "The save destination is not decided.");
            }

            asset::SynthAsset asset;
            asset.spec       = c.ctx.sfxEditorSpec;
            asset.presetName = c.ctx.sfxEditorPresetName;
            if (!asset::SaveSynthAssetToFile(target, asset)) {
                return OpResult::Err("WRITE_FAILED", "Cannot save: " + target);
            }

            c.ctx.sfxEditorPath  = target;
            c.ctx.sfxEditorDirty = false;

            OpData data = OpData::MakeObject();
            data.Set("path", target);
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "sfx.export_wav";
        op.label    = "Export SFX to .wav";
        op.category = "SFX";
        op.desc     = "Bakes the sound being edited to a .wav. The destination is the same location and name as the .synth.";
        op.kind     = OpKind::Action;
        op.poll     = hasSavePath;
        op.exec     = [](OpContext& c, const OpArgs&) -> OpResult {
            if (c.ctx.sfxEditorPath.empty()) {
                return OpResult::Err("NO_PATH", "Save the .synth first.");
            }

            audio::WaveFormat fmt{};
            const std::vector<uint8_t> pcm = audio::Render(c.ctx.sfxEditorSpec, fmt);
            const std::vector<uint8_t> wav = audio::EncodeWav(pcm.data(), pcm.size(), fmt);
            if (wav.empty()) {
                return OpResult::Err("EMPTY", "Nothing to export because it is silent.");
            }

            const std::string target =
                c.ctx.sfxEditorPath.substr(0, c.ctx.sfxEditorPath.rfind('.')) + ".wav";
            if (!util::file_io::WriteBinary(util::path_util::FromUtf8(target),
                                               wav.data(), wav.size())) {
                return OpResult::Err("WRITE_FAILED", "Cannot export: " + target);
            }

            OpData data = OpData::MakeObject();
            data.Set("path", target);
            data.Set("bytes", static_cast<int>(wav.size()));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
