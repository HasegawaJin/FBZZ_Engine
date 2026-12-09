/// @file    GameInputConsumption.hpp
/// @brief   ゲーム入力取得時に押されていた操作だけを、個々に離されるまで消費する。
/// @author  Hasegawa Jin
/// @date    2026-10-23
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Input/Gamepad.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <cstdint>
#include <array>
#include <cstddef>

namespace fbzz::input::input_detail {

class GameInputConsumption final {
public:
    static constexpr std::size_t KEY_COUNT = 256; ///< キーの数。
    static constexpr std::size_t MOUSE_COUNT = 3; ///< マウスボタンの数。
    static constexpr std::size_t PAD_COUNT = 4; ///< ゲームパッドの最大接続数。
    static constexpr std::size_t PAD_BUTTON_COUNT = 16; ///< ゲームパッド 1 台あたりのボタン数。
    static constexpr std::size_t PAD_AXIS_COUNT = 6; ///< ゲームパッド 1 台あたりの軸の数。

    /// @brief ボタンの押下状態を決める入力。呼び出し側は指定初期化子で名前を付けて渡す。
    struct ButtonSources {
        bool physical = false;  ///< 物理入力が押されているか。
        bool injected = false;  ///< input.inject による注入で押されているか。
        bool gameOwned = false; ///< ゲームが入力を所有しているか。
        bool consumed = false;  ///< 消費済みで、離すまで無効にするか。
    };

    /// @brief ボタンの押下状態を決める。
    /// @param[in] sources 物理入力・注入・所有・消費の各状態。
    /// @return 注入があれば true。なければ、ゲームが所有し、消費されておらず、物理入力が押されているときだけ true。
    /// @note 明示的な input.inject の自動操作は OS フォーカスが無くても使える。ホストの物理入力は除外したままにする。
    [[nodiscard]] static bool ResolveButton(const ButtonSources& sources)
    { return sources.injected || (sources.gameOwned && !sources.consumed && sources.physical); }

    /// @brief 実行時のポインター入力を使えるか。
    /// @param[in] gameOwned ゲームが入力を所有しているか。
    /// @param[in] acquisitionConsumed 入力の取得操作が消費済みか。
    /// @note 呼び出し側のビューポート座標は物理座標。ホストが入力を所有している間はクライアント領域への注入でも有効化できない。
    [[nodiscard]] static bool RuntimePointerAvailable(bool gameOwned, bool acquisitionConsumed)
    { return gameOwned && !acquisitionConsumed; }

