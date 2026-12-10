/// @file    ManagedRenderService.cpp
/// @brief   利用可能な Play RenderSettings だけへ接続する型付き kernel。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include "ManagedRenderService.hpp"
#include "../ManagedServiceSelectors.hpp"
#include <Engine/Application.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptDisplayProxy.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptGraphicsProxy.hpp>
#include <Engine/Scene/Scripting/ScriptRuntime.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Core/Platform/Window.hpp>
#include <charconv>
#include <cmath>
#include <optional>
#include <utility>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
namespace fbzz::scene::managed_detail {
namespace {

/// @brief Play 中のシーンへ、描画時に適用する一つのスロット値を渡す。
/// @param[in,out] scene 呼び出し元スクリプトが属するシーン。
/// @param[in] request 書き込みの種類と読み書きフラグを格納した要求。
/// @param[in] parameterIndex シェーダーに渡すパラメーター配列の添字。
/// @param[in] values 設定時は有限値 1 個、解除時は空。
/// @param[in] text 大文字・小文字を区別する効果名 1 個。
/// @param[out] result 成功時は空の応答。失敗時は未変更。
/// @note Play 中だけ実行できる条件は、契約 (ManagedServiceSelectors.inl) の属性表が呼び出し側で検査する。
ManagedBridgeStatus RunCustomPostProcessParameter(Scene& scene, const ManagedBridgeRequest& request,
    int64_t parameterIndex, std::span<const float> values, std::span<const std::string> text,
    ManagedServiceResult& result)
{
    const bool setting = request.index == SelectorNumber(RenderSelector::SET_CUSTOM_POST_PROCESS_PARAMETER);
    const size_t expectedValueCount = setting ? 1 : 0;
    if (request.flags != 0 || text.size() != 1 || values.size() != expectedValueCount) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!std::in_range<size_t>(parameterIndex)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }

