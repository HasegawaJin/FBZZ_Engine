/// @file    AudioSystem.hpp
/// @brief   AudioSourceComponent から再生命令を発行する Scene System。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note Scene のデータを走査し、audio::AudioManager へ高レベル操作を渡す。
/// @note デバイス API 依存は audio モジュール内に閉じ込める。
/// @note ctx.audioManager が null の場合はスキップ（SetAudioManager 未設定時）。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"
#include <Engine/Reflection/References/Entity.hpp>
#include <vector>

namespace fbzz::scene {

/// @brief AudioSource の再生と、リスナーの更新を行うシステム。
class AudioSystem final : public ISystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "AudioSystem"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateScript; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess  GetAccess()  const override;
    /// @brief 実行順の制約を返す。
    FBZZ_ENGINE_API OrderingHints    GetOrder()   const override;
    /// @brief 音源の再生・停止とリスナーを更新する。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
private:
    class Frame;
    /// @brief このシステムが開始した音声 1 つ。
    /// @note Scene から消えた音源の voice を次の Update で退役させる。生存 voice だけを保持する。
    struct OwnedVoice {
        EntityID owner; ///< 音声を所有する AudioSource の個体。
        uint32_t voiceId; ///< 音声エンジンが発行した音声 ID。
        bool oneShot; ///< 1 回だけ鳴らす音声か。
    };
    std::vector<OwnedVoice> m_ownedVoices; ///< このシステムが開始して、まだ終わっていない音声。個体が破棄されたら止める。
    uint64_t m_sceneGeneration = 0; ///< 音声を開始したときの Scene の世代。変わったら音声をすべて止める。
};

} // namespace fbzz::scene
