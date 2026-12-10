/// @file    LogOnceFilter.hpp
/// @brief   同じ内容の警告を 1 回だけ通すための、出したものの記録。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <unordered_set>

namespace fbzz::core {

/// @brief 警告の識別子を覚え、初めて見た識別子だけを通す。
/// @note 毎フレーム通る経路で同じ失敗を毎回ログへ出すと Console が埋まるため、持ち主ごとに 1 つ持って識別子で区別する。
/// @note スレッド安全ではない。持ち主と同じスレッドからだけ使う。
class LogOnceFilter {
public:
    /// @brief 識別子を初めて見たときだけ true を返し、記録する。
    /// @param[in] key 警告の識別子。同じ識別子は 2 回目から false になる。
    /// @return 初めての識別子なら true。呼び出し側は true のときだけログを出す。
    /// @note 2 回目以降は文字列を作らずに探すだけにする。毎フレーム同じ失敗で呼ばれても確保が起きない。
    [[nodiscard]] bool First(std::string_view key)
    {
        if (m_seen.contains(key)) {
            return false;
        }
        m_seen.emplace(key);
        return true;
    }

    /// @brief 記録を空にする。以後は同じ識別子でも再び 1 回だけ通す。
    void Clear() { m_seen.clear(); }

private:
    /// @brief std::string と std::string_view を同じ値で混ぜるハッシュ。string_view のまま探せるようにする (異種検索)。
    /// @see https://en.cppreference.com/w/cpp/container/unordered_set/contains (C++20 の is_transparent による異種検索)
    struct Hash {
        using is_transparent = void;
        size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
    };
    std::unordered_set<std::string, Hash, std::equal_to<>> m_seen; ///< 通した識別子。
};

} // namespace fbzz::core