    const auto value = setting ? std::optional{values.front()} : std::nullopt;
    if (!scene.RenderState().SetRuntimeCustomPostProcessParameter(text.front(), static_cast<size_t>(parameterIndex), value)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = {};
    return ManagedBridgeStatus::OK;
}

/// @brief 真偽値の設定 1 件分の、読み取りと書き込みの selector および ScriptGraphicsProxy の操作。
struct BooleanSetting {
    RenderSelector getSelector;                          ///< 読み取りの selector。
    RenderSelector setSelector;                          ///< 書き込みの selector。
    bool (ScriptGraphicsProxy::*getter)() const;         ///< 現在値を返す proxy の関数。
    void (ScriptGraphicsProxy::*setter)(bool) const;     ///< 値を設定する proxy の関数。
};

/// @brief 値を 0 か 1 の真偽値として受け取る設定の一覧。
constexpr BooleanSetting BOOLEAN_SETTINGS[] = {
    {RenderSelector::GET_SHADOWS_ENABLED, RenderSelector::SET_SHADOWS_ENABLED, &ScriptGraphicsProxy::GetShadowsEnabled, &ScriptGraphicsProxy::SetShadowsEnabled},
    {RenderSelector::GET_SSR, RenderSelector::SET_SSR, &ScriptGraphicsProxy::GetSSR, &ScriptGraphicsProxy::SetSSR},
    {RenderSelector::GET_GTAO, RenderSelector::SET_GTAO, &ScriptGraphicsProxy::GetGTAO, &ScriptGraphicsProxy::SetGTAO},
    {RenderSelector::GET_SSAO, RenderSelector::SET_SSAO, &ScriptGraphicsProxy::GetSSAO, &ScriptGraphicsProxy::SetSSAO},
    {RenderSelector::GET_TAA, RenderSelector::SET_TAA, &ScriptGraphicsProxy::GetTAA, &ScriptGraphicsProxy::SetTAA},
    {RenderSelector::GET_FXAA, RenderSelector::SET_FXAA, &ScriptGraphicsProxy::GetFXAA, &ScriptGraphicsProxy::SetFXAA},
    {RenderSelector::GET_BLOOM, RenderSelector::SET_BLOOM, &ScriptGraphicsProxy::GetBloom, &ScriptGraphicsProxy::SetBloom},
    {RenderSelector::GET_MOTION_BLUR, RenderSelector::SET_MOTION_BLUR, &ScriptGraphicsProxy::GetMotionBlur, &ScriptGraphicsProxy::SetMotionBlur},
    {RenderSelector::GET_VOLUMETRIC_LIGHT, RenderSelector::SET_VOLUMETRIC_LIGHT, &ScriptGraphicsProxy::GetVolumetricLight, &ScriptGraphicsProxy::SetVolumetricLight},
    {RenderSelector::GET_CONTACT_SHADOW, RenderSelector::SET_CONTACT_SHADOW, &ScriptGraphicsProxy::GetContactShadow, &ScriptGraphicsProxy::SetContactShadow},
};

/// @brief selector に対応する真偽値の設定を探す。
/// @param[in] selector 読み取りまたは書き込みの selector。
/// @param[out] isSetter 書き込みの selector なら true。
/// @return 見つかった設定。真偽値の設定でなければ nullptr。
const BooleanSetting* FindBooleanSetting(RenderSelector selector, bool& isSetter)
{
    for (const BooleanSetting& setting : BOOLEAN_SETTINGS) {
        if (selector == setting.getSelector || selector == setting.setSelector) {
            isSetter = selector == setting.setSelector;
            return &setting;
        }
    }
    return nullptr;
}

/// @brief 画質・明るさ・ブルーム・レンダースケール・描画解像度の読み書き。担当外の selector は nullopt。
/// @param[in] call 呼び出しの入力。
/// @param[in] graphics 対象に束縛済みのグラフィックス設定 Proxy。
/// @param[in] settings 有効な描画設定。
/// @param[out] output 読み取りの結果。
/// @return 処理したときの結果。担当外なら nullopt。
std::optional<ManagedBridgeStatus> AccessRenderQuality(const ManagedServiceCall& call, ScriptGraphicsProxy& graphics,
    const renderer::RenderSettings& settings, ManagedServiceResult& output)
{
    const auto selector = static_cast<RenderSelector>(call.request.index);
    const auto& values = call.values;
    switch (selector) {
    case RenderSelector::GET_BRIGHTNESS:
        output.values = {graphics.GetBrightness()};
        return ManagedBridgeStatus::OK;
    case RenderSelector::SET_BRIGHTNESS:
        graphics.SetBrightness(values[0]);
        return ManagedBridgeStatus::OK;
    case RenderSelector::GET_BLOOM_SCALE:
        output.values = {graphics.GetBloomScale()};
        return ManagedBridgeStatus::OK;
    case RenderSelector::SET_BLOOM_SCALE:
        graphics.SetBloomScale(values[0]);
        return ManagedBridgeStatus::OK;
    case RenderSelector::GET_RENDER_SCALE:
        output.values = {graphics.GetRenderScale()};
        return ManagedBridgeStatus::OK;
    case RenderSelector::SET_RENDER_SCALE:
        graphics.SetRenderScale(values[0]);
        return ManagedBridgeStatus::OK;
    // 描画解像度。
    case RenderSelector::GET_RENDER_WIDTH:
    case RenderSelector::GET_RENDER_HEIGHT: {
        const auto runtime = ScriptRuntime::GetCurrent();
        if (!runtime.viewportWidth || !runtime.viewportHeight) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        uint32_t width = 0;
        uint32_t height = 0;
        renderer::ResolveRenderResolution(runtime.viewportWidth, runtime.viewportHeight, settings.display.renderScale, width, height);
        output.integer = selector == RenderSelector::GET_RENDER_WIDTH ? width : height;
        return ManagedBridgeStatus::OK;
    }
    // 画質のプリセット。
    case RenderSelector::GET_QUALITY:
        output.integer = static_cast<int>(graphics.GetQualityPreset());
        return ManagedBridgeStatus::OK;
    case RenderSelector::SET_QUALITY:
        if (values[0] < 0 || values[0] > 3) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        graphics.SetQualityPreset(static_cast<renderer::QualityPreset>(static_cast<int>(values[0])));
        return ManagedBridgeStatus::OK;
    default:
        return std::nullopt;
    }
}

/// @brief 影の解像度・カスケード数の読み書き。担当外の selector は nullopt。
std::optional<ManagedBridgeStatus> AccessRenderShadow(const ManagedServiceCall& call, ScriptGraphicsProxy& graphics, ManagedServiceResult& output)
{
    const int64_t integer = call.integer;
    switch (static_cast<RenderSelector>(call.request.index)) {
    case RenderSelector::GET_SHADOW_RESOLUTION:
        output.integer = graphics.GetShadowResolution();
        return ManagedBridgeStatus::OK;
    case RenderSelector::SET_SHADOW_RESOLUTION:
        if (integer < 1 || integer > UINT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        graphics.SetShadowResolution(static_cast<uint32_t>(integer));
        return ManagedBridgeStatus::OK;
    case RenderSelector::GET_SHADOW_CASCADES:
        output.integer = graphics.GetShadowCascades();
        return ManagedBridgeStatus::OK;
    case RenderSelector::SET_SHADOW_CASCADES:
        if (integer < INT32_MIN || integer > INT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        graphics.SetShadowCascades(static_cast<int>(integer));
        return ManagedBridgeStatus::OK;
    default:
        return std::nullopt;
    }
}

/// @brief 文字列なし・数値引数の個数・整数引数の有無が selector の形と合うか返す。
/// @param[in] call 呼び出しの入力。
/// @param[in] selector 要求の selector。
/// @return 形が合えば true。
bool RenderShapeValid(const ManagedServiceCall& call, RenderSelector selector)
{
    const bool read = call.request.flags == 1;
    // 影の解像度とカスケード数だけは、float に載せず integer で厳密な整数を受け取る。
    const bool integerWrite = !read && (selector == RenderSelector::SET_SHADOW_RESOLUTION || selector == RenderSelector::SET_SHADOW_CASCADES);
    return call.text.empty() && call.values.size() == (read || integerWrite ? 0U : 1U) && (integerWrite || !call.integer);
}

/// @brief 数値引数が 1 個ある書き込みの値 (有限・真偽値の 0 か 1・画質の整数) を検査する。
/// @param[in] call 呼び出しの入力。数値引数の個数は検査済みであること。
/// @param[in] selector 要求の selector。
/// @param[in] booleanSetter 真偽値設定の書き込みなら true。
/// @return 値が正しければ true。数値引数が無い要求は常に true。
bool RenderValueValid(const ManagedServiceCall& call, RenderSelector selector, bool booleanSetter)
{
    if (call.values.size() != 1) {
        return true;
    }
    const float value = call.values[0];
    if (!std::isfinite(value) || (booleanSetter && value != 0 && value != 1)) {
        return false;
    }
    return selector != RenderSelector::SET_QUALITY || std::trunc(value) == value;
}
/// @brief Display の TRY_SET_FULLSCREEN・TRY_SET_RESOLUTION・TRY_SET_VSYNC。引数を検査し、実行条件 (Play 中だけ) を満たせば要求を積む。
/// @param[in] call 呼び出しの入力。
/// @param[in] info 契約の属性表の項目。
/// @param[out] output 要求を受け付けたかを integer に入れる。
/// @return 引数・実行条件に合わなければ INVALID_ARGUMENT / INVALID_SCOPE、通れば OK。
ManagedBridgeStatus RequestDisplayChange(const ManagedServiceCall& call, const ManagedSelectorInfo& info, ManagedServiceResult& output)
{
    if (!IsManagedSelectorScopeAllowed(info.scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const int64_t integer = call.integer;
    uint32_t first = 0;
    uint32_t second = 0;
    if (static_cast<DisplaySelector>(call.request.index) == DisplaySelector::TRY_SET_RESOLUTION) {
        const std::string& height = call.text[0];
        const auto parsed = std::from_chars(height.data(), height.data() + height.size(), second);
        const bool validHeight = parsed.ec == std::errc{} && parsed.ptr == height.data() + height.size() && second && second <= INT32_MAX;
        if (integer <= 0 || integer > INT32_MAX || !validHeight) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (integer < 0 || integer > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    first = static_cast<uint32_t>(integer);
    // ScriptRuntime::RequestDisplay の operation は、TRY_SET_FULLSCREEN からの相対番号 (0 が全画面、1 が解像度、2 が垂直同期)。
    const uint32_t operation = call.request.index - SelectorNumber(DisplaySelector::TRY_SET_FULLSCREEN);
    output.integer = ScriptRuntime::RequestDisplay(call.scene.GetRenderSceneGeneration(), operation, first, second);
    return ManagedBridgeStatus::OK;
}

}

/// 各 selector は契約 (ManagedServiceSelectors.inl) の RenderSelector の名前で扱う。
/// 読み取りか・Play 中だけかの判定は属性表から先頭で 1 回行い、各 selector は引数の検証と実行だけを行う。
ManagedBridgeStatus RunManagedRenderService(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = call.request;
    const bool read = request.flags == 1;
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (request.flags > 1 || !info || read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, false)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const auto selector = static_cast<RenderSelector>(request.index);
    if (selector == RenderSelector::SET_CUSTOM_POST_PROCESS_PARAMETER
        || selector == RenderSelector::CLEAR_CUSTOM_POST_PROCESS_PARAMETER) {
        return RunCustomPostProcessParameter(call.scene, request, call.integer, call.values, call.text, result);
    }
    bool booleanSetter = false;
    const BooleanSetting* booleanSetting = FindBooleanSetting(selector, booleanSetter);
    if (!RenderShapeValid(call, selector)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* settings = core::Application::Get().GetActiveRenderSettings();
    if (selector == RenderSelector::GET_IS_AVAILABLE) {
        result = {};
        result.integer = settings && Script::IsInPlayMode();
        return ManagedBridgeStatus::OK;
    }
    // 書き込みの Play 中だけは属性表で検査済み。読み取りは属性表では ANY だが、Play 用の設定の写しだけを読むので Play 外を拒否する。
    if (!settings || (read && !Script::IsInPlayMode())) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (!RenderValueValid(call, selector, booleanSetter)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // グラフィックス設定の Proxy を取り、selector ごとに値を読み書きする。
    auto graphics = ScriptProxyFor<ScriptGraphicsProxy>(call.view);
    ManagedServiceResult output;
    // 真偽値の設定は表から引いて、読み取りと書き込みを同じ経路で扱う。
    if (booleanSetting) {
        if (booleanSetter) {
            (graphics.*booleanSetting->setter)(call.values[0] != 0);
        } else {
            output.integer = (graphics.*booleanSetting->getter)();
        }
        result = std::move(output);
        return ManagedBridgeStatus::OK;
    }
    auto status = AccessRenderQuality(call, graphics, *settings, output);
    if (!status) {
        status = AccessRenderShadow(call, graphics, output);
    }
    if (!status) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (*status == ManagedBridgeStatus::OK) {
        result = std::move(output);
    }
    return *status;
}
/// Display (ウィンドウ・モニター・垂直同期) の読み取りと変更要求。Render と同じく契約の属性表で selector を検査する。
ManagedBridgeStatus RunManagedDisplayService(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = call.request;
    const bool read = request.flags == 1;
    // 宣言された selector だけを受け付ける。GET_RESOLUTIONS は専用の転送 (ManagedScriptNativeDispatch) が扱い、この経路には来ない。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<DisplaySelector>(request.index);
    if (request.flags > 1 || !info || selector == DisplaySelector::GET_RESOLUTIONS
        || read != (info->access == ManagedSelectorAccess::READ) || !call.values.empty()
        || call.text.size() != (selector == DisplaySelector::TRY_SET_RESOLUTION ? 1U : 0U)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto& app = core::Application::Get();
    const auto runtime = ScriptRuntime::GetCurrent();
    ManagedServiceResult output;
    switch (selector) {
    case DisplaySelector::GET_CAN_CHANGE_WINDOW:
        output.integer = !app.IsEditorHosted() && runtime.requestDisplay && app.GetWindowWidth() && app.GetWindowHeight();
        break;
    case DisplaySelector::GET_CLIENT_WIDTH:
        output.integer = app.GetWindowWidth();
        break;
    case DisplaySelector::GET_CLIENT_HEIGHT:
        output.integer = app.GetWindowHeight();
        break;
    case DisplaySelector::GET_MONITOR_SIZE: {
        if (!app.GetWindowWidth()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        const auto size = ScriptProxyFor<ScriptDisplayProxy>(call.view).GetMonitorSize();
        output.integer = size.width;
        output.text = {std::to_string(size.height)};
        break;
    }
    case DisplaySelector::GET_IS_FULLSCREEN:
        if (!app.GetWindowWidth()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        output.integer = app.GetWindow().GetWindowMode() == core::WindowMode::BorderlessFullscreen;
        break;
    case DisplaySelector::GET_VSYNC:
        if (!runtime.renderer) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        output.integer = runtime.renderer->GetVSync();
        break;
    default: {
        // TRY_SET_FULLSCREEN・TRY_SET_RESOLUTION・TRY_SET_VSYNC は、表の実行条件 (Play 中だけ) を満たす場合に要求を積む。
        const ManagedBridgeStatus status = RequestDisplayChange(call, *info, output);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
        break;
    }
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
