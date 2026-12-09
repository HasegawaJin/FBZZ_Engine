/// @file    PlaytestRunner.cpp
/// @brief   Playtest シナリオのフレーム駆動実行。手順の語彙は Command Bus の要求そのもの。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Editor/Playtest/PlaytestRunner.hpp>

#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Playtest/ImageCompare.hpp>
#include <Editor/Playtest/PlaytestJson.hpp>
#include <Engine/Core/Timing/Time.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>

namespace fbzz::editor::playtest {

namespace {

using ai::JsonValue;

/// @note 1 フレームに続けて実行する手順の上限。待機の無い手順が延々と並んだシナリオでもフレームを止めないため。
constexpr size_t kMaxStepsPerFrame = 64;
constexpr uint64_t kDefaultWaitTimeoutFrames = 600;

std::string StringOf(const JsonValue& object, const char* key, const std::string& fallback = {})
{
    const JsonValue* value = object.Find(key);
    return (value != nullptr && value->IsString()) ? value->AsString() : fallback;
}

double NumberOf(const JsonValue& object, const char* key, double fallback)
{
    const JsonValue* value = object.Find(key);
    return (value != nullptr && value->IsNumber()) ? value->AsNumber() : fallback;
}

/// @brief 基準画像名はファイル名として安全な文字だけ許す (シナリオから Tests/Golden の外へ書かせない)。
bool IsSafeImageName(const std::string& name)
{
    if (name.empty() || name.size() > 128 || name.find("..") != std::string::npos) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
            || (character >= '0' && character <= '9') || character == '_' || character == '-' || character == '/';
    });
}

std::optional<JsonValue> ReadJsonFile(const std::filesystem::path& path, std::string& error)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "Cannot open: " + path.generic_string();
        return std::nullopt;
    }
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    std::string parseError;
    std::optional<JsonValue> value = ai::ParseJson(text, &parseError);
    if (!value.has_value()) {
        error = path.generic_string() + ": " + parseError;
    }
    return value;
}

/// @note 文字列展開をせず JSON の型を保つ。保存値を再帰展開しないため循環参照を作らない。
bool ResolveCaptured(const JsonValue& source, const JsonValue& captures, JsonValue& result, std::string& error, size_t depth = 0)
{
    if (depth > 64) {
        error = "The response reference depth exceeds the limit";
        return false;
    }
    if (source.IsObject()) {
        if (const JsonValue* reference = source.Find("$ref")) {
            if (source.AsObject().size() != 1 || !reference->IsString() || reference->AsString().empty()) {
                error = "$ref must be an object holding exactly one non-empty reference path";
                return false;
            }
            const JsonValue* captured = ResolveJsonPath(captures, reference->AsString());
            if (!captured) {
                error = "Response reference not captured yet: " + reference->AsString();
                return false;
            }
            result = *captured;
            return true;
        }
        result = JsonValue::MakeObject();
        for (const auto& [key, value] : source.AsObject()) {
            JsonValue resolved;
            if (!ResolveCaptured(value, captures, resolved, error, depth + 1)) {
                return false;
            }
            result.Set(key, std::move(resolved));
        }
    } else if (source.IsArray()) {
        result = JsonValue::MakeArray();
        for (const JsonValue& value : source.AsArray()) {
            JsonValue resolved;
            if (!ResolveCaptured(value, captures, resolved, error, depth + 1)) {
                return false;
            }
            result.AsArray().push_back(std::move(resolved));
        }
    } else {
        result = source;
    }
    return true;
}

bool CaptureKey(std::string_view key)
{
    return !key.empty() && key.size() <= 64 && std::all_of(key.begin(), key.end(), [](char value) {
        return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '_';
    });
}

