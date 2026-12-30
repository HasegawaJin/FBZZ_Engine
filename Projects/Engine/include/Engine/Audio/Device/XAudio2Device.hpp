/// @file    XAudio2Device.hpp
/// @brief   XAudio2 を使った IAudioDevice 実装。
/// @author  Hasegawa Jin
/// @date    2025-01-01
#pragma once
#include <Engine/Api.hpp>
#include "IAudioDevice.hpp"
#include <xaudio2.h>
#include <wrl/client.h>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>
#include <memory>

namespace fbzz::audio
{
class XAudio2PassGate;
class XAudio2Stream;

/// @note COM / XAudio2 の寿命管理をこのクラスに閉じ込め、上位は IAudioDevice だけを見る。
/// @note 終了済み voice は PurgeFinishedVoices で回収する。
class XAudio2Device : public IAudioDevice
{
public:
    FBZZ_ENGINE_API XAudio2Device();
    FBZZ_ENGINE_API ~XAudio2Device() override;
    FBZZ_ENGINE_API bool Init()     override;
    FBZZ_ENGINE_API void Shutdown() override;

    FBZZ_ENGINE_API bool RebuildBuses(const BusDesc* descs, size_t count) override;
    FBZZ_ENGINE_API void SetBusVolume(BusIndex bus, float volume) override;
    FBZZ_ENGINE_API void SetBusLowPass(BusIndex bus, float normalizedCutoff) override;
    FBZZ_ENGINE_API void SetBusReverb(BusIndex bus, float wet,
                      float decaySeconds, float highFrequencyRatio) override;

    [[nodiscard]] FBZZ_ENGINE_API uint32_t PlayBuffer(
        const void* pcmData, size_t bytes,
        const WaveFormat& fmt, bool loop, BusIndex bus) override;
    [[nodiscard]] FBZZ_ENGINE_API uint32_t PlayStream(const std::string& path, bool loop, BusIndex bus) override;

    FBZZ_ENGINE_API void StopBuffer(uint32_t voiceId)             override;
    FBZZ_ENGINE_API void PauseBuffer(uint32_t voiceId)            override;
    FBZZ_ENGINE_API void ResumeBuffer(uint32_t voiceId)           override;
    FBZZ_ENGINE_API void SetVolume(uint32_t voiceId, float volume) override;
    FBZZ_ENGINE_API void SetPitch(uint32_t voiceId, float pitch) override;
    FBZZ_ENGINE_API void SetPan(uint32_t voiceId, float pan) override;
    FBZZ_ENGINE_API void SetSend(uint32_t voiceId, BusIndex bus, float level) override;
    FBZZ_ENGINE_API void SetLowPass(uint32_t voiceId, float normalizedCutoff) override;
    [[nodiscard]] FBZZ_ENGINE_API bool IsPlaying(uint32_t voiceId) const override;
    FBZZ_ENGINE_API void PruneFinishedVoices() override;

private:
    /// @note 鳴り終わった voice を «畳まずに» プールへ戻すための鍵。
    /// @note 送り先 (バス) は CreateSourceVoice の引数で、後から変えるには SetOutputVoices というオーディオ処理の合間を待つ呼び出しが要るため、«同じバス宛» だけを再利用する。
    struct VoiceKey
    {
        uint16_t       channels      = 0; ///< チャンネル数。
        uint32_t       sampleRate    = 0; ///< サンプルレート [Hz]。
        uint16_t       bitsPerSample = 0; ///< 1 サンプルあたりのビット数。
        IXAudio2Voice* destination   = nullptr; ///< 出力先の voice (バスまたはマスター)。

        bool operator==(const VoiceKey& rhs) const
        {
            return channels == rhs.channels && sampleRate == rhs.sampleRate
                && bitsPerSample == rhs.bitsPerSample && destination == rhs.destination;
        }
    };
    struct VoiceKeyHash
    {
        std::size_t operator()(const VoiceKey& key) const noexcept
        {
            std::size_t hash = key.sampleRate;
            hash = hash * 131u + key.channels;
            hash = hash * 131u + key.bitsPerSample;
            hash = hash * 131u + std::hash<IXAudio2Voice*>{}(key.destination);
            return hash;
        }
    };

