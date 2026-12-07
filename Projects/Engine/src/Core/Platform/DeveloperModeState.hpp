/// @file    DeveloperModeState.hpp
/// @brief   開発者モードの「起動で強制」と「設定」を 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note DeveloperMode の static 関数は「現在の DeveloperModeState」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedDeveloperModeState で独立した状態に切り替えられる。
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::core::developer_mode_detail {

/// @brief DeveloperMode が保持する全ての可変状態。
struct DeveloperModeState final {
    bool forcedByLaunch = false; ///< 起動引数か環境変数でオンにされているか
    bool preference = false;     ///< 保存される設定値
};

/// @brief 現在の DeveloperModeState を返す。
/// @return SetCurrentDeveloperModeState で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API DeveloperModeState& CurrentDeveloperModeState();

/// @brief 現在の DeveloperModeState を差し替える。
/// @param[in] state 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API DeveloperModeState* SetCurrentDeveloperModeState(DeveloperModeState* state);

/// @brief スコープの間だけ現在の DeveloperModeState を差し替える。テストで状態を独立させる用途。
class ScopedDeveloperModeState final {
public:
    explicit ScopedDeveloperModeState(DeveloperModeState& state) : m_previous(SetCurrentDeveloperModeState(&state)) {}
    ~ScopedDeveloperModeState() { SetCurrentDeveloperModeState(m_previous); }
    ScopedDeveloperModeState(const ScopedDeveloperModeState&) = delete;
    ScopedDeveloperModeState& operator=(const ScopedDeveloperModeState&) = delete;

private:
    DeveloperModeState* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::core::developer_mode_detail