bool ValidateCapture(const JsonValue& step, std::string& error)
{
    const JsonValue* capture = step.Find("capture");
    if (!capture) {
        return true;
    }
    if (!capture->IsObject() || capture->AsObject().size() > 64) {
        error = "capture must be an object of up to 64 save names and response paths";
        return false;
    }
    for (const auto& [key, path] : capture->AsObject())
        if (!CaptureKey(key) || !path.IsString()) {
            error = "capture has an invalid save name or response path";
            return false;
        }
    if (!StringOf(step, "expectError").empty()) {
        error = "A failed response cannot be captured";
        return false;
    }
    return true;
}

} // namespace

bool PlaytestRunner::Start(const JsonValue& scenario, const std::filesystem::path& scenarioPath,
                           const std::filesystem::path& projectRoot, const std::filesystem::path& outputDirectory,
                           PlaytestOptions options, std::string& error)
{
    if (IsRunning()) {
        error = "Another Playtest is running";
        return false;
    }
    if (!scenario.IsObject()) {
        error = "The scenario must be an object";
        return false;
    }
    if (const auto* force = scenario.Find("forceViewportRendering"); force && !force->IsBool()) {
        error = "forceViewportRendering must be a bool";
        return false;
    }
    const JsonValue* steps = scenario.Find("steps");
    if (steps == nullptr || !steps->IsArray() || steps->AsArray().empty()) {
        error = "steps (a non-empty array) is required";
        return false;
    }
    for (size_t index = 0; index < steps->AsArray().size(); ++index) {
        const JsonValue& step = steps->AsArray()[index];
        if (!step.IsObject() || StringOf(step, "do").empty()) {
            error = "steps[" + std::to_string(index) + "] has no do";
            return false;
        }
    }

    m_scenario = scenario;
    m_options = options;
    m_name = StringOf(scenario, "name", scenarioPath.empty() ? std::string("inline") : scenarioPath.stem().stem().string());
    m_scenarioDirectory = scenarioPath.empty() ? projectRoot : scenarioPath.parent_path();
    m_goldenDirectory = projectRoot / "Tests" / "Golden";
    m_outputDirectory = outputDirectory;
    m_reportPath = outputDirectory / "report.json";

    m_state = PlaytestState::RUNNING;
    m_stepIndex = 0;
    m_frame = 0;
    m_prepared = false;
    m_waitFrames = 0;
    m_stepFrame = 0;
    m_stepPhase = 0;
    m_replayEvents = JsonValue::MakeArray();
    m_replayCursor = 0;
    m_stepLog = JsonValue::MakeArray();
    m_images = JsonValue::MakeArray();
    m_captures = JsonValue::MakeObject();
    m_failure.clear();
    return true;
}

void PlaytestRunner::Cancel(const std::string& reason)
{
    if (!IsRunning()) {
        return;
    }
    m_failure = reason.empty() ? std::string("Canceled") : reason;
    Finish(PlaytestState::FAILED, nullptr);
}

bool PlaytestRunner::IsFluidPlaybackCaptureStep() const
{
    if (!IsRunning()) {
        return false;
    }
    const JsonValue* steps = m_scenario.Find("steps");
    if (steps == nullptr || !steps->IsArray() || m_stepIndex >= steps->AsArray().size()) {
        return false;
    }
    const JsonValue& step = steps->AsArray()[m_stepIndex];
    const std::string action = StringOf(step, "do");
    return (action == "capture" || action == "compareImage")
        && StringOf(step, "view") == "fluidBaked";
}

