/// @file    ManagedScriptRuntimeState.hpp
/// @brief   ManagedScriptRuntime の pimpl。責務ごとの非公開クラスを束ね、共有の診断文だけを持つ。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include "ManagedAssemblyLoader.hpp"
#include "ManagedCallScope.hpp"
#include "ManagedInstanceTable.hpp"
#include "ManagedServiceBridges.hpp"
#include <string>

namespace fbzz::scene {

namespace managed_detail {

inline constexpr uint32_t TYPE_GIZMO_METADATA_FLAG = 2U;
inline constexpr uint32_t TYPE_LIFECYCLE_METADATA_FLAG = 4U;
inline constexpr uint32_t UPDATE_CALLBACK = 8U;
inline constexpr uint32_t FIXED_UPDATE_CALLBACK = 16U;
inline constexpr uint32_t LATE_UPDATE_CALLBACK = 32U;
inline constexpr uint32_t LIFECYCLE_CALLBACK_MASK = UPDATE_CALLBACK | FIXED_UPDATE_CALLBACK | LATE_UPDATE_CALLBACK;
inline constexpr uint32_t GIZMO_REGULAR_CALLBACK = 1U;
inline constexpr uint32_t GIZMO_SELECTED_CALLBACK = 2U;
inline constexpr uint32_t GIZMO_CALLBACK_MASK = GIZMO_REGULAR_CALLBACK | GIZMO_SELECTED_CALLBACK;

inline ManagedBridgeRequest InstanceRequest(ManagedBridgeOp op, uint64_t generation, uint64_t instanceId, uint64_t ownerId)
{
    ManagedBridgeRequest request;
    request.op = op;
    request.generation = generation;
    request.instanceId = instanceId;
    request.ownerId = ownerId;
    return request;
}

}

/// @brief 責務ごとの非公開クラスを持つだけの pimpl。状態と手順は各クラスと ManagedScriptRuntime が持つ。
struct ManagedScriptRuntime::Impl {
    struct NativeCall; ///< NativeDispatch 1 回分の呼び出し。定義は ManagedScriptNativeDispatch.cpp。
    struct ScopedCall; ///< 呼び出しスコープが確定した後の要求。定義は ManagedScriptNativeDispatch.cpp。

    ManagedAssemblyLoader loader; ///< Host の接続・世代・型カタログ。
    ManagedInstanceTable instances; ///< 生存 Adapter・所有者の接続記録・登録済み Object。
    ManagedCallScope calls; ///< 実行中の callback の呼び出しスコープとアセット読み取り。
    ManagedServiceBridges bridges; ///< NativeDispatch が使うサービス・物理・一括転送の橋渡し。
    std::string diagnostic; ///< 直近の失敗理由。全責務が書くので Impl に置く。

    /// @brief Adapter の所属の Scene / GameObject が変わったとき、接続の文脈を作り直して Object を登録し直す。
    /// @param[in,out] adapter 対象の Adapter。
    void RebindContext(ManagedScriptAdapter& adapter);

    /// @brief 成功済みの所有者接続の記録が、Adapter の現在の文脈と一致しているか。
    /// @param[in] adapter 対象の Adapter。
    /// @param[in] object Adapter が結び付いた GameObject。
    [[nodiscard]] bool IsBindingCurrent(const ManagedScriptAdapter& adapter, const GameObject& object) const;

    /// @note 一時転送と読み取りを終了してから、同期再入前のスコープへ戻す。
    void EndCallback(uint64_t callId, const ManagedCallScope::Scope& previous)
    {
        bridges.EndCall(callId);
        calls.EndCall(callId, previous);
    }
};

}
