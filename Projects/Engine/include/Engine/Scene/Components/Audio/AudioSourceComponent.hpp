/// @file    AudioSourceComponent.hpp
/// @brief   GameObject に音声再生設定を持たせるコンポーネント。
/// @author  Hasegawa Jin
/// @date    2025-01-01
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Audio/Playback/VoiceLifetime.hpp>
#include <memory>
#include <algorithm>
#include <cmath>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::scene {

/// @note AudioSystem が走査して再生命令へ変換する。
/// @note Transform と AudioListenerComponent を使った距離減衰・左右パンにも対応する。
struct AudioSourceComponent {
    /// @note .wav / .mp3 / .ogg / .flac のほか、手続き効果音の .synth も指定できる
    /// @note (AudioManager が読み込み時に合成する)。
    std::string clipPath;
    bool        playOnAwake = false; ///< Sim 開始時に自動で再生を始めるか。
    bool        loop        = false; ///< ループ再生するか。
    bool        streaming   = false; ///< 長尺音声を固定量のバッファで再生する。開始後のデコードは専用スレッドで行う。
    float       volume      = 1.0f; ///< 音量の倍率 (1 で原音)。
    float       pitch       = 1.0f; ///< 再生速度とピッチの倍率 (1 で原音)。
    /// @note 出力先ミキサーバス。ProjectSettings の [[audio.bus]] で定義した名前。
    /// @note 未知の名前は Master へ落ちる。
    std::string busName     = "SE";
    float       spatialBlend = 0.0f; ///< 0 は 2D、1 は完全な 3D。中間値は距離減衰とパンを線形にブレンドする。
    float       minDistance  = 1.0f; ///< この距離 [m] までは距離減衰しない。
    float       maxDistance  = 50.0f; ///< この距離 [m] 以遠では距離ゲインが 0 になる。
    float       rolloffFactor = 1.0f; ///< 距離ゲイン (1 - 正規化距離) に掛ける指数。大きいほど近くで急に弱まる。
    float       airAbsorption = 0.0f; ///< 遠ざかるほど高域を吸わせる量 (0 で無加工)。距離そのものは rolloffFactor が受け持つ。
    float       dopplerLevel = 0.0f; ///< 相対速度によるピッチ変化の強さ。0 で無効、1 で物理どおり。既定は 0。
    float       lowPassCutoff = 1.0f; ///< 音源単位の正規化 low-pass。1 は無加工。共有バスを変えず水中などの音色を制御する。
    float       m_lowPassFrom = 1.0f; ///< 補間状態は保存しない。音量フェードとは独立して Sim 時間で進める。
    float       m_lowPassTarget = 1.0f; ///< FadeLowPassTo の補間先の cutoff。
    float       m_lowPassElapsed = 0.0f; ///< 補間開始からの経過時間 [s]。
    float       m_lowPassDuration = 0.0f; ///< 補間の所要時間 [s]。
    bool        m_lowPassFading = false; ///< low-pass の補間中か。SetLowPassCutoff で止まる。

    /// @return 不正・非有限入力では現在値と補間状態を変更しない。
    /// @brief low-pass の cutoff を即時に設定し、補間を止める。
    /// @param[in] cutoff 正規化 cutoff。0 以上 1 以下の有限値。
    bool SetLowPassCutoff(float cutoff)
    {
        if (!std::isfinite(cutoff) || cutoff < 0.0f || cutoff > 1.0f) {
            return false;
        }
        lowPassCutoff = cutoff;
        m_lowPassFading = false;
        return true;
    }
    /// @brief 現在の cutoff から補間する。0 秒は即時適用、再要求は現在値から開始する。
    /// @param[in] cutoff 補間先の正規化 cutoff。0 以上 1 以下の有限値。
    /// @param[in] seconds 補間時間 [s]。0 以上の有限値で、0 は即時適用。
    /// @return 不正・非有限入力なら false で、現在値と補間状態は変えない。
    bool FadeLowPassTo(float cutoff, float seconds)
    {
        if (!std::isfinite(cutoff) || cutoff < 0.0f || cutoff > 1.0f
            || !std::isfinite(seconds) || seconds < 0.0f) {
            return false;
        }
        if (seconds == 0.0f) {
            return SetLowPassCutoff(cutoff);
        }
        m_lowPassFrom = std::isfinite(lowPassCutoff) ? std::clamp(lowPassCutoff, 0.0f, 1.0f) : 1.0f;
        m_lowPassTarget = cutoff;
        m_lowPassElapsed = 0.0f;
        m_lowPassDuration = seconds;
        m_lowPassFading = true;
        return true;
    }
    int         priority = 0; ///< 同時発音数が上限に達したとき、これが低い音から畳まれる。
    bool        enabled     = true; ///< false なら AudioSystem がこの音源を処理しない。
    bool        m_played       = false; ///< PlayOnAwake が発火済みかを追跡し、重複再生を防ぐ
    bool        m_isPlaying    = false; ///< 現在再生中
    bool        m_isPaused     = false; ///< 一時停止中
    bool        m_pendingPlay  = false; ///< 次フレームに再生要求
    bool        m_pendingStop  = false; ///< 次フレームに停止要求
    bool        m_pendingPause = false; ///< 次フレームに一時停止要求
    bool        m_pendingResume = false; ///< 次フレームに再開要求
    std::shared_ptr<audio::VoiceLifetime> m_scriptLoopLifetime; ///< Script 所有ループだけが設定する。保存しない。音源削除でも weak な voice の寿命が切れる。
    uint32_t    m_voiceId      = 0; ///< AudioManager が返す非所有 voice ハンドル