bool PlaytestRunner::CallBus(const PlaytestHooks& hooks, const char* kind, const JsonValue& payload,
                             JsonValue& result, std::string& errorCode, std::string& errorMessage)
{
    JsonValue resolved;
    if (!ResolveCaptured(payload, m_captures, resolved, errorMessage)) {
        errorCode = "PLAYTEST_REFERENCE";
        return false;
    }
    JsonValue request = JsonValue::MakeObject();
    request.Set("protocol", JsonValue(ai::kEditorProtocol));
    request.Set("id", JsonValue("playtest-" + std::to_string(++m_requestSerial)));
    request.Set("kind", JsonValue(kind));
    request.Set("payload", std::move(resolved));
    request.Set("dryRun", JsonValue(false));

    const std::string responseLine = hooks.bus ? hooks.bus(ai::SerializeJson(request)) : std::string{};
    std::string parseError;
    std::optional<JsonValue> response = ai::ParseJson(responseLine, &parseError);
    if (!response.has_value()) {
        errorCode = "BAD_RESPONSE";
        errorMessage = "Cannot parse the bus response: " + parseError;
        return false;
    }
    const JsonValue* ok = response->Find("ok");
    if (ok != nullptr && ok->AsBool()) {
        const JsonValue* value = response->Find("result");
        result = value != nullptr ? *value : JsonValue::MakeObject();
        return true;
    }
    if (const JsonValue* error = response->Find("error"); error != nullptr && error->IsObject()) {
        errorCode = StringOf(*error, "code", "ERROR");
        errorMessage = StringOf(*error, "message");
    } else {
        errorCode = "ERROR";
    }
    return false;
}

bool PlaytestRunner::CaptureResult(const JsonValue& step, const JsonValue& result, std::string& error)
{
    const JsonValue* capture = step.Find("capture");
    if (!capture) {
        return true;
    }
    if (!capture->IsObject()) {
        error = "capture must be an object of save names and response paths";
        return false;
    }
    JsonValue next = m_captures;
    for (const auto& [key, path] : capture->AsObject()) {
        if (!CaptureKey(key) || !path.IsString()) {
            error = "capture has an invalid save name or response path";
            return false;
        }
        const JsonValue* value = ResolveJsonPath(result, path.AsString());
        if (!value) {
            error = "capture response path not found: " + path.AsString();
            return false;
        }
        next.Set(key, *value);
    }
    if (next.AsObject().size() > 64 || ai::SerializeJson(next).size() > 1024U * 1024U) {
        error = "capture count or retained size exceeds the limit";
        return false;
    }
    m_captures = std::move(next);
    return true;
}

void PlaytestRunner::RecordStep(bool ok, const std::string& message, const JsonValue* result)
{
    const JsonValue* steps = m_scenario.Find("steps");
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("index", JsonValue(static_cast<double>(m_stepIndex)));
    if (steps != nullptr && m_stepIndex < steps->AsArray().size()) {
        entry.Set("do", JsonValue(StringOf(steps->AsArray()[m_stepIndex], "do")));
    }
    entry.Set("frame", JsonValue(static_cast<double>(m_frame)));
    entry.Set("ok", JsonValue(ok));
    if (!message.empty()) {
        entry.Set("message", JsonValue(message));
    }
    if (result != nullptr) {
        entry.Set("result", *result);
    }
    m_stepLog.Push(std::move(entry));
}

PlaytestRunner::StepResult PlaytestRunner::Fail(const std::string& message, const JsonValue* result)
{
    m_failure = message;
    RecordStep(false, message, result);
    return StepResult::FAIL;
}

