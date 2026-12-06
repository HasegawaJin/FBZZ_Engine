/// @file    ManagedRenderService.cpp
/// @brief   利用可能な Play RenderSettings だけへ接続する型付き kernel。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "../ManagedServicesBridge.hpp"
#include "ManagedRenderService.hpp"
#include <Engine/Core/Platform/Application.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptDisplayProxy.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptGraphicsProxy.hpp>
#include <Engine/Scene/Scripting/ScriptRuntime.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Core/Platform/Window.hpp>
#include <charconv>
#include <cmath>
#include <optional>
#include <utility>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
namespace fbzz::scene::managed_detail {
namespace {
constexpr uint32_t SET_CUSTOM_POST_PROCESS_PARAMETER = 35;
constexpr uint32_t CLEAR_CUSTOM_POST_PROCESS_PARAMETER = 36;

/// @brief Play 中のシーンへ、描画時に適用する一つのスロット値を渡す。
/// @param[in,out] scene 呼び出し元スクリプトが属するシーン。
/// @param[in] request 書き込みの種類と読み書きフラグを格納した要求。
/// @param[in] parameterIndex シェーダーに渡すパラメーター配列の添字。
/// @param[in] values 設定時は有限値 1 個、解除時は空。
/// @param[in] text 大文字・小文字を区別する効果名 1 個。
/// @param[out] result 成功時は空の応答。失敗時は未変更。
ManagedBridgeStatus RunCustomPostProcessParameter(Scene& scene, const ManagedBridgeRequest& request,
    int64_t parameterIndex, std::span<const float> values, std::span<const std::string> text,
    ManagedServiceResult& result)
{
    const bool setting = request.index == SET_CUSTOM_POST_PROCESS_PARAMETER;
    const size_t expectedValueCount = setting ? 1 : 0;
    if (request.flags != 0 || text.size() != 1 || values.size() != expectedValueCount) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!std::in_range<size_t>(parameterIndex)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }

