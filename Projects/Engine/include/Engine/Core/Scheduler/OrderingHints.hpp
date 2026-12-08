/// @file    OrderingHints.hpp
/// @brief   同 Phase 内の実行順序制約を型安全に宣言する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <typeindex>
#include <vector>

namespace fbzz {

struct OrderingHints {
    std::vector<std::type_index> after; ///< これらの型を扱うシステムより後に実行する。
    std::vector<std::type_index> before; ///< これらの型を扱うシステムより前に実行する。

    template <typename T>
    OrderingHints& After()
    {
        after.push_back(typeid(T));
        return *this;
    }
    template <typename T>
    OrderingHints& Before()
    {
        before.push_back(typeid(T));
        return *this;
    }
};

} // namespace fbzz