void PlaytestRunner::Tick(const PlaytestHooks& hooks)
{
    if (!IsRunning()) {
        return;
    }
    ++m_frame;
    const JsonValue::Array& steps = m_scenario.Find("steps")->AsArray();
    // タイミングのシナリオは通常のビューポートのレイアウトを使える。画像のステップは、自分の対象を自分で用意する。
    const auto* forceViewports = m_scenario.Find("forceViewportRendering");
    // Fluid の専用 RT を撮る間は、WARP で高価な Scene / Game の描画を起こさない。
    if ((!forceViewports || forceViewports->AsBool()) && hooks.keepViewportsRendering && m_stepIndex < steps.size()
        && StringOf(steps[m_stepIndex], "view") != "fluidBaked") {
        hooks.keepViewportsRendering();
    }

    if (!m_prepared) {
        m_prepared = true;
        const double lockstep = NumberOf(m_scenario, "lockstep", 1.0 / 60.0);
        fbzz::Time::SetLockstepDelta(static_cast<float>(lockstep));
        if (const std::string scene = StringOf(m_scenario, "scene"); !scene.empty()) {
            JsonValue payload = JsonValue::MakeObject();
            payload.Set("t", JsonValue("scene.open"));
            payload.Set("path", JsonValue(scene));
            payload.Set("discardUnsaved", JsonValue(true));
            JsonValue result;
            std::string code;
            std::string message;
            if (!CallBus(hooks, "command", payload, result, code, message)) {
                m_failure = "Cannot open the scene (" + code + "): " + message;
                Finish(PlaytestState::FAILED, &hooks);
                return;
            }
            // 開いた直後のフレームはリソースの作り直し中。2 フレーム置いてから手順に入る。
            m_waitFrames = 2;
        }
    }

    if (m_waitFrames > 0) {
        --m_waitFrames;
        return;
    }

    for (size_t executed = 0; executed < kMaxStepsPerFrame && m_stepIndex < steps.size(); ++executed) {
        const StepResult result = RunStep(steps[m_stepIndex], hooks);
        if (result == StepResult::WAIT) {
            return;
        }
        if (result == StepResult::FAIL) {
            Finish(PlaytestState::FAILED, &hooks);
            return;
        }

        ++m_stepIndex;
        m_stepFrame = 0;
        m_stepPhase = 0;
        m_replayEvents = JsonValue::MakeArray();
        m_replayCursor = 0;
        if (m_waitFrames > 0) {
            return;
        }
    }
    if (m_stepIndex >= steps.size()) {
        Finish(PlaytestState::PASSED, &hooks);
    }
}

PlaytestRunner::StepResult PlaytestRunner::RunStep(const JsonValue& step, const PlaytestHooks& hooks)
{
    const std::string action = StringOf(step, "do");
    JsonValue result;
    std::string code;
    std::string message;

    const auto playControl = [&](const char* playAction, uint64_t settleFrames) {
        JsonValue payload = JsonValue::MakeObject();
        payload.Set("t", JsonValue("play.control"));
        payload.Set("action", JsonValue(playAction));
        if (!CallBus(hooks, "command", payload, result, code, message)) {
            return Fail(std::string("play.control ") + playAction + " failed (" + code + "): " + message);
        }
        m_waitFrames = settleFrames;
        RecordStep(true, {});
        return StepResult::DONE;
    };

    if (action == "play") {
        return playControl("start", 1);
    }
    // Stop の復元は次フレームの ApplyPendingRestore で起きる。2 フレーム置いてから次へ進む。
    if (action == "stop") {
        return playControl("stop", 2);
    }
    if (action == "pause") {
        return playControl("pause", 0);
    }
    if (action == "resume") {
        return playControl("resume", 0);
    }

    if (action == "frames") {
        const double count = NumberOf(step, "count", 1.0);
        if (count < 0.0 || count > 1000000.0) {
            return Fail("frames.count is out of range");
        }
        m_waitFrames = static_cast<uint64_t>(count);
        RecordStep(true, {});
        return StepResult::DONE;
    }

    if (action == "waitSeconds") {
        const double seconds = NumberOf(step, "seconds", -1.0);
        if (!std::isfinite(seconds) || seconds < 0.0 || seconds > 3600.0) {
            return Fail("waitSeconds.seconds is out of range");
        }
        const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (m_stepPhase == 0) {
            m_stepFrame = now;
            m_stepPhase = 1;
        }
        // 描画を継続し、FPS や Time の固定刻み・timeScale に依存せず待つ。
        const double elapsed = static_cast<double>(now - m_stepFrame) / 1000000.0;
        if (elapsed < seconds) {
            return StepResult::WAIT;
        }
        result = JsonValue::MakeObject();
        result.Set("requestedSeconds", JsonValue(seconds));
        result.Set("elapsedSeconds", JsonValue(elapsed));
        result.Set("clock", JsonValue("steady_clock"));
        RecordStep(true, {}, &result);
        return StepResult::DONE;
    }

    if (action == "log") {
        RecordStep(true, StringOf(step, "message"));
        return StepResult::DONE;
    }

    if (action == "bus" || action == "input") {
        JsonValue payload;
        if (action == "input") {
            const JsonValue* inject = step.Find("inject");
            if (inject == nullptr || !inject->IsObject()) {
                return Fail("input requires an inject object");
            }
            payload = *inject;
            payload.Set("t", JsonValue("input.inject"));
        } else {
            const JsonValue* request = step.Find("request");
            if (request == nullptr || !request->IsObject() || StringOf(*request, "t").empty()) {
                return Fail("bus requires a request with t");
            }
            payload = *request;
        }
        const std::string kind = StringOf(step, "kind", "command");
        if (kind != "command" && kind != "query") {
            return Fail("kind must be command or query");
        }
        if (!ValidateCapture(step, message)) {
            return Fail(message);
        }
        const bool ok = CallBus(hooks, kind.c_str(), payload, result, code, message);
        const std::string expectError = StringOf(step, "expectError");
        if (!expectError.empty()) {
            if (ok) {
                return Fail(StringOf(payload, "t") + " succeeded but was expected to fail with " + expectError);
            }
            if (code != expectError) {
                return Fail(StringOf(payload, "t") + " failed with code " + code + " (expected " + expectError + ")");
            }
            RecordStep(true, "expected " + code);
            return StepResult::DONE;
        }
        if (!ok) {
            return Fail(StringOf(payload, "t") + " failed (" + code + "): " + message);
        }
        if (!CaptureResult(step, result, message)) {
            return Fail("The operation succeeded but saving the response failed: " + message, &result);
        }
        // query と保存対象 command の応答を報告へ残し、次手順に渡した値を追跡できるようにする。
        RecordStep(true, {}, kind == "query" || step.Find("capture") ? &result : nullptr);
        return StepResult::DONE;
    }

    if (action == "assert") {
        return RunQueryCondition(step, hooks, false);
    }
    if (action == "waitUntil") {
        return RunQueryCondition(step, hooks, true);
    }
    if (action == "replay") {
        return RunReplay(step, hooks);
    }
    if (action == "capture") {
        return RunCompareImage(step, hooks, true);
    }
    if (action == "compareImage") {
        return RunCompareImage(step, hooks, false);
    }

    return Fail("Unknown step: " + action);
}