    const auto value = setting ? std::optional{values.front()} : std::nullopt;
    if (!scene.RenderState().SetRuntimeCustomPostProcessParameter(text.front(), static_cast<size_t>(parameterIndex), value)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = {};
    return ManagedBridgeStatus::OK;
}
}

ManagedBridgeStatus RunManagedRenderService(Scene& scene, Script& proxy, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result)
{
    if (request.index == SET_CUSTOM_POST_PROCESS_PARAMETER || request.index == CLEAR_CUSTOM_POST_PROCESS_PARAMETER) {
        return RunCustomPostProcessParameter(scene, request, integer, values, text, result);
    }

    const bool read = request.flags == 1;
    const bool expectedRead = request.index == 0 || (request.index & 1U) || request.index == 8;
    const bool integerWrite = !read && (request.index == 14 || request.index == 16);
    if (request.flags > 1 || request.index > 34 || read != expectedRead || !text.empty()
        || values.size() != (read || integerWrite ? 0U : 1U) || (!integerWrite && integer)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* settings = core::Application::Get().GetActiveRenderSettings();
    if (request.index == 0) { result = {}; result.integer = settings && Script::IsInPlayMode(); return ManagedBridgeStatus::OK; }
    if (!settings || !Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (!read && !integerWrite && !std::isfinite(values[0])) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!read && request.index >= 12 && request.index != 14 && request.index != 16 && values[0] != 0 && values[0] != 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!read && request.index == 10 && std::trunc(values[0]) != values[0]) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ManagedServiceResult output;
    switch (request.index) {
    case 1: output.values = {ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetBrightness()}; break;
    case 2: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetBrightness(values[0]); break;
    case 3: output.values = {ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetBloomScale()}; break;
    case 4: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetBloomScale(values[0]); break;
    case 5: output.values = {ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetRenderScale()}; break;
    case 6: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetRenderScale(values[0]); break;
    case 7: case 8: {
        const auto runtime = ScriptRuntime::GetCurrent();
        if (!runtime.viewportWidth || !runtime.viewportHeight) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        uint32_t width = 0, height = 0;
        renderer::ResolveRenderResolution(runtime.viewportWidth, runtime.viewportHeight, settings->renderScale, width, height);
        output.integer = request.index == 7 ? width : height; break;
    }
    case 9: output.integer = static_cast<int>(ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetQualityPreset()); break;
    case 10:
        if (values[0] < 0 || values[0] > 3) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetQualityPreset(static_cast<renderer::QualityPreset>(static_cast<int>(values[0]))); break;
    case 11: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetShadowsEnabled(); break;
    case 12: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetShadowsEnabled(values[0] != 0); break;
    case 13: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetShadowResolution(); break;
    case 14:
        if (integer < 1 || integer > UINT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetShadowResolution(static_cast<uint32_t>(integer)); break;
    case 15: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetShadowCascades(); break;
    case 16:
        if (integer < INT32_MIN || integer > INT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetShadowCascades(static_cast<int>(integer)); break;
    case 17: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetSSR(); break;
    case 18: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetSSR(values[0] != 0); break;
    case 19: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetGTAO(); break;
    case 20: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetGTAO(values[0] != 0); break;
    case 21: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetSSAO(); break;
    case 22: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetSSAO(values[0] != 0); break;
    case 23: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetTAA(); break;
    case 24: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetTAA(values[0] != 0); break;
    case 25: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetFXAA(); break;
    case 26: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetFXAA(values[0] != 0); break;
    case 27: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetBloom(); break;
    case 28: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetBloom(values[0] != 0); break;
    case 29: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetMotionBlur(); break;
    case 30: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetMotionBlur(values[0] != 0); break;
    case 31: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetVolumetricLight(); break;
    case 32: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetVolumetricLight(values[0] != 0); break;
    case 33: output.integer = ScriptProxyFor<ScriptGraphicsProxy>(proxy).GetContactShadow(); break;
    case 34: ScriptProxyFor<ScriptGraphicsProxy>(proxy).SetContactShadow(values[0] != 0); break;
    }
    result = std::move(output); return ManagedBridgeStatus::OK;
}
ManagedBridgeStatus RunManagedDisplayService(Scene& scene, Script& proxy, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result)
{
    const bool read = request.flags == 1;
    if (request.flags > 1 || request.index > 8 || read != (request.index <= 5) || !values.empty()
        || text.size() != (request.index == 7 ? 1U : 0U)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto& app = core::Application::Get(); const auto runtime = ScriptRuntime::GetCurrent();
    ManagedServiceResult output;
    if (request.index == 0) {
        output.integer = !app.IsEditorHosted() && runtime.requestDisplay && app.GetWindowWidth() && app.GetWindowHeight();
    }
    else if (request.index == 1) output.integer = app.GetWindowWidth();
    else if (request.index == 2) output.integer = app.GetWindowHeight();
    else if (request.index == 3) {
        if (!app.GetWindowWidth()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        const auto size = ScriptProxyFor<ScriptDisplayProxy>(proxy).GetMonitorSize(); output.integer = size.width; output.text = {std::to_string(size.height)};
    } else if (request.index == 4) {
        if (!app.GetWindowWidth()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        output.integer = app.GetWindow().GetWindowMode() == core::WindowMode::BorderlessFullscreen;
    } else if (request.index == 5) {
        if (!runtime.renderer) return ManagedBridgeStatus::NOT_FOUND; output.integer = runtime.renderer->GetVSync();
    } else {
        if (!Script::IsInPlayMode()) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        uint32_t first = 0, second = 0;
        if (request.index == 7) {
            const auto parsed = std::from_chars(text[0].data(), text[0].data() + text[0].size(), second);
            if (integer <= 0 || integer > INT32_MAX || parsed.ec != std::errc{} || parsed.ptr != text[0].data() + text[0].size() || !second || second > INT32_MAX) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            first = static_cast<uint32_t>(integer);
        } else { if (integer < 0 || integer > 1) return ManagedBridgeStatus::INVALID_ARGUMENT; first = static_cast<uint32_t>(integer); }
        output.integer = ScriptRuntime::RequestDisplay(scene.GetRenderSceneGeneration(), request.index - 6, first, second);
    }
    result = std::move(output); return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