    struct VoiceEntry
    {
        IXAudio2SourceVoice* voice    = nullptr; ///< 再生に使う XAudio2 のソース voice。
        bool                 loop     = false; ///< true ならループ再生。
        uint16_t             channels = 0; ///< 音源のチャンネル数。
        IXAudio2Voice*       destination = nullptr; ///< パンの出力行列はこの voice の実際の送り先に対して設定する。バス導入後もマスターへ書くと送り先が違うため何も起きない。
        uint32_t             destinationChannels = 0; ///< destination の入力チャンネル数。
        VoiceKey             key{}; ///< 鳴り終わったときにどのプールへ返すか。
        IXAudio2Voice*       sendDestination = nullptr; ///< リバーブなどの送り先の voice。送らなければ null。
        float sendLevel = 0.0f; ///< sendDestination へ送る量 (0..1)。
        float pan = 0.0f; ///< 左右の定位 (-1 で左、1 で右)。
        std::vector<float> mainMatrix; ///< 主出力 (destination) への出力行列。channels × destinationChannels。
        std::vector<float> sendMatrix; ///< 送り先への出力行列。
        std::unique_ptr<XAudio2Stream> stream; ///< ストリーミング再生のときの供給元。通常再生なら null。
    };

    /// @note 鳴り終わった・止めた voice をプールへ戻す (溢れていれば畳む)。
    /// @note 音声スレッドの処理中なら、その回が終わるまで待つ。戻った後、voice は渡された PCM を読まない。
    FBZZ_ENGINE_API void RecycleVoice(const VoiceEntry& entry);
    FBZZ_ENGINE_API void ApplyOutputMatrices(VoiceEntry& entry);
    /// @note 同じ形式・同じ送り先の voice をプールから取る。無ければ nullptr。
    [[nodiscard]] FBZZ_ENGINE_API IXAudio2SourceVoice* TakePooledVoice(const VoiceKey& key);

    FBZZ_ENGINE_API void PurgeFinishedVoices();
    /// @brief voice が鳴り終わった (または stream が失敗した) か。状態は変えない。
    [[nodiscard]] static bool IsVoiceFinished(const VoiceEntry& entry);
    FBZZ_ENGINE_API void DestroyAllSourceVoices();
    FBZZ_ENGINE_API void DestroyBuses();
    [[nodiscard]] FBZZ_ENGINE_API IXAudio2Voice* BusVoice(BusIndex bus) const;

    std::unique_ptr<XAudio2PassGate> m_passGate; ///< 音声スレッドの処理の合間を待つための通知先。登録先の m_xaudio2 より先に宣言し、後に破棄する。
    Microsoft::WRL::ComPtr<IXAudio2> m_xaudio2; ///< XAudio2 のエンジン。
    IXAudio2MasteringVoice*          m_masterVoice = nullptr; ///< マスタリング voice。
    uint32_t                         m_masterChannels   = 0; ///< マスターの出力チャンネル数。
    uint32_t                         m_masterSampleRate = 0; ///< マスターの出力サンプルレート [Hz]。
    bool                             m_comInitialized = false; ///< CoInitializeEx 成功時だけ CoUninitialize を対にし、初期化途中の失敗でも安全に後始末する。

    /// @note 1 本のバス。effect スロット 0 が残響で、持たないバスでは hasReverb が false。
    struct BusEntry
    {
        IXAudio2SubmixVoice* voice         = nullptr; ///< バスのサブミックス voice。
        bool                 hasReverb     = false; ///< リバーブの効果を持つか。
        bool                 reverbEnabled = false; ///< リバーブが有効か。
    };

    std::vector<BusEntry> m_buses; ///< 添字は BusIndex。先頭が Master。

    uint32_t                                 m_nextId = 1; ///< 次に割り当てる voice ID。
    std::unordered_map<uint32_t, VoiceEntry> m_voices; ///< voice ID から再生中の voice への対応。

    static constexpr std::size_t kMaxPooledPerKey = 16; ///< 1 鍵あたりの上限。«同じ音が同時に何本鳴るか» で足りる。
    std::unordered_map<VoiceKey, std::vector<IXAudio2SourceVoice*>, VoiceKeyHash> m_voicePool; ///< 鳴り終わった voice の置き場。形式と送り先が同じものだけを積む。
};

} // namespace fbzz::audio
