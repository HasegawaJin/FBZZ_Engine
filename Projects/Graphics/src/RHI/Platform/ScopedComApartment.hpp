/// @file    ScopedComApartment.hpp
/// @brief   WIC を呼ぶスレッドの COM 初期化を管理する。
/// @author  Hasegawa Jin
/// @date    2026-11-17
#pragma once

namespace fbzz::renderer::detail {
/// @brief 生きている間だけ、呼び出したスレッドで COM を使えるようにする。
/// @note スレッドの初期化は破棄で戻す。プロセスの COM は最初の 1 度から終了まで残し、DirectXTex が使い回す WIC のファクトリを守る。
class ScopedComApartment final {
public:
    ScopedComApartment();
    ~ScopedComApartment();
    ScopedComApartment(const ScopedComApartment&) = delete;
    ScopedComApartment& operator=(const ScopedComApartment&) = delete;
    [[nodiscard]] bool IsUsable() const { return m_usable; }

private:
    bool m_ownsApartment = false; ///< このスレッドの初期化を自分がしたか。true のときだけ破棄で解除する。
    bool m_usable = false; ///< このスレッドで COM を使えるか。先に STA で初期化されていた場合も true。
};
} // namespace fbzz::renderer::detail
