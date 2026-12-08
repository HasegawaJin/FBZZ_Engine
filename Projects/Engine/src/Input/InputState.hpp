/// @file    InputState.hpp
/// @brief   キーボード・マウス入力の状態を 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note Input の static 関数は「現在の InputState」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedInputState で独立した状態に切り替えられる。
#pragma once
#include <Engine/Api.hpp>
#include "GameInputConsumption.hpp"
#include "Math/LinearAlgebra/Vector2.hpp"

#include <array>
#include <string>
#include <unordered_map>

namespace fbzz::input::input_detail {

/// @brief Input が保持する全ての可変状態。
struct InputState final {
    static constexpr int KEY_COUNT = 256; ///< キーの数。
    static constexpr int MOUSE_BUTTON_COUNT = 3; ///< マウスボタンの数。

    std::array<bool, KEY_COUNT> current{};                      ///< 物理キーの現在状態
    std::array<bool, KEY_COUNT> previous{};                     ///< 物理 + 注入を合成した前フレームのキー状態
    std::array<bool, MOUSE_BUTTON_COUNT> mouseCurrent{};        ///< 物理マウスボタンの現在状態
    std::array<bool, MOUSE_BUTTON_COUNT> mousePrevious{};       ///< 物理 + 注入を合成した前フレームのボタン状態
    math::Vector2 mousePos{};                                   ///< クライアント座標のマウス位置
    math::Vector2 prevMousePos{};                               ///< 前フレームのマウス位置
    math::Vector2 overrideMouseDelta{};                         ///< Locked 用に注入された移動量
    float scrollDelta = 0.0f;                                   ///< 今フレームのホイール量
    bool hasOverrideMouseDelta = false;                         ///< overrideMouseDelta が有効か
    std::array<bool, KEY_COUNT> injectedKeys{};                 ///< 注入されたキー状態
    std::array<bool, MOUSE_BUTTON_COUNT> injectedMouseButtons{};///< 注入されたマウスボタン状態
    std::unordered_map<std::string, float> virtualAxes;         ///< 名前付き仮想軸
    std::unordered_map<std::string, bool> virtualButtons;       ///< 名前付き仮想ボタン
    std::string textInput;                                      ///< 今フレームのテキスト入力 (UTF-8)
    std::array<bool, KEY_COUNT> previousPhysicalKeys{};         ///< 前フレームの物理キー状態
    std::array<bool, MOUSE_BUTTON_COUNT> previousPhysicalMouseButtons{}; ///< 前フレームの物理ボタン状態
    std::string gameTextInput;                                  ///< ゲームが読めるテキスト入力 (UTF-8)
    std::array<bool, KEY_COUNT> previousInjectedKeys{};         ///< 前フレームの注入キー状態
    std::array<bool, MOUSE_BUTTON_COUNT> previousInjectedMouseButtons{}; ///< 前フレームの注入ボタン状態
    math::Vector2 injectedMouseDelta{};                         ///< 注入されたマウス移動量
    math::Vector2 injectedMousePosition{};                      ///< 注入されたマウス位置
    float injectedMouseScroll = 0.0f;                           ///< 注入されたホイール量
    bool hasInjectedMouseDelta = false;                         ///< injectedMouseDelta が有効か
    bool hasInjectedMousePosition = false;                      ///< injectedMousePosition が有効か
    GameInputConsumption consumption;                           ///< ゲーム入力取得時に押されていた操作の消費状態
};

/// @brief 現在の InputState を返す。
/// @return SetCurrentInputState で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API InputState& CurrentInputState();

/// @brief 現在の InputState を差し替える。
/// @param[in] state 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態 (既定のインスタンスが現在だった場合はそのポインター)。
FBZZ_ENGINE_API InputState* SetCurrentInputState(InputState* state);

/// @brief スコープの間だけ現在の InputState を差し替える。テストで状態を独立させる用途。
class ScopedInputState final {
public:
    explicit ScopedInputState(InputState& state) : m_previous(SetCurrentInputState(&state)) {}
    ~ScopedInputState() { SetCurrentInputState(m_previous); }
    ScopedInputState(const ScopedInputState&) = delete;
    ScopedInputState& operator=(const ScopedInputState&) = delete;

private:
    InputState* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::input::input_detail
