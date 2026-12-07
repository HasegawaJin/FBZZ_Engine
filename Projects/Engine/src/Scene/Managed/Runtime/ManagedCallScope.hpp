/// @file    ManagedCallScope.hpp
/// @brief   実行中の managed callback の呼び出しスコープと、一時的なアセット読み取りを持つ非公開状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace fbzz::scene {

/// @brief 同期再入を含む managed callback の現在地と、callback 中だけ有効なアセット読み取りを持つ。
struct ManagedCallScope {
    /// @brief 現在の native → managed 呼び出しの識別。callId 0 は callback の外。
    struct Scope {
        uint64_t generation = 0; ///< 呼び出し先の世代。
        uint64_t instanceId = 0; ///< 呼び出し先の個体 ID。
        uint64_t ownerId = 0; ///< 呼び出し先の所有者 ID。
        uint64_t callId = 0; ///< 呼び出しごとの一意な ID。
        ManagedCallback callback = ManagedCallback::RESET; ///< 呼んでいる callback の種類。
    };

    /// @brief callback 中に読み取りを許した ReadAsset の結果。呼び出しの終了で破棄する。
    struct AssetRead {
        Scope caller; ///< 読み取りを要求した呼び出し。
        uint64_t sceneLifetime = 0; ///< 読み取り時点の Scene の寿命。
        uint64_t objectId = 0; ///< 読み取りを要求した Object の token。
        std::string bytes; ///< 読み取った内容。
    };

    Scope scope; ///< 現在の呼び出しスコープ。
    uint64_t nextCall = 1; ///< 次に振る callId。
    std::unordered_map<uint64_t, AssetRead> assetReads; ///< token ごとの読み取り結果。
    uint64_t nextAssetRead = 1; ///< 次に振るアセット読み取りの token。
    bool assetReadIdsExhausted = false; ///< token を使い切ったか。

    /// @brief 指定の呼び出しが残したアセット読み取りを破棄し、同期再入前のスコープへ戻す。
    /// @param[in] callId 終了する呼び出し。
    /// @param[in] previous 戻す先のスコープ。
    void EndCall(uint64_t callId, const Scope& previous)
    {
        std::erase_if(assetReads, [callId](const auto& item) { return item.second.caller.callId == callId; });
        scope = previous;
    }
};

}
