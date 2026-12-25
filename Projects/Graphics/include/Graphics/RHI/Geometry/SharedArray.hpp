/// @file    SharedArray.hpp
/// @brief   同じ中身を複数の持ち主で読み、書き換えるときだけ自分の写しへ移る配列。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#pragma once
#include <atomic>
#include <cassert>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 複製しても中身を共有し続ける配列。書き換えは Edit を通す。
/// @tparam T 要素の型。
/// @note メッシュの頂点と添字は、メッシュ自身と、GPU バッファの読み返しの両方が使う。別々に持つと、1 シーンで数百 MB が二重になる。
/// @note 添字と反復子は読み取り専用の参照だけを返す。書ける参照を返すと、読むだけの呼び出しで写しを作るか、ほかの持ち主の中身まで変えてしまう。
template<typename T>
class SharedArray {
public:
    using value_type = T; ///< 要素の型。
    using const_iterator = const T*; ///< 要素を順に読む位置。
    using iterator = const_iterator; ///< 要素を順に読む位置。書き換える位置は無い。

    SharedArray() = default;
    /// @param[in] values 組み立てた中身。std::move で渡せばコピーしない。
    SharedArray(std::vector<T> values)
        : m_values(values.empty() ? nullptr : std::make_shared<std::vector<T>>(std::move(values)))
    {
    }
    /// @param[in] values 並べる要素。
    SharedArray(std::initializer_list<T> values)
        : SharedArray(std::vector<T>(values))
    {
    }

    /// @name 読み取り
    /// @{
    size_t size() const { return m_values ? m_values->size() : 0; }
    bool empty() const { return size() == 0; }
    /// @return 先頭の要素。空なら null のことがある。
    const T* data() const { return m_values ? m_values->data() : nullptr; }
    const_iterator begin() const { return data(); }
    const_iterator end() const { return data() + size(); }
    /// @pre 空でないこと。
    const T& front() const { return (*this)[0]; }
    /// @pre 空でないこと。
    const T& back() const { return (*this)[size() - 1]; }
    /// @param[in] index size() 未満の添字。
    const T& operator[](size_t index) const
    {
        assert(index < size());
        return (*m_values)[index];
    }
    /// @return 中身そのもの。コピーが要るときは、これを std::vector へ代入する。
    const std::vector<T>& Values() const
    {
        static const std::vector<T> none;
        return m_values ? *m_values : none;
    }
    /// @brief std::vector を読む関数へ、そのまま渡せるようにする。
    operator const std::vector<T>&() const { return Values(); }
    /// @}

    /// @brief 書き換える配列を返す。ほかの持ち主がいる間は、先に自分だけの写しへ移る。
    /// @note 返した参照は、この配列を複製した後や Content を渡した後には使わない。共有した中身を書き換えてしまう。
    [[nodiscard]] std::vector<T>& Edit()
    {
        if (!m_values) {
            m_values = std::make_shared<std::vector<T>>();
            return *m_values;
        }
        if (m_values.use_count() != 1) {
            m_values = std::make_shared<std::vector<T>>(*m_values);
            return *m_values;
        }
        // 最後まで共有していた相手は、別のスレッドで読んでいたことがある。その読み取りが済んでから書き換える。
        std::atomic_thread_fence(std::memory_order_acquire);
        return *m_values;
    }

    /// @return 今の中身の先頭を指し、寿命も保つポインター。空なら null。
    /// @note 受け取った側が持っている間は、Edit しても指す内容は変わらない。
    [[nodiscard]] std::shared_ptr<const void> Content() const
    {
        return empty() ? nullptr : std::shared_ptr<const void>(m_values, data());
    }

    /// @brief 要素がすべて等しいか比べる。
    friend bool operator==(const SharedArray& left, const SharedArray& right) { return left.Values() == right.Values(); }
    /// @brief 要素がすべて等しいか比べる。
    friend bool operator==(const SharedArray& left, const std::vector<T>& right) { return left.Values() == right; }

private:
    std::shared_ptr<std::vector<T>> m_values; ///< 複製と Content の受け取り手が共有する中身。何も入れていない間は null。
};

} // namespace fbzz::renderer
