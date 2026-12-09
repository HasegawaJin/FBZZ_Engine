/// @file    ManagedServiceArguments.hpp
/// @brief   マネージドサービスの検証済み固定形式パケット。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace fbzz::scene::managed_detail {

/// @note 浮動小数点要素の有限性と文字列のバイト範囲はディスパッチの前に検証する。
struct ManagedServiceArguments {
    uint64_t relatedId = 0;
    int64_t integer = 0;
    std::vector<float> values;
    std::vector<std::string> text;
};

[[nodiscard]] inline bool FitsInt(int64_t integer)
{ return integer >= std::numeric_limits<int>::min() && integer <= std::numeric_limits<int>::max(); }

[[nodiscard]] inline bool MatchesServiceArguments(const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    uint32_t expectedFlags, std::size_t floatCount, std::size_t stringCount)
{
    return request.flags == expectedFlags && arguments.values.size() == floatCount && arguments.text.size() == stringCount
        && arguments.integer == 0 && arguments.relatedId == 0;
}


/// @brief 引数の形 (フラグ・数値の個数・文字列の個数) を確かめてから action を実行する。
/// @param[in] request 受け取った要求。
/// @param[in] arguments 検証済みのパケット。
/// @param[in] expectedFlags 期待するフラグ (読み取りなら 1、書き込みなら 0)。
/// @param[in] floatCount 期待する数値引数の個数。
/// @param[in] stringCount 期待する文字列引数の個数。
/// @param[in] action 形が合ったときに実行する処理。引数を取らず、結果は呼び出し側が捕捉した出力へ書く。
/// @return 形が合わなければ action を実行せず INVALID_ARGUMENT、合って実行したら OK。
template<class Action>
[[nodiscard]] ManagedBridgeStatus RunWithArguments(const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    uint32_t expectedFlags, std::size_t floatCount, std::size_t stringCount, Action&& action)
{
    if (!MatchesServiceArguments(request, arguments, expectedFlags, floatCount, stringCount)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    action();
    return ManagedBridgeStatus::OK;
}

/// @brief 書き込みで、整数引数が bool (0 か 1) の形のときだけ action を実行する。
/// @param[in] request 受け取った要求。フラグは 0 (書き込み) であること。
/// @param[in] arguments 検証済みのパケット。
/// @param[in] floatCount 期待する数値引数の個数。
/// @param[in] stringCount 期待する文字列引数の個数。
/// @param[in] action 形が合ったときに実行する処理。
/// @return 形が合わなければ INVALID_ARGUMENT、合って実行したら OK。
template<class Action>
[[nodiscard]] ManagedBridgeStatus RunWithBoolArgument(const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    std::size_t floatCount, std::size_t stringCount, Action&& action)
{
    if (request.flags != 0u || arguments.values.size() != floatCount || arguments.text.size() != stringCount
        || (arguments.integer != 0 && arguments.integer != 1) || arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    action();
    return ManagedBridgeStatus::OK;
}

/// @brief 書き込みで、整数引数が int に収まる形のときだけ action を実行する。
/// @param[in] request 受け取った要求。フラグは 0 (書き込み) であること。
/// @param[in] arguments 検証済みのパケット。
/// @param[in] floatCount 期待する数値引数の個数。
/// @param[in] stringCount 期待する文字列引数の個数。
/// @param[in] action 形が合ったときに実行する処理。
/// @return 形が合わなければ INVALID_ARGUMENT、合って実行したら OK。
template<class Action>
[[nodiscard]] ManagedBridgeStatus RunWithIntArgument(const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    std::size_t floatCount, std::size_t stringCount, Action&& action)
{
    if (request.flags != 0u || arguments.values.size() != floatCount || arguments.text.size() != stringCount
        || !FitsInt(arguments.integer) || arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    action();
    return ManagedBridgeStatus::OK;
}

}