PlaytestRunner::StepResult PlaytestRunner::RunQueryCondition(const JsonValue& step, const PlaytestHooks& hooks, bool waiting)
{
    const JsonValue* query = step.Find("query");
    if (query == nullptr || !query->IsObject() || StringOf(*query, "t").empty()) {
        return Fail("query (an object with t) is required");
    }
    const std::string kind = StringOf(step, "kind", "query");
    const std::string path = StringOf(step, "path");
    const std::string op = StringOf(step, "op", "exists");

    JsonValue result;
    std::string code;
    std::string message;
    std::string detail;
    bool satisfied = false;
    if (!ValidateCapture(step, message)) {
        return Fail(message);
    }
    JsonValue expected;
    const JsonValue* value = step.Find("value");
    if (value) {
        if (!ResolveCaptured(*value, m_captures, expected, message)) {
            return Fail(message);
        }
        value = &expected;
    }
    if (CallBus(hooks, kind.c_str(), *query, result, code, message)) {
        satisfied = EvaluateJsonCondition(ResolveJsonPath(result, path), op, value, detail);
    } else {
        if (code == "PLAYTEST_REFERENCE") {
            return Fail(message);
        }
        detail = StringOf(*query, "t") + " failed (" + code + "): " + message;
    }

    if (satisfied) {
        if (!CaptureResult(step, result, message)) {
            return Fail("The condition held but saving the response failed: " + message, &result);
        }
        RecordStep(true, waiting ? "satisfied after " + std::to_string(m_stepFrame) + " frames" : std::string{});
        return StepResult::DONE;
    }
    if (!waiting) {
        return Fail(StringOf(*query, "t") + " " + path + ": " + detail);
    }

    const uint64_t timeout = static_cast<uint64_t>(NumberOf(step, "timeoutFrames", static_cast<double>(kDefaultWaitTimeoutFrames)));
    if (++m_stepFrame > timeout) {
        return Fail("waitUntil did not hold within " + std::to_string(timeout) + " frames: " + StringOf(*query, "t") + " " + path + ": " + detail);
    }
    return StepResult::WAIT;
}

