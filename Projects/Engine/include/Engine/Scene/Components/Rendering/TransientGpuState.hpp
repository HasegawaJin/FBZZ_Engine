/// @file    TransientGpuState.hpp
/// @brief   GPU 実行状態の所有権をコピーせず、複製先を未初期化から始める共通基底。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include <utility>

namespace fbzz::scene {
/// @note State は所有資源と再確保に必要なキャッシュだけを持ち、設定値は派生 Component に置く。
/// @note コピーは空の状態を作り、移動だけが所有権を渡す。OwnedResource の破棄は各作成元へ返却する。
template<class State>
struct TransientGpuState : State {
    /// @brief 既定の状態で作る。
    TransientGpuState() = default;
    /// @brief 空の状態を作る。コピー元の GPU 資源は引き継がない。
    TransientGpuState(const TransientGpuState&) : State{} { InvalidateDependentState(); }
    /// @brief 空の状態へ戻す。コピー元の GPU 資源は引き継がない。
    /// @param[in] other コピー元。
    /// @return 自身への参照。
    TransientGpuState& operator=(const TransientGpuState& other)
    {
        if (this != &other) {
            ResetGpuRuntime();
        }
        return *this;
    }
    /// @brief 状態を引き取り、引き取り元を空にする。
    /// @param[in,out] other 引き取り元。
    TransientGpuState(TransientGpuState&& other) noexcept : State(std::move(other))
    { static_cast<State&>(other) = State{}; }
    /// @brief 状態を引き取り、引き取り元を空にする。
    /// @param[in,out] other 引き取り元。
    /// @return 自身への参照。
    TransientGpuState& operator=(TransientGpuState&& other) noexcept
    {
        if (this != &other) {
            static_cast<State&>(*this) = std::move(static_cast<State&>(other));
            static_cast<State&>(other) = State{};
        }
        return *this;
    }
    /// @brief GPU 資源を捨てて空の状態へ戻す。
    void ResetGpuRuntime()
    {
        static_cast<State&>(*this) = State{};
        InvalidateDependentState();
    }
private:
    /// @note 空の新規設定と、既存データを再転送するコピー・無効化を区別する。
    void InvalidateDependentState()
    {
        if constexpr (requires(State& state) { state.OnResetGpuRuntime(); }) {
            static_cast<State&>(*this).OnResetGpuRuntime();
        }
    }
};
}
