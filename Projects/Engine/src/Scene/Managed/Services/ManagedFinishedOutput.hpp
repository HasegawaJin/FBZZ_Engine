/// @file    ManagedFinishedOutput.hpp
/// @brief   サービス呼び出しの出力を、有限チェックを通してから呼び出し元へ移す共通の土台。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#pragma once
#include "ManagedServicesBridge.hpp"
#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>

namespace fbzz::scene::managed_detail {

/// 各サービスは「引数の検査 → 処理 → 出力の有限チェック → result への移動」を Finish で同じ順に行う。
/// output は処理中の出力で、成功したときだけ result へ移す。
struct ManagedFinishedOutput {
    explicit ManagedFinishedOutput(ManagedServiceResult& out) : result(out) {}

    ManagedServiceResult output;       ///< 処理中の出力。成功したときだけ result へ移す。
    ManagedServiceResult& result;      ///< 呼び出し元へ返す出力。

    /// @brief 出力の値が有限か確かめて result へ移す。有限でなければ INVALID_ARGUMENT。
    ManagedBridgeStatus Complete()
    {
        if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        result = std::move(output);
        return ManagedBridgeStatus::OK;
    }
    /// @brief 引数の検証が通れば body を実行して Complete する。検証に落ちるか body が false を返せば INVALID_ARGUMENT。
    template<typename Body>
    ManagedBridgeStatus Finish(bool valid, Body&& body)
    {
        if (!valid) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if constexpr (std::is_same_v<std::invoke_result_t<Body&>, bool>) {
            if (!body()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
        } else {
            body();
        }
        return Complete();
    }
};

} // namespace fbzz::scene::managed_detail