PlaytestRunner::StepResult PlaytestRunner::RunReplay(const JsonValue& step, const PlaytestHooks& hooks)
{
    if (m_stepPhase == 0) {
        const std::string file = StringOf(step, "file");
        if (file.empty()) {
            return Fail("replay requires file");
        }
        std::string error;
        std::optional<JsonValue> recording = ReadJsonFile(m_scenarioDirectory / file, error);
        if (!recording.has_value()) {
            return Fail("Cannot read the input sequence: " + error);
        }
        const JsonValue* events = recording->Find("events");
        if (events == nullptr || !events->IsArray()) {
            return Fail("The input sequence has no events: " + file);
        }
        m_replayEvents = *events;
        m_replayCursor = 0;
        m_stepFrame = 0;
        m_stepPhase = 1;
    }

    const JsonValue::Array& events = m_replayEvents.AsArray();
    while (m_replayCursor < events.size()) {
        const JsonValue& event = events[m_replayCursor];
        const double frame = NumberOf(event, "frame", 0.0);
        if (frame > static_cast<double>(m_stepFrame)) {
            break;
        }
        const JsonValue* inject = event.Find("inject");
        if (inject != nullptr && inject->IsObject()) {
            JsonValue payload = *inject;
            payload.Set("t", JsonValue("input.inject"));
            JsonValue result;
            std::string code;
            std::string message;
            if (!CallBus(hooks, "command", payload, result, code, message)) {
                return Fail("replay injection failed (frame " + std::to_string(static_cast<long long>(frame)) + ", " + code + "): " + message);
            }
        }
        ++m_replayCursor;
    }
    if (m_replayCursor >= events.size()) {
        // 押したまま終わった入力を残すと、後続の手順が «押しっぱなし» の世界を観測する。
        JsonValue clear = JsonValue::MakeObject();
        clear.Set("t", JsonValue("input.inject"));
        clear.Set("kind", JsonValue("clear"));
        JsonValue result;
        std::string code;
        std::string message;
        CallBus(hooks, "command", clear, result, code, message);
        RecordStep(true, std::to_string(events.size()) + " events over " + std::to_string(m_stepFrame + 1) + " frames");
        return StepResult::DONE;
    }
    ++m_stepFrame;
    return StepResult::WAIT;
}