    /// @note 前フレームのワールド座標と、それが有効かどうか。Doppler の相対速度に使う。
    /// @note 物理の速度を見ないのは、音源が RigidBody を持たない飾りであることが多いため。
    math::Vector3 m_previousPosition{}; ///< 前フレームのワールド座標 [m]。
    bool          m_hasPreviousPosition = false; ///< m_previousPosition が有効か。

    /// @note 手続き生成クリップを主 voice として鳴らす要求。clipPath より優先する。
    /// @note 参照カウントを 1 つ持った状態で積まれ、AudioSystem が再生後に手放す。
    /// @note PCM の実体は AudioManager が抱え、誰も参照しなくなった瞬間に解放される。
    /// @note 積んでから鳴るまでの 1 フレームで解放されないよう、要求自身が参照を握る。
    uint32_t    m_pendingClipId = 0; ///< 鳴らす手続き生成クリップの ID。0 なら要求なし。

    /// @note 主 voice に重ねて 1 度だけ鳴らす要求。
    struct OneShotRequest {
        std::string path; ///< 空なら clipId を使う
        uint32_t    clipId      = 0; ///< 生成クリップ。参照を 1 つ握る
        float       volumeScale = 1.0f; ///< この要求だけに掛ける音量倍率。
    };
    std::vector<OneShotRequest> m_pendingOneShots; ///< 単一スロットだと同じフレームの 2 回目の要求が上書きで消えるため列で持つ。
    /// @note 1 フレームに積める上限。AudioSystem は SimOnly なので、Edit モードで
    /// @note 誰も引き取らないまま積み続けても膨らまないように蓋をする。
    static constexpr size_t MAX_PENDING_ONE_SHOTS = 16;
    /// @note 再生中の OneShot も所有音源を追従する。ハンドルと倍率のみを保持し PCM は保持しない。
    struct ActiveOneShot {
        uint32_t voiceId = 0; ///< 再生中の voice ハンドル。非所有。
        float volumeScale = 1.0f; ///< この voice だけに掛ける音量倍率。
    };
    std::vector<ActiveOneShot> m_activeOneShots; ///< 再生中の OneShot。所有音源の移動に追従させるために保持する。
    static constexpr size_t MAX_ACTIVE_ONE_SHOTS = 16; ///< 上限に達した音源の追加要求は捨てる。既存 voice を再起動しない。

    /// @brief Inspector に表示する型名。
    const char* GetTypeName() const { return "Audio Source"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.BeginField("clipPath", "clipPath");
        r.SetFieldHint(IReflector::FieldHint::File);
        r.SetFileExtensions(kAudioClipExtensions);
        r.Field("clipPath", clipPath);
        r.EndField();
        r.Field("playOnAwake", playOnAwake);
        r.Field("loop", loop);
        r.Field("streaming", streaming);
        r.FloatRange("volume", volume, 0.0f, 1.0f);
        r.FloatRange("pitch", pitch, 0.01f, 4.0f);
        r.BeginField("busName", "busName");
        r.SetFieldHint(IReflector::FieldHint::AudioBus);
        r.Field("busName", busName);
        r.Tooltip("Output mixer bus (defined in Project Settings > Audio)");
        r.EndField();
        r.FloatRange("spatialBlend", spatialBlend, 0.0f, 1.0f);
        r.FloatRange("minDistance", minDistance, 0.0f, 100000.0f);
        r.FloatRange("maxDistance", maxDistance, 0.001f, 100000.0f);
        r.FloatRange("rolloffFactor", rolloffFactor, 0.01f, 8.0f);
        r.BeginField("airAbsorption", "airAbsorption");
        r.FloatRange("airAbsorption", airAbsorption, 0.0f, 1.0f);
        r.Tooltip("How much high frequency is absorbed with distance (0 = unprocessed)");
        r.EndField();
        r.BeginField("dopplerLevel", "dopplerLevel");
        r.FloatRange("dopplerLevel", dopplerLevel, 0.0f, 1.0f);
        r.Tooltip("Pitch shift from relative velocity (0 = off, 1 = physically accurate)");
        r.EndField();
        r.FloatRange("lowPassCutoff", lowPassCutoff, 0.0f, 1.0f);
        r.BeginField("priority", "priority");
        r.Field("priority", priority);
        r.Tooltip("When the simultaneous voice limit is reached, the quietest voices are dropped first");
        r.EndField();
    }
};

}