    /// @brief 消費の記録をすべて消し、進行中の操作を取り消す。
    void Clear()
    {
        const auto nextRevision = m_interactionRevision + 1;
        *this = {};
        m_interactionRevision = nextRevision;
    }
    /// @brief 進行中の操作を取り消す。消費の記録は残す。
    void CancelInteractions() { ++m_interactionRevision; }
    /// @brief 操作の世代番号を返す。
    [[nodiscard]] std::uint64_t InteractionRevision() const { return m_interactionRevision; }
    /// @brief フレームの先頭で移動入力の遮断を解く。
    void BeginFrame() { m_motionBlocked = false; }
    /// @brief このフレームの移動入力を遮断する。
    void BlockMotion() { m_motionBlocked = true; }
    /// @brief 移動入力を遮断しているか。
    [[nodiscard]] bool MotionBlocked() const { return m_motionBlocked; }
    /// @brief キーを消費済みにし、離すまでゲームへ渡さない。
    /// @param[in] key キーコード。範囲外は無視する。
    /// @param[in] held 押されているか。
    void BlockKey(std::size_t key, bool held) { if (key < KEY_COUNT) m_keys[key] = held; }
    /// @brief マウスボタンを消費済みにし、離すまでゲームへ渡さない。
    /// @param[in] button ボタン番号。範囲外は無視する。
    /// @param[in] held 押されているか。
    void BlockMouse(std::size_t button, bool held) { if (button < MOUSE_COUNT) m_mouse[button] = held; }
    /// @brief ゲームパッドのボタンを消費済みにし、離すまでゲームへ渡さない。
    /// @param[in] pad パッド番号。
    /// @param[in] button ボタン番号。
    /// @param[in] held 押されているか。
    void BlockPadButton(std::size_t pad, std::size_t button, bool held)
    { if (pad < PAD_COUNT && button < PAD_BUTTON_COUNT) m_padButtons[pad][button] = held; }
    /// @brief ゲームパッドの軸を消費済みにし、戻すまでゲームへ渡さない。
    /// @param[in] pad パッド番号。
    /// @param[in] axis 軸の番号。
    /// @param[in] held 倒されているか。
    void BlockPadAxis(std::size_t pad, std::size_t axis, bool held)
    { if (pad < PAD_COUNT && axis < PAD_AXIS_COUNT) m_padAxes[pad][axis] = held; }
    /// @brief キーが離されていれば消費済みの印を外す。
    /// @param[in] key キーコード。
    /// @param[in] held 押されているか。
    void ReleaseKey(std::size_t key, bool held) { if (key < KEY_COUNT && !held) m_keys[key] = false; }
    /// @brief マウスボタンが離されていれば消費済みの印を外す。
    /// @param[in] button ボタン番号。
    /// @param[in] held 押されているか。
    void ReleaseMouse(std::size_t button, bool held) { if (button < MOUSE_COUNT && !held) m_mouse[button] = false; }
    /// @brief ゲームパッドのボタンが離されていれば消費済みの印を外す。
    /// @param[in] pad パッド番号。
    /// @param[in] button ボタン番号。
    /// @param[in] held 押されているか。
    void ReleasePadButton(std::size_t pad, std::size_t button, bool held)
    { if (pad < PAD_COUNT && button < PAD_BUTTON_COUNT && !held) m_padButtons[pad][button] = false; }
    /// @brief ゲームパッドの軸が戻されていれば消費済みの印を外す。
    /// @param[in] pad パッド番号。
    /// @param[in] axis 軸の番号。
    /// @param[in] held 倒されているか。
    void ReleasePadAxis(std::size_t pad, std::size_t axis, bool held)
    { if (pad < PAD_COUNT && axis < PAD_AXIS_COUNT && !held) m_padAxes[pad][axis] = false; }
    /// @brief キーが消費済みか。範囲外は false。
    [[nodiscard]] bool KeyBlocked(std::size_t key) const { return key < KEY_COUNT && m_keys[key]; }
    /// @brief マウスボタンが消費済みか。範囲外は false。
    [[nodiscard]] bool MouseBlocked(std::size_t button) const { return button < MOUSE_COUNT && m_mouse[button]; }
    /// @brief ゲームパッドのボタンが消費済みか。範囲外は false。
    [[nodiscard]] bool PadButtonBlocked(std::size_t pad, std::size_t button) const
    { return pad < PAD_COUNT && button < PAD_BUTTON_COUNT && m_padButtons[pad][button]; }
    /// @brief ゲームパッドの軸が消費済みか。範囲外は false。
    [[nodiscard]] bool PadAxisBlocked(std::size_t pad, std::size_t axis) const
    { return pad < PAD_COUNT && axis < PAD_AXIS_COUNT && m_padAxes[pad][axis]; }

private:
    std::array<bool, KEY_COUNT> m_keys{};
    std::array<bool, MOUSE_COUNT> m_mouse{};
    std::array<std::array<bool, PAD_BUTTON_COUNT>, PAD_COUNT> m_padButtons{};
    std::array<std::array<bool, PAD_AXIS_COUNT>, PAD_COUNT> m_padAxes{};
    bool m_motionBlocked = false; ///< このフレームで移動入力を遮断しているか。
    std::uint64_t m_interactionRevision = 0; ///< 操作の世代番号。増えると進行中の操作が取り消される。
};

/// @note 入力を消費する状態は Engine 内部で共有する。Editor UI には生の Input API が引き続き使える。
FBZZ_ENGINE_API GameInputConsumption& GameInputConsumptionState();

/// @note ゲーム入力とホスト入力の選択は非公開とし、スクリプト、アクションマップ、実行時 UI で共有する。
struct GameInputAccess final {
    static bool KeyHeld(KeyCode key) { return Input::GameKeyHeld(key); }
    static bool MouseButton(int button) { return Input::GameMouseButton(button); }
    static math::Vector2 MouseDelta() { return Input::GameMouseDelta(); }
    static float MouseScrollDelta() { return Input::GameMouseScrollDelta(); }
    static std::string_view TextInput() { return Input::GameTextInput(); }
    static std::uint64_t InteractionRevision() { return GameInputConsumptionState().InteractionRevision(); }
    static bool InjectedKeyPending(KeyCode key)
    {
        return Input::InjectedKeyPending(key);
    }
    static bool PointerAvailable()
    {
        const auto& consumed = GameInputConsumptionState();
        return GameInputConsumption::RuntimePointerAvailable(core::Cursor::CanReadGameInput(), consumed.MotionBlocked());
    }
    static bool PointerPressed(bool viewportPressed)
    {
        const auto& consumed = GameInputConsumptionState();
        return GameInputConsumption::ResolveButton({
            .physical = viewportPressed,
            .injected = Input::InjectedMouseButtonHeld(0),
            .gameOwned = core::Cursor::CanReadGameInput(),
            .consumed = consumed.MouseBlocked(0) || consumed.MotionBlocked()});
    }
    static bool PadButtonHeld(GamepadButton button, int pad)
    {
        return core::Cursor::CanReadGameInput()
            && !GameInputConsumptionState().PadButtonBlocked(pad, static_cast<std::size_t>(button))
            && Gamepad::ButtonHeld(button, pad);
    }
    static float PadAxis(GamepadAxis axis, int pad)
    {
        return core::Cursor::CanReadGameInput()
            && !GameInputConsumptionState().PadAxisBlocked(pad, static_cast<std::size_t>(axis))
            ? Gamepad::Axis(axis, pad) : 0.0f;
    }
};

} // namespace fbzz::input::input_detail