PlaytestRunner::StepResult PlaytestRunner::RunCompareImage(const JsonValue& step, const PlaytestHooks& hooks, bool captureOnly)
{
    const std::string name = StringOf(step, captureOnly ? "name" : "baseline");
    if (!IsSafeImageName(name)) {
        return Fail(std::string(captureOnly ? "name" : "baseline") + " may contain only alphanumerics, _, - and /: " + name);
    }
    const std::string view = StringOf(step, "view", "game");
    if (view != "game" && view != "scene" && view != "fluidBaked") {
        return Fail("view must be game, scene or fluidBaked");
    }

    JsonValue image = JsonValue::MakeObject();
    image.Set("name", JsonValue(name));
    image.Set("view", JsonValue(view));

    if (!captureOnly && m_options.skipImages) {
        image.Set("status", JsonValue("skipped"));
        m_images.Push(std::move(image));
        RecordStep(true, "skipped (skipImages)");
        return StepResult::DONE;
    }

    // RT の中身は撮影を要求したフレームにはまだ描かれていない。描き続けさせてから 2 フレーム置く。
    if (m_stepPhase == 0) {
        if (view == "fluidBaked") {
            if (!hooks.prepareFluidPlayback) {
                return Fail("Capturing the Fluid playback view is not supported");
            }
            std::string error;
            if (!hooks.prepareFluidPlayback(step, error)) {
                return Fail(error.empty() ? "Cannot prepare the Fluid playback view" : error);
            }
        } else if (hooks.keepViewportsRendering) {
            hooks.keepViewportsRendering();
        }
        m_stepPhase = 1;
        m_stepFrame = 2;
        return StepResult::WAIT;
    }
    if (m_stepFrame > 0 && --m_stepFrame > 0) {
        return StepResult::WAIT;
    }

    std::vector<uint8_t> png;
    if (!hooks.capture || !hooks.capture(view, png) || png.empty()) {
        return Fail("Cannot capture the " + view + " view");
    }
    RgbaImage actual;
    if (!DecodePng(png, actual)) {
        return Fail("Cannot decode the captured PNG");
    }

    const std::filesystem::path actualPath = m_outputDirectory / (name + ".actual.png");
    const std::filesystem::path diffPath = m_outputDirectory / (name + ".diff.png");
    const std::filesystem::path baselinePath = m_goldenDirectory / (name + ".png");
    if (!WriteBinaryFile(actualPath, png)) {
        return Fail("Cannot write the actual image: " + actualPath.generic_string());
    }
    image.Set("actual", JsonValue(actualPath.generic_string()));
    image.Set("width", JsonValue(static_cast<double>(actual.width)));
    image.Set("height", JsonValue(static_cast<double>(actual.height)));

    if (view == "fluidBaked" && step.Find("minForegroundPixels") != nullptr) {
        const double minimum = NumberOf(step, "minForegroundPixels", -1.0);
        if (!std::isfinite(minimum) || minimum < 0.0 || std::floor(minimum) != minimum
            || minimum > static_cast<double>(actual.width) * actual.height) {
            return Fail("minForegroundPixels must be a non-negative integer within the image");
        }
        // 背景だけの撮影を検出する。左上は比較プレビューの背景領域として使う。
        const auto* background = actual.pixels.data();
        std::size_t foregroundPixels = 0;
        for (std::size_t pixel = 0; pixel < actual.pixels.size(); pixel += 4) {
            const bool changed = std::abs(static_cast<int>(actual.pixels[pixel]) - background[0]) > 16
                || std::abs(static_cast<int>(actual.pixels[pixel + 1]) - background[1]) > 16
                || std::abs(static_cast<int>(actual.pixels[pixel + 2]) - background[2]) > 16;
            foregroundPixels += changed ? 1 : 0;
        }
        image.Set("foregroundPixels", JsonValue(static_cast<double>(foregroundPixels)));
        if (foregroundPixels < static_cast<std::size_t>(minimum)) {
            image.Set("status", JsonValue("empty-playback"));
            m_images.Push(std::move(image));
            return Fail("The Fluid playback view shows only the background: " + std::to_string(foregroundPixels)
                + " / " + std::to_string(static_cast<std::size_t>(minimum)) + " pixels");
        }
    }

    if (captureOnly) {
        image.Set("status", JsonValue("captured"));
        m_images.Push(std::move(image));
        RecordStep(true, actualPath.generic_string());
        return StepResult::DONE;
    }

    image.Set("baseline", JsonValue(baselinePath.generic_string()));
    if (m_options.updateBaselines) {
        if (!WriteBinaryFile(baselinePath, png)) {
            return Fail("Cannot write the baseline image: " + baselinePath.generic_string());
        }
        image.Set("status", JsonValue("updated"));
        m_images.Push(std::move(image));
        RecordStep(true, "baseline updated");
        return StepResult::DONE;
    }

    std::vector<uint8_t> baselineBytes;
    RgbaImage baseline;
    if (!ReadBinaryFile(baselinePath, baselineBytes) || !DecodePng(baselineBytes, baseline)) {
        image.Set("status", JsonValue("missing-baseline"));
        m_images.Push(std::move(image));
        return Fail("The baseline image is missing: " + baselinePath.generic_string() + " (create it with updateBaselines, check it by eye, then commit it)");
    }

    ImageDiffSettings settings;
    settings.pixelThreshold = static_cast<float>(NumberOf(step, "pixelThreshold", 0.1));
    const ImageDiffResult diff = CompareImages(actual, baseline, settings);
    if (!diff.comparable) {
        image.Set("status", JsonValue("size-mismatch"));
        m_images.Push(std::move(image));
        return Fail("The size differs from the baseline image: " + std::to_string(actual.width) + "x" + std::to_string(actual.height)
            + " vs " + std::to_string(baseline.width) + "x" + std::to_string(baseline.height));
    }

    const double maxMeanDiff = NumberOf(step, "maxMeanDiff", 0.01);
    const double maxBadPixelRatio = NumberOf(step, "maxBadPixelRatio", 0.005);
    const bool pass = diff.meanDiff <= maxMeanDiff && diff.badPixelRatio <= maxBadPixelRatio;
    image.Set("meanDiff", JsonValue(diff.meanDiff));
    image.Set("badPixelRatio", JsonValue(diff.badPixelRatio));
    if (diff.badPixels > 0) {
        std::vector<uint8_t> diffPng;
        if (EncodePng(diff.diff, diffPng) && WriteBinaryFile(diffPath, diffPng)) {
            image.Set("diff", JsonValue(diffPath.generic_string()));
        }
    }
    image.Set("status", JsonValue(pass ? "passed" : "failed"));
    m_images.Push(std::move(image));

    const std::string summary = "meanDiff=" + std::to_string(diff.meanDiff) + " (max " + std::to_string(maxMeanDiff)
        + "), badPixelRatio=" + std::to_string(diff.badPixelRatio) + " (max " + std::to_string(maxBadPixelRatio) + ")";
    if (!pass) {
        return Fail("The picture differs from the baseline image: " + name + " " + summary);
    }
    RecordStep(true, summary);
    return StepResult::DONE;
}

