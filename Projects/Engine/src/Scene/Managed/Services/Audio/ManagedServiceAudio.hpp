/// @file    ManagedServiceAudio.hpp
/// @brief   マネージド音声操作と所有者に紐づく合成音ハンドル。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include "../../Interop/ManagedServiceArguments.hpp"
#include "../ManagedServicesBridge.hpp"

#include <Engine/Scene/ScriptProxy/Audio/ScriptAudioProxy.hpp>
#include <unordered_map>

namespace fbzz::scene::managed_detail {

struct ManagedServiceCall;

/// @brief selector が、対象の AudioSourceComponent の設定を操作するかどうかを返す。
/// @param[in] selectorNumber C# から届いた Audio サービスの素の selector 番号。
/// @return AudioSourceComponent を操作する selector なら true。対象に無ければ NOT_FOUND、削除予約中でも NOT_FOUND にする。
/// @note 設定を操作する selector 46〜56 (RunAudioSourceSettings が扱う) は、この関数が false を返し、受け取り側が個別に検査する。
FBZZ_ENGINE_API bool IsAudioSourceSelector(uint32_t selectorNumber);

/// @note クリップとループのハンドルは世代、所有者、シーンに紐づく。解放は AudioManager の生存中に行う。
class ManagedServiceAudio {
public:
    ManagedBridgeStatus Run(const ManagedServiceCall& call, const ManagedServiceArguments& arguments, ManagedServiceResult& output);
    void CancelOwner(uint64_t ownerId, Script* caller, Script& view);
    void RetireGeneration(uint64_t generation, Script& view);

private:
    struct ClipRecord {
        uint64_t generation;
        uint64_t owner;
        uint64_t scene;
        SynthClip clip;
    };

    struct LoopRecord {
        uint64_t generation;
        uint64_t owner;
        uint64_t scene;
        AudioLoop loop;
    };

    std::unordered_map<int64_t, ClipRecord> m_clips; ///< 両方の型で同じ採番を使い、解放後も過去の値を再利用しない。
    std::unordered_map<int64_t, LoopRecord> m_loops;
    int64_t m_nextHandle = 1;

    ManagedBridgeStatus RunAdvanced(const ManagedServiceCall& call, const ManagedServiceArguments& arguments, ManagedServiceResult& output);
    ManagedBridgeStatus RunSynthesize(const ManagedServiceCall& call, ManagedServiceResult& output);
    ManagedBridgeStatus RunClip(const ManagedServiceCall& call);
    ManagedBridgeStatus RunUpdateLoop(const ManagedServiceCall& call, ManagedServiceResult& output);
    ManagedBridgeStatus RunLoopControl(const ManagedServiceCall& call, ManagedServiceResult& output);
    ClipRecord* FindOwnedClip(const ManagedServiceCall& call);
    LoopRecord* FindOwnedLoop(const ManagedServiceCall& call);
};

}
