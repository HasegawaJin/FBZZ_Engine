/// @file    FunctionRef.hpp
/// @brief   呼び出し可能オブジェクトを借りて呼ぶだけの軽い参照 FunctionRef (所有・確保なし)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <memory>
#include <type_traits>
#include <utility>

namespace fbzz::util {

/// @brief 呼び出し側の呼び出し可能オブジェクトを借りて呼ぶだけの軽い参照 (所有もコピーもしない)。
/// @note 毎フレームや描画ごとに作られるコールバックを、std::function の確保なしで関数へ渡すために使う。
/// @note 借りるだけなので、参照先は呼び出し (関数の戻り) が終わるまで生きている必要がある。値として保存して後で呼ぶ用途には使わない (その場合は std::function)。
/// @note 空 (呼び出し可能オブジェクトを借りていない) の状態を持ち、`if (ref)` で判定できる。空のまま呼ぶと未定義動作。
/// @see https://wg21.link/P0792 function_ref: a non-owning reference to a Callable (標準化提案。同じ設計)
template<class Signature>
class FunctionRef;

template<class Result, class... Args>
class FunctionRef<Result(Args...)> {
public:
    /// @brief 空の参照を作る。
    FunctionRef() noexcept = default;

    /// @brief 呼び出し可能オブジェクトを借りる。
    /// @param[in] callable 借りる対象。右辺値 (ラムダの一時オブジェクトなど) でもよいが、呼び出しが終わるまで生きていること。
    /// @note 型消去のため、借りた対象を void* に戻して呼ぶ。const のラムダも呼べるよう const を外して保持するが、対象を書き換える呼び出しは対象自身の operator() の const 性に従う。
    template<class Callable>
        requires (!std::is_same_v<std::remove_cvref_t<Callable>, FunctionRef>)
    FunctionRef(Callable&& callable) noexcept
        : m_object(const_cast<void*>(static_cast<const void*>(std::addressof(callable))))
        , m_invoke([](void* object, Args... args) -> Result {
            return (*static_cast<std::add_pointer_t<std::remove_reference_t<Callable>>>(object))(std::forward<Args>(args)...);
        })
    {
    }

    /// @brief 借りた対象を呼ぶ。
    Result operator()(Args... args) const
    {
        return m_invoke(m_object, std::forward<Args>(args)...);
    }

    /// @brief 対象を借りているか。
    explicit operator bool() const noexcept { return m_invoke != nullptr; }

private:
    void* m_object = nullptr; ///< 借りている呼び出し可能オブジェクト。
    Result (*m_invoke)(void*, Args...) = nullptr; ///< m_object を元の型へ戻して呼ぶ関数。
};

} // namespace fbzz::util
