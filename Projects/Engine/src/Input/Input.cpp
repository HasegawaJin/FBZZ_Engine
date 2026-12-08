/// @file    Input.cpp
/// @brief   入力状態の更新と照会。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note /// Win32 メッセージで現在状態を更新し、Update で前フレーム状態を保存する。
/// @note KeyDown / GameMouseButtonDown は現在と前回の差分から判定する。
#include "Engine/Input/Input.hpp"
#include "Engine/Input/Gamepad.hpp"
#include <Engine/Core/Platform/Cursor.hpp>
#include "InputState.hpp"

#include <algorithm>
#include <cmath>
#include <type_traits>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <windowsx.h>

namespace fbzz::input {

namespace {
/// @brief 現在の入力状態。static API はここへ転送する。
input_detail::InputState& State()
{
    return input_detail::CurrentInputState();
}
} // namespace

/// @note KeyCode.hpp は <Windows.h> を引かないため、VK_* との一致は Win32 を見る
/// @note この翻訳単位で検証する。KeyCode に値を足したらここにも 1 行足す。
namespace {
consteval bool Matches(KeyCode key, int virtualKey)
{
    return static_cast<uint32_t>(key) == static_cast<uint32_t>(virtualKey);
}
} // namespace

static_assert(Matches(KeyCode::ESCAPE,      VK_ESCAPE));
static_assert(Matches(KeyCode::SPACE,       VK_SPACE));
static_assert(Matches(KeyCode::ENTER,       VK_RETURN));
static_assert(Matches(KeyCode::BACKSPACE,   VK_BACK));
static_assert(Matches(KeyCode::TAB,         VK_TAB));
static_assert(Matches(KeyCode::SHIFT,       VK_SHIFT));
static_assert(Matches(KeyCode::CTRL,        VK_CONTROL));
static_assert(Matches(KeyCode::ALT,         VK_MENU));
static_assert(Matches(KeyCode::LEFT,        VK_LEFT));
static_assert(Matches(KeyCode::RIGHT,       VK_RIGHT));
static_assert(Matches(KeyCode::UP,          VK_UP));
static_assert(Matches(KeyCode::DOWN,        VK_DOWN));
static_assert(Matches(KeyCode::F1,          VK_F1));
static_assert(Matches(KeyCode::F2,          VK_F2));
static_assert(Matches(KeyCode::F3,          VK_F3));
static_assert(Matches(KeyCode::F4,          VK_F4));
static_assert(Matches(KeyCode::F5,          VK_F5));
static_assert(Matches(KeyCode::F6,          VK_F6));
static_assert(Matches(KeyCode::F7,          VK_F7));
static_assert(Matches(KeyCode::F8,          VK_F8));
static_assert(Matches(KeyCode::F9,          VK_F9));
static_assert(Matches(KeyCode::F10,         VK_F10));
static_assert(Matches(KeyCode::F11,         VK_F11));
static_assert(Matches(KeyCode::F12,         VK_F12));
static_assert(Matches(KeyCode::MouseLeft,   VK_LBUTTON));
static_assert(Matches(KeyCode::MouseRight,  VK_RBUTTON));
static_assert(Matches(KeyCode::MouseMiddle, VK_MBUTTON));

/// @note Input.hpp が WndProc の引数を標準型で宣言できる前提。
static_assert(std::is_same_v<UINT, unsigned int>);
static_assert(std::is_same_v<WPARAM, std::uintptr_t>);

namespace input_detail {
namespace {
/// @note プロセス既定の入力状態。テストが ScopedInputState で差し替えない限りこれが現在になる。
InputState g_defaultState;
InputState* g_currentState = &g_defaultState;
} // namespace

InputState& CurrentInputState()
{
    return *g_currentState;
}

InputState* SetCurrentInputState(InputState* state)
{
    InputState* const previous = g_currentState;
    g_currentState = state ? state : &g_defaultState;
    return previous;
}

GameInputConsumption& GameInputConsumptionState()
{
    return CurrentInputState().consumption;
}
} // namespace input_detail

namespace {
/// @note 既存の InputAxis の既定デッドゾーンに合わせ、パッドの微小なドリフトでは軸を消費しない。
constexpr float ACQUISITION_AXIS_DEADZONE = 0.25f;
static_assert(static_cast<std::size_t>(GamepadButton::COUNT) == input_detail::GameInputConsumption::PAD_BUTTON_COUNT);
static_assert(static_cast<std::size_t>(GamepadAxis::COUNT) == input_detail::GameInputConsumption::PAD_AXIS_COUNT);
} // namespace

void Input::ConsumeGameInput()
{
    auto& consumed = input_detail::GameInputConsumptionState();
    consumed.CancelInteractions();
    for (std::size_t key = 0; key < State().current.size(); ++key) {
        consumed.BlockKey(key, State().current[key] || State().previous[key] || State().injectedKeys[key]);
    }
    for (std::size_t button = 0; button < State().mouseCurrent.size(); ++button) {
        consumed.BlockMouse(button, State().mouseCurrent[button] || State().mousePrevious[button] || State().injectedMouseButtons[button]);
    }
    for (int pad = 0; pad < Gamepad::MAX_PADS; ++pad) {
        for (std::size_t button = 0; button < input_detail::GameInputConsumption::PAD_BUTTON_COUNT; ++button) {
            consumed.BlockPadButton(pad, button, Gamepad::ButtonHeld(static_cast<GamepadButton>(button), pad));
        }
        for (std::size_t axis = 0; axis < input_detail::GameInputConsumption::PAD_AXIS_COUNT; ++axis) {
            consumed.BlockPadAxis(pad, axis, std::fabs(Gamepad::Axis(static_cast<GamepadAxis>(axis), pad)) > ACQUISITION_AXIS_DEADZONE);
        }
    }
    consumed.BlockMotion();
}

void Input::CancelGameInput()
{
    input_detail::GameInputConsumptionState().CancelInteractions();
    State().gameTextInput.clear();
}

std::string_view Input::GameTextInput()
{
    return core::Cursor::CanReadGameInput() && !input_detail::GameInputConsumptionState().MotionBlocked()
        ? std::string_view{State().gameTextInput} : std::string_view{};
}

bool Input::InjectedKeyPending(KeyCode key)
{
    const auto index = static_cast<std::size_t>(key);
    return index < KEY_COUNT && (State().injectedKeys[index] || State().previousInjectedKeys[index]);
}

bool Input::InjectedMouseButtonHeld(int button)
{
    return button >= 0 && button < 3 && State().injectedMouseButtons[button];
}

bool Input::PhysicalKeyHeld(KeyCode key)
{
    const auto index = static_cast<std::size_t>(key);
    return index < KEY_COUNT && State().current[index];
}
bool Input::PhysicalKeyDown(KeyCode key)
{
    const auto index = static_cast<std::size_t>(key);
    return index < KEY_COUNT && State().current[index] && !State().previousPhysicalKeys[index];
}
bool Input::PhysicalMouseButtonDown(int button)
{
    return button >= 0 && button < 3 && State().mouseCurrent[button] && !State().previousPhysicalMouseButtons[button];
}

void Input::Init()
{
    Reset();
}

void Input::Reset()
{
    input_detail::GameInputConsumptionState().Clear();
    State().previousPhysicalKeys.fill(false);
    State().previousPhysicalMouseButtons.fill(false);
    State().previousInjectedKeys.fill(false);
    State().previousInjectedMouseButtons.fill(false);
    State().injectedMouseDelta = {};
    State().injectedMousePosition = {};
    State().injectedMouseScroll = 0.0f;
    State().hasInjectedMouseDelta = false;
    State().hasInjectedMousePosition = false;
    State().current.fill(false);
    State().previous.fill(false);
    State().mouseCurrent.fill(false);
    State().mousePrevious.fill(false);
    State().mousePos     = {};
    State().prevMousePos = {};
    State().overrideMouseDelta = {};
    State().scrollDelta  = 0.0f;
    State().hasOverrideMouseDelta = false;
    State().injectedKeys.fill(false);
    State().injectedMouseButtons.fill(false);
    State().virtualAxes.clear();
    State().virtualButtons.clear();
    State().textInput.clear();
    State().gameTextInput.clear();

    // ゲームパッドの押下状態も一緒に落とす。Play モードの開始・終了で Input だけリセットすると、
    // パッドのボタンが押されたままの状態で持ち越され、Play 開始直後に意図しない入力が発火する。
    Gamepad::Reset();
}

void Input::ResetNativeState()
{
    State().previousPhysicalKeys.fill(false);
    State().previousPhysicalMouseButtons.fill(false);
    State().current.fill(false);
    State().mouseCurrent.fill(false);
    State().previous.fill(false);
    State().mousePrevious.fill(false);
    State().prevMousePos = State().mousePos;
    State().overrideMouseDelta = {};
    State().scrollDelta = State().injectedMouseScroll;
    State().hasOverrideMouseDelta = false;
    State().textInput.clear();
    State().gameTextInput.clear();
    input_detail::GameInputConsumptionState().Clear();
    Gamepad::Reset();
}

bool Input::GameKeyHeld(KeyCode key)
{
    const auto index = static_cast<std::size_t>(key);
    if (index >= KEY_COUNT) {
        return false;
    }
    return input_detail::GameInputConsumption::ResolveButton(State().current[index], State().injectedKeys[index],
        core::Cursor::CanReadGameInput(), input_detail::GameInputConsumptionState().KeyBlocked(index));
}
bool Input::GameKeyDown(KeyCode key)
{
    const auto index = static_cast<std::size_t>(key);
    if (index >= KEY_COUNT) {
        return false;
    }
    const bool previous = input_detail::GameInputConsumption::ResolveButton(State().previous[index], State().previousInjectedKeys[index],
        core::Cursor::CanReadGameInput(), input_detail::GameInputConsumptionState().KeyBlocked(index));
    return GameKeyHeld(key) && !previous;
}
bool Input::GameKeyUp(KeyCode key)
{
    const auto index = static_cast<std::size_t>(key);
    if (index >= KEY_COUNT) {
        return false;
    }
    const bool previous = input_detail::GameInputConsumption::ResolveButton(State().previous[index], State().previousInjectedKeys[index],
        core::Cursor::CanReadGameInput(), input_detail::GameInputConsumptionState().KeyBlocked(index));
    return !GameKeyHeld(key) && previous;
}
bool Input::GameMouseButton(int button)
{
    if (button < 0 || button >= 3) {
        return false;
    }
    return input_detail::GameInputConsumption::ResolveButton(State().mouseCurrent[button], State().injectedMouseButtons[button],
        core::Cursor::CanReadGameInput(), input_detail::GameInputConsumptionState().MouseBlocked(button));
}
bool Input::GameMouseButtonDown(int button)
{
    if (button < 0 || button >= 3) {
        return false;
    }
    const bool previous = input_detail::GameInputConsumption::ResolveButton(State().mousePrevious[button], State().previousInjectedMouseButtons[button],
        core::Cursor::CanReadGameInput(), input_detail::GameInputConsumptionState().MouseBlocked(button));
    return GameMouseButton(button) && !previous;
}
bool Input::GameMouseButtonUp(int button)
{
    if (button < 0 || button >= 3) {
        return false;
    }
    const bool previous = input_detail::GameInputConsumption::ResolveButton(State().mousePrevious[button], State().previousInjectedMouseButtons[button],
        core::Cursor::CanReadGameInput(), input_detail::GameInputConsumptionState().MouseBlocked(button));
    return !GameMouseButton(button) && previous;
}
math::Vector2 Input::GameMouseDelta()
{
    if (State().hasInjectedMouseDelta) {
        return State().injectedMouseDelta;
    }
    return core::Cursor::CanReadGameInput() && !input_detail::GameInputConsumptionState().MotionBlocked() ? MouseDelta() : math::Vector2{};
}
math::Vector2 Input::GameMousePosition()
{
    if (!core::Cursor::CanReadGameInput() && State().hasInjectedMousePosition) {
        return State().injectedMousePosition;
    }
    return core::Cursor::CanReadGameInput() ? MousePosition() : math::Vector2{};
}
float Input::GameMouseScrollDelta()
{
    return State().injectedMouseScroll + (core::Cursor::CanReadGameInput() && !input_detail::GameInputConsumptionState().MotionBlocked()
        ? State().scrollDelta - State().injectedMouseScroll : 0.0f);
}

void Input::Update()
{
    auto& consumed = input_detail::GameInputConsumptionState();
    consumed.BeginFrame();
    // ポーリング前の生の状態を確認し、操作を離したフレームも消費の対象に含める。
    for (std::size_t key = 0; key < State().current.size(); ++key) {
        consumed.ReleaseKey(key, State().current[key] || State().injectedKeys[key]);
    }
    for (std::size_t button = 0; button < State().mouseCurrent.size(); ++button) {
        consumed.ReleaseMouse(button, State().mouseCurrent[button] || State().injectedMouseButtons[button]);
    }
    for (int pad = 0; pad < Gamepad::MAX_PADS; ++pad) {
        for (std::size_t button = 0; button < input_detail::GameInputConsumption::PAD_BUTTON_COUNT; ++button) {
            consumed.ReleasePadButton(pad, button, Gamepad::ButtonHeld(static_cast<GamepadButton>(button), pad));
        }
        for (std::size_t axis = 0; axis < input_detail::GameInputConsumption::PAD_AXIS_COUNT; ++axis) {
            consumed.ReleasePadAxis(pad, axis, std::fabs(Gamepad::Axis(static_cast<GamepadAxis>(axis), pad)) > ACQUISITION_AXIS_DEADZONE);
        }
    }
    // ゲームパッドは Win32 メッセージポンプに乗らないため、ここで明示的にポーリングする。
    // 入力更新の呼び出し点は Editor/Standalone/Sandbox に散らばっており、それぞれへ追記
    // させると呼び忘れで「特定の実行経路でだけパッドが効かない」再現困難な不具合になる。
    Gamepad::Update();

    // 物理入力とAI注入を合成した値を前フレームへ保存し、注入でもDown/Upを正しく生成する。
    for (size_t index = 0; index < State().current.size(); ++index) {
        State().previousPhysicalKeys[index] = State().current[index];
        State().previousInjectedKeys[index] = State().injectedKeys[index];
        State().previous[index] = State().current[index] || State().injectedKeys[index];
    }
    for (size_t index = 0; index < State().mouseCurrent.size(); ++index) {
        State().previousPhysicalMouseButtons[index] = State().mouseCurrent[index];
        State().previousInjectedMouseButtons[index] = State().injectedMouseButtons[index];
        State().mousePrevious[index] = State().mouseCurrent[index] || State().injectedMouseButtons[index];
    }
    State().injectedMouseDelta = {};
    State().injectedMouseScroll = 0.0f;
    State().hasInjectedMouseDelta = false;
    State().prevMousePos  = State().mousePos;
    State().overrideMouseDelta = {};
    State().scrollDelta   = 0.0f;
    State().hasOverrideMouseDelta = false;
    State().textInput.clear();
    State().gameTextInput.clear();
}

bool Input::KeyDown(KeyCode key)
{
    const int k = static_cast<int>(key);
    return (State().current[k] || State().injectedKeys[k]) && !State().previous[k];
}

bool Input::KeyHeld(KeyCode key)
{
    const int k = static_cast<int>(key);
    return State().current[k] || State().injectedKeys[k];
}

bool Input::MouseButton(int button)
{
    return State().mouseCurrent[button] || State().injectedMouseButtons[button];
}

math::Vector2 Input::MousePosition()
{
    return State().mousePos;
}
math::Vector2 Input::MouseDelta()
{
    if (State().hasOverrideMouseDelta) {
        return State().overrideMouseDelta;
    }
    return { State().mousePos.x - State().prevMousePos.x, State().mousePos.y - State().prevMousePos.y };
}

void Input::OverrideMouseDelta(const math::Vector2& delta)
{
    State().overrideMouseDelta = delta;
    State().hasOverrideMouseDelta = true;
}

void Input::HandleKeyMessage(unsigned int msg, std::uintptr_t wParam)
{
    if (wParam >= static_cast<std::uintptr_t>(KEY_COUNT)) {
        return;
    }
    State().current[wParam] = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
}

void Input::HandleMouseMove(int x, int y)
{
    State().mousePos = { static_cast<float>(x), static_cast<float>(y) };
}

float Input::MouseScrollDelta()
{
    return State().scrollDelta;
}

void Input::HandleMouseScroll(float delta)
{
    State().scrollDelta += delta;
}

void Input::HandleTextInput(wchar_t character)
{
    HandleTextInput(character, 0);
}

void Input::HandleTextInput(wchar_t character, std::uint32_t physicalKey)
{
    const bool gameText = core::Cursor::CanReadGameInput()
        && !input_detail::GameInputConsumptionState().MotionBlocked()
        && !input_detail::GameInputConsumptionState().KeyBlocked(physicalKey);
    if (character < 0x20 && character != L'\n' && character != L'\r' && character != L'\b') {
        return;
    }
    if (character == L'\b') {
        State().textInput.push_back('\b');
        if (gameText) {
            State().gameTextInput.push_back('\b');
        }
        return;
    }

    char buffer[4] = {};
    const int count = WideCharToMultiByte(CP_UTF8, 0, &character, 1, buffer,
                                           static_cast<int>(sizeof(buffer)), nullptr, nullptr);
    if (count > 0) {
        State().textInput.append(buffer, static_cast<size_t>(count));
        if (gameText) {
            State().gameTextInput.append(buffer, static_cast<size_t>(count));
        }
    }
}

std::string_view Input::TextInput()
{
    return State().textInput;
}

void Input::HandleMouseButton(unsigned int msg)
{
    switch (msg)
    {
    case WM_LBUTTONDOWN:
        State().mouseCurrent[0] = true;
        State().current[VK_LBUTTON] = true;
        break;
    case WM_LBUTTONUP:
        State().mouseCurrent[0] = false;
        State().current[VK_LBUTTON] = false;
        break;
    case WM_RBUTTONDOWN:
        State().mouseCurrent[1] = true;
        State().current[VK_RBUTTON] = true;
        break;
    case WM_RBUTTONUP:
        State().mouseCurrent[1] = false;
        State().current[VK_RBUTTON] = false;
        break;
    case WM_MBUTTONDOWN:
        State().mouseCurrent[2] = true;
        State().current[VK_MBUTTON] = true;
        break;
    case WM_MBUTTONUP:
        State().mouseCurrent[2] = false;
        State().current[VK_MBUTTON] = false;
        break;
    }
}

bool Input::InjectKey(uint32_t virtualKey, bool pressed)
{
    if (virtualKey >= static_cast<uint32_t>(KEY_COUNT)) {
        return false;
    }
    State().injectedKeys[virtualKey] = pressed;
    return true;
}

bool Input::InjectMouseButton(int button, bool pressed)
{
    if (button < 0 || button >= static_cast<int>(State().mouseCurrent.size())) {
        return false;
    }
    const size_t index = static_cast<size_t>(button);
    State().injectedMouseButtons[index] = pressed;
    const uint32_t virtualKey = button == 0 ? VK_LBUTTON : (button == 1 ? VK_RBUTTON : VK_MBUTTON);
    return InjectKey(virtualKey, pressed);
}

void Input::InjectMousePosition(const math::Vector2& position)
{
    State().injectedMousePosition = position;
    State().hasInjectedMousePosition = true;
    State().mousePos = position;
}

void Input::InjectMouseDelta(const math::Vector2& delta)
{
    State().injectedMouseDelta = delta;
    State().hasInjectedMouseDelta = true;
    OverrideMouseDelta(delta);
}

void Input::InjectMouseScroll(float delta)
{
    State().injectedMouseScroll += delta;
    State().scrollDelta += delta;
}

bool Input::SetVirtualAxis(std::string_view name, float value)
{
    if (name.empty() || name.size() > 64 || !std::isfinite(value)) {
        return false;
    }
    State().virtualAxes[std::string(name)] = std::clamp(value, -1.0f, 1.0f);
    return true;
}

float Input::GetVirtualAxis(std::string_view name)
{
    const auto iterator = State().virtualAxes.find(std::string(name));
    return iterator != State().virtualAxes.end() ? iterator->second : 0.0f;
}

bool Input::SetVirtualButton(std::string_view name, bool pressed)
{
    if (name.empty() || name.size() > 64) {
        return false;
    }
    State().virtualButtons[std::string(name)] = pressed;
    return true;
}

bool Input::GetVirtualButton(std::string_view name)
{
    const auto iterator = State().virtualButtons.find(std::string(name));
    return iterator != State().virtualButtons.end() && iterator->second;
}

void Input::ClearInjected()
{
    State().injectedMouseDelta = {};
    State().injectedMousePosition = {};
    State().injectedMouseScroll = 0.0f;
    State().hasInjectedMouseDelta = false;
    State().hasInjectedMousePosition = false;
    State().injectedKeys.fill(false);
    State().injectedMouseButtons.fill(false);
    State().virtualAxes.clear();
    State().virtualButtons.clear();
    State().overrideMouseDelta = {};
    State().scrollDelta = 0.0f;
    State().hasOverrideMouseDelta = false;
    State().textInput.clear();
    State().gameTextInput.clear();
}

} // namespace fbzz::input
