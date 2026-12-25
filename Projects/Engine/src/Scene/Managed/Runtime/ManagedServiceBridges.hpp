/// @file    ManagedServiceBridges.hpp
/// @brief   NativeDispatch が使う、サービス・物理・一括転送の橋渡し状態をまとめた非公開状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include "../Services/AI/ManagedAiCrowdTransfer.hpp"
#include "../Services/AI/ManagedAiPoseTransfer.hpp"
#include "../Objects/ManagedBatchTransfers.hpp"
#include "../Services/Physics/ManagedPhysicsBridge.hpp"
#include "../Services/ManagedServicesBridge.hpp"
#include "../Objects/ManagedTransformBatch.hpp"
#include <string>
#include <vector>

namespace fbzz::scene {

/// @brief managed からの要求を各サービスへ配送する NativeDispatch が持つ橋渡しの状態。
struct ManagedServiceBridges {
    managed_detail::ManagedPhysicsBridge physicsBridge; ///< 物理の読み書きと問い合わせ。
    managed_detail::ManagedServicesBridge servicesBridge; ///< SERVICE_* 系の一時転送と所有者ごとの購読。
    managed_detail::ManagedTransformBatch transformBatch; ///< Transform の一括読み書き。
    managed_detail::ManagedBatchTransfers batchTransfers; ///< 一括転送の一時バッファ。
    managed_detail::ManagedAiCrowdTransfer aiCrowdTransfer; ///< AI 群衆の転送。
    managed_detail::ManagedAiPoseTransfer aiPoseTransfer; ///< AI ポーズの転送。
    std::vector<managed_detail::ManagedPhysicsHit> physicsHits; ///< 物理の問い合わせの当たり。容量だけを使い回し、呼び出しの外では常に空。
    std::string physicsReply; ///< 物理の問い合わせの応答を組み立てる作業領域。中身は呼び出しごとに作り直す。

    /// @brief 指定の呼び出しが残した一時転送を終了する。
    /// @param[in] callId 終了する呼び出し。
    void EndCall(uint64_t callId)
    {
        servicesBridge.EndCall(callId);
        batchTransfers.EndCall(callId);
    }
};

}
