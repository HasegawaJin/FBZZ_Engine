/// @file    GamepadState.hpp
/// @brief   ゲームパッドの接続・ボタン・軸・振動の状態を 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note Gamepad の static 関数は「現在の GamepadContext」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedGamepadContext で独立した状態に切り替えられる。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Input/Gamepad.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace fbzz::input::gamepad_detail {

constexpr size_t PAD_BUTTON_COUNT = static_cast<size_t>(GamepadButton::COUNT); ///< ボタンの種類数
constexpr size_t PAD_AXIS_COUNT   = static_cast<size_t>(GamepadAxis::COUNT);   ///< 軸の種類数

/// @brief 1 スロット分のパッド状態。
struct PadState {
    bool connected = false;                                  ///< 接続されているか
    std::array<bool, PAD_BUTTON_COUNT> current = {};         ///< 今フレームのボタン状態
    std::array<bool, PAD_BUTTON_COUNT> previous = {};        ///< 前フレームのボタン状態
    std::array<float, PAD_AXIS_COUNT> axes = {};             ///< 軸の値
    float retryTimer = 0.0f;                                 ///< 未接続と判定してからの経過時間。再試行間隔を超えたら再試行する
    float vibrationRemaining = 0.0f;                         ///< 振動の残り時間 [s]。0 以下で停止する
    bool vibrationActive = false;                            ///< 振動を出力中か
};

/// @brief Gamepad が保持する全ての可変状態。
struct GamepadContext {
    std::array<PadState, Gamepad::MAX_PADS> pads = {}; ///< スロットごとのパッド状態
    int64_t lastCounter = 0;                           ///< 前回 Update からの実時間を測るための QPC 値。0 は未初期化
};

/// @brief 現在の GamepadContext を返す。
/// @return SetCurrentGamepadContext で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API GamepadContext& CurrentGamepadContext();

/// @brief 現在の GamepadContext を差し替える。
/// @param[in] context 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API GamepadContext* SetCurrentGamepadContext(GamepadContext* context);

/// @brief スコープの間だけ現在の GamepadContext を差し替える。テストで状態を独立させる用途。
class ScopedGamepadContext final {
public:
    explicit ScopedGamepadContext(GamepadContext& context) : m_previous(SetCurrentGamepadContext(&context)) {}
    ~ScopedGamepadContext() { SetCurrentGamepadContext(m_previous); }
    ScopedGamepadContext(const ScopedGamepadContext&) = delete;
    ScopedGamepadContext& operator=(const ScopedGamepadContext&) = delete;

private:
    GamepadContext* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::input::gamepad_detail
