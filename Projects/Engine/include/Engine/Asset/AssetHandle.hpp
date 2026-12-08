/// @file    AssetHandle.hpp
/// @brief   世代番号付き型安全アセットハンドル。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// AssetManager のスロットプールへの安全な参照。id=0 は常に Null。
#pragma once
#include <cstdint>

namespace fbzz::asset {

template<typename T>
struct AssetHandle {
    uint32_t id  = 0; ///< 対応する型の AssetStore 内の割り当て番号。0 は無効。
    uint32_t gen = 0; ///< 番号を同じストアで再利用したときに旧ハンドルと区別する世代。

    /// @brief 割り当て番号が有効か。ロード完了を表すものではない。
    [[nodiscard]] bool IsValid()         const { return id != 0; }
    explicit operator bool()             const { return IsValid(); }
    bool operator==(const AssetHandle&) const = default;

    /// @brief どのアセットも指さないハンドルを返す。
    static AssetHandle Null() { return {}; }
};

} // namespace fbzz::asset
