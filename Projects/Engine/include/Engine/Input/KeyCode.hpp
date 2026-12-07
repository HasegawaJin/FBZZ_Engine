/// @file    KeyCode.hpp
/// @brief   Win32 仮想キーコードに対応するキー定義。
/// @author  Hasegawa Jin
/// @date    2026-05-21
///
/// ゲーム側が OS の定数を直接見ないための薄い列挙。
/// 値は Win32 メッセージからそのまま変換できるように保つ。
#pragma once
#include <Core/Util/EnumTable.hpp>
#include <cstdint>

namespace fbzz::input {

/// 値は winuser.h の `VK_*` と一致する。`<Windows.h>` をこのヘッダーへ持ち込むと
/// 200 近い翻訳単位へ 35 万行が伝播するため、マクロではなく数値で持つ。
/// 一致は Input.cpp の static_assert が検証する。
enum class KeyCode : uint32_t {
    A = 'A', B = 'B', C = 'C', D = 'D', E = 'E', F = 'F', G = 'G',
    H = 'H', I = 'I', J = 'J', K = 'K', L = 'L', M = 'M', N = 'N',
    O = 'O', P = 'P', Q = 'Q', R = 'R', S = 'S', T = 'T', U = 'U',
    V = 'V', W = 'W', X = 'X', Y = 'Y', Z = 'Z',

    KEY_0 = '0', KEY_1 = '1', KEY_2 = '2', KEY_3 = '3', KEY_4 = '4',
    KEY_5 = '5', KEY_6 = '6', KEY_7 = '7', KEY_8 = '8', KEY_9 = '9',

    ESCAPE    = 0x1B,  ///< VK_ESCAPE
    SPACE     = 0x20,  ///< VK_SPACE
    ENTER     = 0x0D,  ///< VK_RETURN
    BACKSPACE = 0x08,  ///< VK_BACK
    TAB       = 0x09,  ///< VK_TAB
    SHIFT     = 0x10,  ///< VK_SHIFT
    CTRL      = 0x11,  ///< VK_CONTROL
    ALT       = 0x12,  ///< VK_MENU
    LEFT      = 0x25,  ///< VK_LEFT
    RIGHT     = 0x27,  ///< VK_RIGHT
    UP        = 0x26,  ///< VK_UP
    DOWN      = 0x28,  ///< VK_DOWN

    /// VK_F1..VK_F12 は 0x70 から連番。
    F1  = 0x70, F2  = 0x71, F3  = 0x72, F4  = 0x73,
    F5  = 0x74, F6  = 0x75, F7  = 0x76, F8  = 0x77,
    F9  = 0x78, F10 = 0x79, F11 = 0x7A, F12 = 0x7B,

    /// マウスボタン — VK_LBUTTON/RBUTTON/MBUTTON はキーボード配列(0-255)内に収まる。
    /// KeyDown / KeyHeld / KeyUp で通常キーと同じように使える。
    MouseLeft   = 0x01,  ///< VK_LBUTTON
    MouseRight  = 0x02,  ///< VK_RBUTTON
    MouseMiddle = 0x04,  ///< VK_MBUTTON
};

/// @brief KeyCode の名前表。保存名は .scene / .prefab の TOML に書く綴り (表示名も同じ)。
/// @note 保存名・表示名の唯一の定義。手書きの変換関数を足さず、この表から引く。
inline constexpr util::EnumTable<KeyCode, 63> KEY_CODE_TABLE{{{
    {KeyCode::A, "A"},
    {KeyCode::B, "B"},
    {KeyCode::C, "C"},
    {KeyCode::D, "D"},
    {KeyCode::E, "E"},
    {KeyCode::F, "F"},
    {KeyCode::G, "G"},
    {KeyCode::H, "H"},
    {KeyCode::I, "I"},
    {KeyCode::J, "J"},
    {KeyCode::K, "K"},
    {KeyCode::L, "L"},
    {KeyCode::M, "M"},
    {KeyCode::N, "N"},
    {KeyCode::O, "O"},
    {KeyCode::P, "P"},
    {KeyCode::Q, "Q"},
    {KeyCode::R, "R"},
    {KeyCode::S, "S"},
    {KeyCode::T, "T"},
    {KeyCode::U, "U"},
    {KeyCode::V, "V"},
    {KeyCode::W, "W"},
    {KeyCode::X, "X"},
    {KeyCode::Y, "Y"},
    {KeyCode::Z, "Z"},
    {KeyCode::KEY_0, "0"},
    {KeyCode::KEY_1, "1"},
    {KeyCode::KEY_2, "2"},
    {KeyCode::KEY_3, "3"},
    {KeyCode::KEY_4, "4"},
    {KeyCode::KEY_5, "5"},
    {KeyCode::KEY_6, "6"},
    {KeyCode::KEY_7, "7"},
    {KeyCode::KEY_8, "8"},
    {KeyCode::KEY_9, "9"},
    {KeyCode::ESCAPE, "Escape"},
    {KeyCode::SPACE, "Space"},
    {KeyCode::ENTER, "Enter"},
    {KeyCode::BACKSPACE, "Backspace"},
    {KeyCode::TAB, "Tab"},
    {KeyCode::SHIFT, "Shift"},
    {KeyCode::CTRL, "Ctrl"},
    {KeyCode::ALT, "Alt"},
    {KeyCode::LEFT, "Left"},
    {KeyCode::RIGHT, "Right"},
    {KeyCode::UP, "Up"},
    {KeyCode::DOWN, "Down"},
    {KeyCode::F1, "F1"},
    {KeyCode::F2, "F2"},
    {KeyCode::F3, "F3"},
    {KeyCode::F4, "F4"},
    {KeyCode::F5, "F5"},
    {KeyCode::F6, "F6"},
    {KeyCode::F7, "F7"},
    {KeyCode::F8, "F8"},
    {KeyCode::F9, "F9"},
    {KeyCode::F10, "F10"},
    {KeyCode::F11, "F11"},
    {KeyCode::F12, "F12"},
    {KeyCode::MouseLeft, "MouseLeft"},
    {KeyCode::MouseRight, "MouseRight"},
    {KeyCode::MouseMiddle, "MouseMiddle"},
}}};

} // namespace fbzz::input