void PlaytestRunner::Finish(PlaytestState state, const PlaytestHooks* hooks)
{
    m_state = state;
    if (hooks != nullptr) {
        JsonValue result;
        std::string code;
        std::string message;
        JsonValue clear = JsonValue::MakeObject();
        clear.Set("t", JsonValue("input.inject"));
        clear.Set("kind", JsonValue("clear"));
        CallBus(*hooks, "command", clear, result, code, message);

        JsonValue stateQuery = JsonValue::MakeObject();
        stateQuery.Set("t", JsonValue("editor.state"));
        if (CallBus(*hooks, "query", stateQuery, result, code, message) && StringOf(result, "playState") != "editor") {
            JsonValue stop = JsonValue::MakeObject();
            stop.Set("t", JsonValue("play.control"));
            stop.Set("action", JsonValue("stop"));
            CallBus(*hooks, "command", stop, result, code, message);
        }
    }
    fbzz::Time::SetLockstepDelta(0.0f);

    std::error_code ec;
    std::filesystem::create_directories(m_outputDirectory, ec);
    std::ofstream stream(m_reportPath, std::ios::binary | std::ios::trunc);
    if (stream) {
        stream << ai::SerializeJson(Report()) << '\n';
    }
}

JsonValue PlaytestRunner::Report() const
{
    JsonValue report = JsonValue::MakeObject();
    report.Set("name", JsonValue(m_name));
    const char* stateName = m_state == PlaytestState::RUNNING ? "running"
        : m_state == PlaytestState::PASSED ? "passed"
        : m_state == PlaytestState::FAILED ? "failed" : "idle";
    report.Set("state", JsonValue(stateName));
    report.Set("frame", JsonValue(static_cast<double>(m_frame)));
    const JsonValue* steps = m_scenario.Find("steps");
    report.Set("stepIndex", JsonValue(static_cast<double>(m_stepIndex)));
    report.Set("stepCount", JsonValue(static_cast<double>(steps != nullptr ? steps->AsArray().size() : 0)));
    if (!m_failure.empty()) {
        report.Set("failure", JsonValue(m_failure));
    }
    report.Set("steps", m_stepLog);
    report.Set("images", m_images);
    if (!m_reportPath.empty()) {
        report.Set("reportPath", JsonValue(m_reportPath.generic_string()));
    }
    return report;
}

} // namespace fbzz::editor::playtest
