/// @file    PlayHandlers.cpp
/// @brief   Play 制御・入力注入・ビューポートの撮影とカメラ (play.* / input.* / viewport.*)。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"
#include "PayloadArgs.hpp"
#include "OperatorBacked.hpp"

#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/Ai/Bus/OperatorBridge.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Playtest/ImageCompare.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <cstdint>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

/// @brief 指定 View の RT を PNG(base64) にして返す (viewport.capture)。
/// @note w/hはPNGの上限枠。描画先・投影・撮影元は変更せず、縦横比を保つ。
OpResult DoViewportCapture(editor::EditorContext& ctx, renderer::ResourceHandle<renderer::RenderTargetTag> rt,
    uint32_t requestedWidth, uint32_t requestedHeight)
{
    if (ctx.renderer == nullptr || ctx.resources == nullptr) {
        return OpResult::Err("NO_RENDERER", "The renderer is not initialized.");
    }
    if (!rt.IsValid()) {
        return OpResult::Err("NO_VIEWPORT", "The Scene View RT has not been created.");
    }

    std::vector<uint8_t> png;
    uint32_t width = 0;
    uint32_t height = 0;
    if (!ctx.renderer->CaptureRenderTargetToPng(rt, *ctx.resources, png, width, height) || png.empty()) {
        return OpResult::Err("CAPTURE_FAILED", "Failed to capture the viewport.");
    }
    if (width == 0 || height == 0) {
        return OpResult::Err("CAPTURE_FAILED", "The capture source dimensions are invalid.");
    }
    const uint32_t sourceWidth = width, sourceHeight = height;
    if (requestedWidth || requestedHeight) {
        const uint32_t boundWidth = requestedWidth ? requestedWidth : 4096;
        const uint32_t boundHeight = requestedHeight ? requestedHeight : 4096;
        const double scale = std::min(static_cast<double>(boundWidth) / width, static_cast<double>(boundHeight) / height);
        const uint32_t outputWidth = std::clamp(static_cast<uint32_t>(std::lround(width * scale)), 1u, boundWidth);
        const uint32_t outputHeight = std::clamp(static_cast<uint32_t>(std::lround(height * scale)), 1u, boundHeight);
        if (outputWidth != width || outputHeight != height) {
            playtest::RgbaImage input;
            if (!playtest::DecodePng(png, input) || input.width != width || input.height != height) {
                return OpResult::Err("DECODE_FAILED", "The captured PNG and the render source have different dimensions.");
            }
            playtest::RgbaImage output{outputWidth, outputHeight, {}};
            output.pixels.resize(static_cast<size_t>(outputWidth) * outputHeight * 4);
            for (uint32_t y = 0; y < outputHeight; ++y) {
                const double sourceY = std::clamp((y + 0.5) * height / outputHeight - 0.5, 0.0, static_cast<double>(height - 1));
                const uint32_t y0 = static_cast<uint32_t>(sourceY), y1 = std::min(y0 + 1, height - 1);
                const double ty = sourceY - y0;
                for (uint32_t x = 0; x < outputWidth; ++x) {
                    const double sourceX = std::clamp((x + 0.5) * width / outputWidth - 0.5, 0.0, static_cast<double>(width - 1));
                    const uint32_t x0 = static_cast<uint32_t>(sourceX), x1 = std::min(x0 + 1, width - 1);
                    const double tx = sourceX - x0;
                    for (size_t channel = 0; channel < 4; ++channel) {
                        const auto sample = [&input, width, channel](uint32_t sx, uint32_t sy) {
                            return static_cast<double>(input.pixels[(static_cast<size_t>(sy) * width + sx) * 4 + channel]);
                        };
                        const double top = std::lerp(sample(x0, y0), sample(x1, y0), tx);
                        const double bottom = std::lerp(sample(x0, y1), sample(x1, y1), tx);
                        output.pixels[(static_cast<size_t>(y) * outputWidth + x) * 4 + channel] =
                            static_cast<uint8_t>(std::lround(std::lerp(top, bottom, ty)));
                    }
                }
            }
            if (!playtest::EncodePng(output, png)) {
                return OpResult::Err("ENCODE_FAILED", "Cannot resize the captured PNG.");
            }
            width = outputWidth;
            height = outputHeight;
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("mimeType", JsonValue("image/png"));
    result.Set("base64", JsonValue(Base64Encode(png)));
    result.Set("width", JsonValue(static_cast<int>(width)));
    result.Set("height", JsonValue(static_cast<int>(height)));
    result.Set("sourceWidth", JsonValue(static_cast<int>(sourceWidth)));
    result.Set("sourceHeight", JsonValue(static_cast<int>(sourceHeight)));
    return OkJson(std::move(result));
}

/// @brief PNG に描画入力時点の GameObject 座標と投影ピクセル位置を添える。
void AddSemanticViewportData(JsonValue& result, const RenderCaptureFrame& source)
{
    const float width = static_cast<float>(result.Find("width")->AsNumber());
    const float height = static_cast<float>(result.Find("height")->AsNumber());
    const math::Matrix4 viewProjection = source.camera.GetViewProjection();

    JsonValue objects = JsonValue::MakeArray();
    for (const auto& go : source.objects) {
        const math::Vector3 worldPosition = go.position;
        const math::Vector4 clip = viewProjection * math::Vector4(worldPosition, 1.0f);
        const bool inFront = clip.w > 0.00001f;
        const float ndcX = inFront ? clip.x / clip.w : 0.0f;
        const float ndcY = inFront ? clip.y / clip.w : 0.0f;
        const float ndcZ = inFront ? clip.z / clip.w : 0.0f;
        const bool visible = inFront && ndcX >= -1.0f && ndcX <= 1.0f
            && ndcY >= -1.0f && ndcY <= 1.0f && ndcZ >= 0.0f && ndcZ <= 1.0f;

        JsonValue object = JsonValue::MakeObject();
        object.Set("id", JsonValue(go.id));
        object.Set("name", JsonValue(go.name));
        object.Set("worldPosition", VectorToJson(worldPosition));
        object.Set("visible", JsonValue(visible));
        object.Set("depth", JsonValue(ndcZ));
        JsonValue pixel = JsonValue::MakeArray();
        pixel.Push(JsonValue((ndcX * 0.5f + 0.5f) * width));
        pixel.Push(JsonValue((1.0f - (ndcY * 0.5f + 0.5f)) * height));
        object.Set("pixel", std::move(pixel));
        if (!go.parent.empty()) {
            object.Set("parent", JsonValue(go.parent));
        }
        objects.Push(std::move(object));
    }
    result.Set("objects", std::move(objects));
    result.Set("cameraPosition", VectorToJson(source.camera.m_position));
}

/// @brief Play 中のゲームへ仮想入力を注入する (input.inject)。
OpResult DoInputInject(editor::EditorContext& ctx, const JsonValue& payload, bool dryRun)
{
    if (ctx.playMode == nullptr) {
        return OpResult::Err("NO_PLAY_MODE", "PlayModeController is not set.");
    }
    const std::string kind = StringField(payload, "kind");
    if (kind != "clear" && ctx.playMode->IsInEditor()) {
        return OpResult::Err("INVALID_PLAY_STATE", "Input injection can run only during Play/Pause.");
    }
    if (dryRun) {
        return DryRunPreview("input.inject:" + kind);
    }
    bool applied = false;
    if (kind == "clear") {
        input::Input::ClearInjected();
        applied = true;
    } else if (kind == "key") {
        const int key = VirtualKeyFromName(StringField(payload, "key"));
        const JsonValue* pressed = payload.Find("pressed");
        if (key < 0 || pressed == nullptr || !pressed->IsBool()) {
            return OpResult::Err("BAD_ARG", "A valid key / pressed is required.");
        }
        applied = input::Input::InjectKey(static_cast<uint32_t>(key), pressed->AsBool());
    } else if (kind == "axis") {
        const std::string axis = StringField(payload, "axis");
        const JsonValue* value = payload.Find("value");
        if (value == nullptr || !value->IsNumber()) {
            return OpResult::Err("BAD_ARG", "axis / value are required.");
        }
        applied = input::Input::SetVirtualAxis(axis, static_cast<float>(value->AsNumber()));
    } else if (kind == "gamepadAxis") {
        const std::string axis = StringField(payload, "axis");
        const JsonValue* value = payload.Find("value");
        if (value == nullptr || !value->IsNumber()) {
            return OpResult::Err("BAD_ARG", "axis / value are required.");
        }
        applied = input::Input::SetVirtualAxis(axis, static_cast<float>(value->AsNumber()));
    } else if (kind == "gamepadButton") {
        const std::string buttonName = StringField(payload, "buttonName");
        const JsonValue* pressed = payload.Find("pressed");
        if (pressed == nullptr || !pressed->IsBool()) {
            return OpResult::Err("BAD_ARG", "buttonName / pressed are required.");
        }
        applied = input::Input::SetVirtualButton(buttonName, pressed->AsBool());
    } else if (kind == "mouseButton") {
        const JsonValue* button = payload.Find("button");
        const JsonValue* pressed = payload.Find("pressed");
        if (button == nullptr || !button->IsNumber() || pressed == nullptr || !pressed->IsBool()) {
            return OpResult::Err("BAD_ARG", "button / pressed are required.");
        }
        applied = input::Input::InjectMouseButton(button->AsInt(), pressed->AsBool());
    } else if (kind == "mousePosition" || kind == "mouseDelta") {
        const JsonValue* value = payload.Find("value");
        if (value == nullptr || !value->IsArray() || value->AsArray().size() < 2
            || !value->AsArray()[0].IsNumber() || !value->AsArray()[1].IsNumber()) {
            return OpResult::Err("BAD_ARG", "value=[x,y] is required.");
        }
        const math::Vector2 vector{
            static_cast<float>(value->AsArray()[0].AsNumber()),
            static_cast<float>(value->AsArray()[1].AsNumber())
        };
        if (kind == "mousePosition") {
            input::Input::InjectMousePosition(vector);
        } else {
            input::Input::InjectMouseDelta(vector);
        }
        applied = true;
    } else if (kind == "mouseScroll") {
        const JsonValue* value = payload.Find("value");
        if (value == nullptr || !value->IsNumber()) {
            return OpResult::Err("BAD_ARG", "value is required.");
        }
        input::Input::InjectMouseScroll(static_cast<float>(value->AsNumber()));
        applied = true;
    } else {
        return OpResult::Err("BAD_ARG", "Unknown input kind: " + kind);
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("applied", JsonValue(applied));
    result.Set("kind", JsonValue(kind));
    return applied ? OkJson(std::move(result)) : OpResult::Err("INPUT_REJECTED", "The input value is out of range.");
}

/// @note Play のスナップショットとランタイム設定の所有権は、UI と共通の operator 経路で更新する。
OpResult DoPlayControl(editor::EditorContext& ctx, const JsonValue& payload, bool dryRun)
{
    const std::string type = "play.control";
    if (ctx.playMode == nullptr || ctx.activeScene == nullptr) {
        return OpResult::Err("NO_PLAY_MODE", "PlayModeController or Scene is not set.");
    }
    const bool standaloneActive = ctx.standalonePlay && ctx.standalonePlay->IsActive();
    const std::string action = StringField(payload, "action");
    if (dryRun) {
        return DryRunPreview(type + ":" + action);
    }
    const char* operatorId = nullptr;
    if (action == "start") {
        if (ctx.managedBuildBusy) {
            return OpResult::Err("MANAGED_BUILD_BUSY", "Play cannot be started while a C# build is being applied.");
        }
        if (standaloneActive || !ctx.playMode->IsInEditor()) {
            return OpResult::Err("INVALID_PLAY_STATE", "Play can be started only from the Editor state.");
        }
        operatorId = "play.start";
    } else if (action == "stop") {
        if (!standaloneActive && ctx.playMode->IsInEditor() && !editor::CanInvokeOperator(ctx, "play.stop")) {
            return OpResult::Err("INVALID_PLAY_STATE", "Play Mode has not been started.");
        }
        operatorId = "play.stop";
    } else if (action == "pause") {
        if (!ctx.playMode->IsPlaying()) {
            return OpResult::Err("INVALID_PLAY_STATE", "Pause can be executed only in the Playing state.");
        }
        operatorId = "play.pause";
    } else if (action == "resume") {
        if (!ctx.playMode->IsPaused()) {
            return OpResult::Err("INVALID_PLAY_STATE", "Resume can be executed only in the Paused state.");
        }
        operatorId = "play.pause";
    } else if (action == "step") {
        if (!ctx.playMode->IsPaused()) {
            return OpResult::Err("INVALID_PLAY_STATE", "Step can be executed only in the Paused state.");
        }
        operatorId = "play.step";
    } else {
        return OpResult::Err("BAD_ARG", "Unknown Play action: " + action);
    }
    JsonValue operatorPayload = JsonValue::MakeObject();
    operatorPayload.Set("id", JsonValue(operatorId));
    OpResult invocation = InvokeOperator(ctx, operatorPayload, false);
    if (!invocation.ok) {
        return invocation;
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("action", JsonValue(action));
    const bool standaloneNow = ctx.standalonePlay && ctx.standalonePlay->IsActive();
    result.Set("playState", JsonValue(standaloneNow ? "standalone" : PlayStateName(*ctx.playMode)));
    result.Set("executionMode", JsonValue(ctx.playExecutionMode == PlayExecutionMode::STANDALONE ? "standalone" : "inEditor"));
    if (ctx.standalonePlay) {
        result.Set("standaloneDiagnostic", JsonValue(ctx.standalonePlay->Diagnostic()));
    }
    result.Set("restorePending", JsonValue(ctx.playMode->HasPendingRestore()));
    return OkJson(std::move(result));
}

OpResult ReadViewportFrame(BusCall& call, bool semantic)
{
    auto& ctx = call.ctx;
    uint32_t requestedWidth = 0, requestedHeight = 0;
    for (const char* key : {"w", "h"}) {
        const auto* dimension = call.payload.Find(key);
        if (!dimension) {
            continue;
        }
        if (!dimension->IsInteger() || dimension->AsInt64() < 1 || dimension->AsInt64() > 4096) {
            return OpResult::Err("BAD_ARG", "w/h must be integers from 1 to 4096.");
        }
        (key[0] == 'w' ? requestedWidth : requestedHeight) = static_cast<uint32_t>(dimension->AsInt64());
    }
    std::string view = StringField(call.payload, "view");
    if (view.empty()) {
        view = "scene";
    }
    if (view != "scene" && view != "game") {
        return OpResult::Err("BAD_ARG", "view must be scene or game.");
    }
    const auto* requestedFrame = call.payload.Find("minFrame");
    if (requestedFrame && (!requestedFrame->IsInteger() || requestedFrame->AsInt64() < 0)) {
        return OpResult::Err("BAD_ARG", "minFrame must be a non-negative integer.");
    }
    const auto minFrame = requestedFrame ? static_cast<std::uint64_t>(requestedFrame->AsInt64()) : 0;
    const bool gameView = view == "game";
    const auto target = gameView ? call.state.gameViewportRT : call.state.sceneViewportRT;
    if (!target.IsValid()) {
        return OpResult::Err("NO_VIEWPORT", "The Render Target of the selected view has not been created.");
    }
    const auto index = gameView ? 1 : 0;
    ctx.aiViewportRenderUntilFrame = Time::frameCount + 8;
    if (semantic) {
        ctx.semanticCaptureUntilFrame[index] = ctx.aiViewportRenderUntilFrame;
    }
    const auto& source = ctx.viewportCaptureFrames[index];
    if (!CanReadCaptureFrame(ctx, source, target, minFrame) || (semantic && !source.hasSemantic)) {
        return OpResult::Err("CAPTURE_NOT_READY", "CAPTURE_NOT_READY: waiting for rendering to finish at or after the specified frame.");
    }
    const auto cameraId = StringField(call.payload, "cameraId");
    if (!cameraId.empty() && cameraId != source.cameraId) {
        return OpResult::Err("CAMERA_MISMATCH", "The specified camera is not used to render this view.");
    }

    auto outcome = DoViewportCapture(ctx, target, requestedWidth, requestedHeight);
    if (!outcome.ok) {
        return outcome;
    }
    // 撮影結果 (JSON) に、どのビュー・カメラの描画かの来歴を足して返す。
    JsonValue frame = ResultJson(outcome);
    frame.Set("view", JsonValue(view));
    if (!semantic && !source.cameraId.empty()) {
        frame.Set("cameraId", JsonValue(source.cameraId));
    }
    frame.Set("provenance", source.Describe<JsonValue>("ViewportOutput", "Output"));
    if (semantic) {
        AddSemanticViewportData(frame, source);
    }
    return OkJson(frame);
}
} // namespace

/// @brief viewport.camera の payload を Operator の引数へ写す。
/// @note 3 つの数でない position / lookAt と、文字列でない targetId は «指定なし» として読み飛ばす。
bool ReadViewportCameraArguments(const editor::EditorContext&, const EditorOperator&, const JsonValue& payload,
                                 OpArgs& args, OpResult&)
{
    CopyVec3(payload, "position", args, "position");
    CopyVec3(payload, "lookAt", args, "lookAt");
    CopyStringIfString(payload, "targetId", args, "targetId");
    return true;
}

/// @brief Scene View カメラの操作。実体は viewport.set_camera Operator。
constexpr OperatorBinding VIEWPORT_CAMERA_BINDINGS[] = {
    {"viewport.camera", "viewport.set_camera", {}, &RegisterGameViewportOperators, nullptr, nullptr, &ReadViewportCameraArguments},
};

void RegisterPlayHandlers(BusHandlerTable& table)
{
    table.AddQuery("viewport.capture", [](BusCall& call) { return ReadViewportFrame(call, false); });
    table.AddQuery("viewport.semantic", [](BusCall& call) { return ReadViewportFrame(call, true); });

    table.AddCommand("input.inject", [](BusCall& call) { return DoInputInject(call.ctx, call.payload, call.dryRun); });
    table.AddCommand("play.control", [](BusCall& call) { return DoPlayControl(call.ctx, call.payload, call.dryRun); });
    AddOperatorCommands(table, VIEWPORT_CAMERA_BINDINGS);
}

} // namespace fbzz::editor::ai::bus
