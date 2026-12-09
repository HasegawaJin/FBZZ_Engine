/// @file    PlaytestHandlers.cpp
/// @brief   Playtest の実行・状態照会、入力の記録、単発の絵の比較 (playtest.* / input.record / visual.compare)。
/// @author  Hasegawa Jin
/// @date    2026-09-17
/// @see     Docs/design/ai-verification-loop.md
#include "BusInternal.hpp"
#include "Op/Asset/ProjectFileResolve.hpp"

#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Playtest/ImageCompare.hpp>
#include <Editor/Playtest/InputRecorder.hpp>
#include <Editor/Playtest/PlaytestRunner.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace fbzz::editor::ai::bus {

namespace {

namespace fs = std::filesystem;

/// @brief Playtest の出力先。Library は生成物の置き場なので .meta も付かずコミットもされない。
fs::path PlaytestOutputRoot(const editor::EditorContext& ctx)
{
    return fs::path(ctx.projectRoot) / "Library" / "Playtests";
}

bool ReadOption(const JsonValue& payload, const char* key)
{
    const JsonValue* value = payload.Find(key);
    return value != nullptr && value->AsBool();
}

OpResult DoPlaytestRun(BusCall& call)
{
    editor::EditorContext& ctx = call.ctx;
    if (ctx.playtest == nullptr) {
        return OpResult::Err("NO_PLAYTEST", "The Playtest runner is not set.");
    }
    if (ctx.playtest->IsRunning()) {
        return OpResult::Err("PLAYTEST_BUSY", "Another Playtest is running. Wait for it to finish with scenario_status or use scenario_cancel.");
    }

    JsonValue scenario;
    fs::path scenarioFile;
    std::string relative;
    if (const JsonValue* inlineScenario = call.payload.Find("scenario"); inlineScenario != nullptr && inlineScenario->IsObject()) {
        scenario = *inlineScenario;
    } else {
        const std::string requested = StringField(call.payload, "path");
        if (!ResolveProjectFile(ctx, requested, scenarioFile, relative)) {
            return OpResult::Err("BAD_PATH", "path (a .playtest.json relative to projectRoot) or scenario is required.");
        }
        std::ifstream stream(scenarioFile, std::ios::binary);
        if (!stream) {
            return OpResult::Err("NOT_FOUND", "Scenario not found: " + relative);
        }
        const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        std::string parseError;
        std::optional<JsonValue> parsed = ParseJson(text, &parseError);
        if (!parsed.has_value()) {
            return OpResult::Err("BAD_JSON", relative + ": " + parseError);
        }
        scenario = std::move(*parsed);
    }

    playtest::PlaytestOptions options;
    options.updateBaselines = ReadOption(call.payload, "updateBaselines");
    options.skipImages = ReadOption(call.payload, "skipImages");

    const std::string name = [&]() {
        if (const JsonValue* value = scenario.Find("name"); value != nullptr && value->IsString() && !value->AsString().empty()) {
            return value->AsString();
        }
        return scenarioFile.empty() ? std::string("inline") : scenarioFile.stem().stem().string();
    }();
    std::string safeName = name;
    std::replace_if(safeName.begin(), safeName.end(), [](char character) {
        return !((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
              || (character >= '0' && character <= '9') || character == '_' || character == '-');
    }, '_');
    const fs::path outputDirectory = PlaytestOutputRoot(ctx) / safeName;

    if (call.dryRun) {
        playtest::PlaytestRunner probe;
        std::string error;
        if (!probe.Start(scenario, scenarioFile, ctx.projectRoot, outputDirectory, options, error)) {
            return OpResult::Err("BAD_SCENARIO", error);
        }
        OpResult preview = DryRunPreview(call.type);
        preview.data.Set("name", OpData(name));
        return preview;
    }

    std::string error;
    if (!ctx.playtest->Start(scenario, scenarioFile, ctx.projectRoot, outputDirectory, options, error)) {
        return OpResult::Err("BAD_SCENARIO", error);
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("started", JsonValue(true));
    result.Set("name", JsonValue(name));
    result.Set("reportPath", JsonValue((outputDirectory / "report.json").generic_string()));
    // 同期で待てないことを明示する。待ち方を書かないと AI は即座に結果を読みに行く。
    result.Set("async", JsonValue(true));
    result.Set("poll", JsonValue("Keep checking with scenario_status until state is no longer running."));
    return OkJson(std::move(result));
}

OpResult DoPlaytestStatus(BusCall& call)
{
    if (call.ctx.playtest == nullptr) {
        return OpResult::Err("NO_PLAYTEST", "The Playtest runner is not set.");
    }
    return OkJson(call.ctx.playtest->Report());
}

OpResult DoPlaytestCancel(BusCall& call)
{
    if (call.ctx.playtest == nullptr) {
        return OpResult::Err("NO_PLAYTEST", "The Playtest runner is not set.");
    }
    if (!call.ctx.playtest->IsRunning()) {
        return OpResult::Err("NOT_RUNNING", "No Playtest is running.");
    }
    if (call.dryRun) {
        return DryRunPreview(call.type);
    }
    call.ctx.playtest->Cancel("Cancel with playtest.cancel.");
    return OkJson(call.ctx.playtest->Report());
}

OpResult DoPlaytestList(BusCall& call)
{
    const fs::path root = fs::path(call.ctx.projectRoot) / "Tests" / "Playtests";
    JsonValue items = JsonValue::MakeArray();
    std::error_code ec;
    if (fs::is_directory(root, ec)) {
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec)) {
            const std::string filename = it->path().filename().string();
            if (it->is_regular_file(ec) && filename.size() > 14 && filename.ends_with(".playtest.json")) {
                files.push_back(it->path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            JsonValue item = JsonValue::MakeObject();
            item.Set("path", JsonValue(fs::relative(file, call.ctx.projectRoot, ec).generic_string()));
            items.Push(std::move(item));
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("playtests", std::move(items));
    result.Set("directory", JsonValue("Tests/Playtests"));
    return OkJson(std::move(result));
}

OpResult DoInputRecord(BusCall& call)
{
    editor::EditorContext& ctx = call.ctx;
    if (ctx.inputRecorder == nullptr || ctx.playMode == nullptr) {
        return OpResult::Err("NO_RECORDER", "The input recorder is not set.");
    }
    const std::string action = StringField(call.payload, "action");
    if (action == "start") {
        if (ctx.playMode->IsInEditor()) {
            return OpResult::Err("INVALID_PLAY_STATE", "Recording can be started only during Play.");
        }
        if (ctx.inputRecorder->IsRecording()) {
            return OpResult::Err("ALREADY_RECORDING", "Already recording.");
        }
        if (call.dryRun) {
            return DryRunPreview(call.type + ":start");
        }
        ctx.inputRecorder->Start();
        JsonValue result = JsonValue::MakeObject();
        result.Set("recording", JsonValue(true));
        return OkJson(std::move(result));
    }
    if (action != "stop") {
        return OpResult::Err("BAD_ARG", "action must be start or stop.");
    }
    if (!ctx.inputRecorder->IsRecording()) {
        return OpResult::Err("NOT_RECORDING", "Not recording.");
    }

    std::string requested = StringField(call.payload, "path");
    if (requested.empty()) {
        const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm local{};
        localtime_s(&local, &now);
        char stamp[32] = {};
        std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &local);
        requested = std::string("Tests/Playtests/Recordings/") + stamp + ".inputrec.json";
    }
    fs::path file;
    std::string relative;
    if (!ResolveProjectFile(ctx, requested, file, relative)) {
        return OpResult::Err("BAD_PATH", "path must be under projectRoot: " + requested);
    }
    if (call.dryRun) {
        return DryRunPreview(call.type + ":stop");
    }

    JsonValue recording = ctx.inputRecorder->Stop();
    const std::string text = SerializeJson(recording);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return OpResult::Err("WRITE_FAILED", "Cannot write: " + relative);
    }
    stream << text << '\n';

    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    const JsonValue* events = recording.Find("events");
    result.Set("events", JsonValue(static_cast<double>(events != nullptr ? events->AsArray().size() : 0)));
    result.Set("frames", *recording.Find("frames"));
    // 記録はロックステップの有無で再生時の進みが変わる。シナリオ側の lockstep と揃えて再生すること。
    result.Set("lockstep", JsonValue(static_cast<double>(fbzz::Time::GetLockstepDelta())));
    return OkJson(std::move(result));
}

/// @brief 今のビューポートを基準画像と 1 回だけ比べる。シナリオを書く前に閾値を探る用途。
OpResult DoVisualCompare(BusCall& call)
{
    editor::EditorContext& ctx = call.ctx;
    if (ctx.renderer == nullptr || ctx.resources == nullptr) {
        return OpResult::Err("NO_RENDERER", "The renderer is not initialized.");
    }
    const std::string view = StringField(call.payload, "view").empty() ? std::string("game") : StringField(call.payload, "view");
    if (view != "game" && view != "scene") {
        return OpResult::Err("BAD_ARG", "view must be game or scene.");
    }
    const std::string baselineName = StringField(call.payload, "baseline");
    if (baselineName.empty() || baselineName.find("..") != std::string::npos) {
        return OpResult::Err("BAD_ARG", "baseline (relative to Tests/Golden, without extension) is required.");
    }

    ctx.aiViewportRenderUntilFrame = std::max<std::uint64_t>(ctx.aiViewportRenderUntilFrame, fbzz::Time::frameCount + 8);
    const auto target = view == "game" ? call.state.gameViewportRT : call.state.sceneViewportRT;
    if (!target.IsValid()) {
        return OpResult::Err("NO_VIEWPORT", view + " view RT has not been created.");
    }
    if (call.dryRun && ReadOption(call.payload, "updateBaseline")) {
        return DryRunPreview(call.type + ":updateBaseline");
    }
    const auto& source = ctx.viewportCaptureFrames[view == "game" ? 1 : 0];
    if (!CanReadCaptureFrame(ctx, source, target, 0)) {
        return OpResult::Err("CAPTURE_NOT_READY", "CAPTURE_NOT_READY: wait until the view to compare has been rendered.");
    }
    std::vector<uint8_t> png;
    uint32_t width = 0;
    uint32_t height = 0;
    if (!ctx.renderer->CaptureRenderTargetToPng(target, *ctx.resources, png, width, height) || png.empty()) {
        return OpResult::Err("CAPTURE_FAILED", "Capture failed.");
    }

    const fs::path baselinePath = fs::path(ctx.projectRoot) / "Tests" / "Golden" / (baselineName + ".png");
    const fs::path outputDirectory = PlaytestOutputRoot(ctx) / "_visual";
    JsonValue result = JsonValue::MakeObject();
    result.Set("baseline", JsonValue(baselinePath.generic_string()));
    result.Set("provenance", source.Describe<JsonValue>("ViewportOutput", "Output"));

    if (ReadOption(call.payload, "updateBaseline")) {
        if (!playtest::WriteBinaryFile(baselinePath, png)) {
            return OpResult::Err("WRITE_FAILED", "Cannot write the baseline image.");
        }
        result.Set("status", JsonValue("updated"));
        return OkJson(std::move(result));
    }

    playtest::RgbaImage actual;
    playtest::RgbaImage baseline;
    std::vector<uint8_t> baselineBytes;
    if (!playtest::DecodePng(png, actual)) {
        return OpResult::Err("DECODE_FAILED", "Cannot decode the captured PNG.");
    }
    if (!playtest::ReadBinaryFile(baselinePath, baselineBytes) || !playtest::DecodePng(baselineBytes, baseline)) {
        return OpResult::Err("NO_BASELINE", "Baseline image not found: " + baselinePath.generic_string() + " (create it with updateBaseline=true)");
    }

    playtest::ImageDiffSettings settings;
    if (const JsonValue* threshold = call.payload.Find("pixelThreshold"); threshold != nullptr && threshold->IsNumber()) {
        settings.pixelThreshold = static_cast<float>(threshold->AsNumber());
    }
    const playtest::ImageDiffResult diff = playtest::CompareImages(actual, baseline, settings);
    if (!diff.comparable) {
        return OpResult::Err("SIZE_MISMATCH", "The dimensions differ from the baseline image.");
    }

    result.Set("meanDiff", JsonValue(diff.meanDiff));
    result.Set("badPixelRatio", JsonValue(diff.badPixelRatio));
    result.Set("width", JsonValue(static_cast<double>(width)));
    result.Set("height", JsonValue(static_cast<double>(height)));
    if (diff.badPixels > 0) {
        std::vector<uint8_t> diffPng;
        if (playtest::EncodePng(diff.diff, diffPng)) {
            const fs::path diffPath = outputDirectory / (baselineName + ".diff.png");
            if (!call.dryRun && playtest::WriteBinaryFile(diffPath, diffPng)) {
                result.Set("diffPath", JsonValue(diffPath.generic_string()));
            }
            result.Set("diffBase64", JsonValue(Base64Encode(diffPng)));
        }
    }
    return OkJson(std::move(result));
}

} // namespace

void RegisterPlaytestHandlers(BusHandlerTable& table)
{
    table.AddQuery("playtest.status", DoPlaytestStatus);
    table.AddQuery("playtest.list", DoPlaytestList);
    table.AddCommand("playtest.run", DoPlaytestRun);
    table.AddCommand("playtest.cancel", DoPlaytestCancel);
    table.AddCommand("input.record", DoInputRecord);
    // 基準画像の書き込み (updateBaseline) と差分画像の出力を伴うので Command 側に置く。
    table.AddCommand("visual.compare", DoVisualCompare);
}

} // namespace fbzz::editor::ai::bus
