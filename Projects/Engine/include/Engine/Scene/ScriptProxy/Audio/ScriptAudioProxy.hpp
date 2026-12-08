/// @file    ScriptAudioProxy.hpp
/// @brief   Script から音声再生と手続き効果音の生成を行うショートハンド。
/// @author  Hasegawa Jin
/// @date    2025-01-01

/// @note 手続き生成はパラメーターから PCM を合成するので、素材を用意せずに
/// @note        Mutate だけで「毎回わずかに違う」音を作れる。.synth を基準にスクリプトで
/// @note        揺らすのが基本の使い方。詳細は Docs/design/audio-system.md。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Audio/Synthesis/SynthSpec.hpp>
#include <Engine/Reflection/References/ScriptAssetRef.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <memory>
#include <cstdint>
#include <string>
#include <string_view>

namespace fbzz::audio { struct VoiceLifetime; }

namespace fbzz::scene {

class Script;

/// @note  実行時に合成したクリップのハンドル。

/// @note  Play を抜けると無効になる。Play→Stop では合成済み PCM をまとめて捨てるため、
/// @note  メンバーに持ち越さず OnStart で作り直すこと。
/// @note Play の終わりでスクリプト DLL ごと作り直されるため、持ち越すとハンドルの
/// @note        持ち主が消えて誰も解放できなくなる。
struct SynthClip {
    uint32_t id = 0; ///< 音声操作で照合する再生ハンドルの識別番号。
    [[nodiscard]] bool IsValid() const { return id != 0; }
};

/// @brief 所有 Script と音源の寿命が有効な間だけ操作できるループ音のハンドル。
class AudioLoop {
public:
    [[nodiscard]] FBZZ_ENGINE_API bool IsValid() const;
private:
    EntityID m_source = EntityID::INVALID; ///< 再生を開始したシーンオブジェクトの Entity ID。
    std::weak_ptr<audio::VoiceLifetime> m_lifetime; ///< 再生中か確認する音声の生存状態への弱参照。
    const Script* m_owner = nullptr; ///< このハンドルを発行した Script を照合する非所有参照。
    friend struct ScriptAudioProxy;
};

struct AudioLoopSettings {
    std::string label = "Loop"; ///< 生成するループ音声を識別する表示名。
    std::string bus = "SE"; ///< 生成する音声を送るミキサーバス名。
    float spatialBlend = 1.0f; ///< 非空間音声と 3D 音声を混ぜる係数。
    float minDistance = 2.0f; ///< 3D 音声の距離減衰が始まる距離 [m]。
    float maxDistance = 22.0f; ///< 3D 音声の距離減衰を評価する最遠距離 [m]。
};

struct ScriptAudioProxy {
    Script* script = nullptr; ///< 音声操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief 独立したループ音を開始・更新する。同一クリップの更新では再生位置を戻さない。
    /// @note 主 AudioSource は不要。音源は所有 GameObject に追従し、名前で共有しない。
    /// @note 空パス・volume <= 0.001 は停止。非有限値・別所有者のハンドルは false、変更なし。
    /// @note Script の無効化・破棄・再読み込みで失効する。再有効化後は新たに要求する。
    [[nodiscard]] FBZZ_ENGINE_API bool UpdateLoop(AudioLoop& loop, std::string_view clipPath, float volume,
                                  float pitch = 1.0f, const AudioLoopSettings& settings = {}) const;
    [[nodiscard]] FBZZ_ENGINE_API bool UpdateLoop(AudioLoop& loop, const AudioClipRef& clip, float volume,
                                  float pitch = 1.0f, const AudioLoopSettings& settings = {}) const;
    /// @note 停止したハンドルは同じ所有者から再利用できる。停止要求は次の AudioSystem 更新で反映する。
    FBZZ_ENGINE_API bool StopLoop(const AudioLoop& loop) const;
    /// @note 再利用しない音源を手放す。古いハンドルのコピーも失効する。
    FBZZ_ENGINE_API void ReleaseLoop(AudioLoop& loop) const;

    /// @note  再生せず同期読み込みする。AudioSource 不要、voice 枠を消費しない。
    /// @note  パス由来の PCM は AudioManager 終了まで保持。失敗は false とログで通知する。
    /// @note  メインスレッド専用。読み込み対象とタイミングは呼び出し側が決める。
    [[nodiscard]] FBZZ_ENGINE_API bool Preload(std::string_view clipPath) const;
    [[nodiscard]] FBZZ_ENGINE_API bool Preload(const AudioClipRef& clip) const;

    /// @name クリップ再生 (自 GameObject の AudioSource 経由)

    /// @note  AudioSource が付いていない GameObject では、これらは何もせず
    /// @note  Console へ一度だけ警告を出す (無言で鳴らないのを防ぐため)。
    /// @{
    /// @note  Inspector で設定済みの clipPath を先頭から鳴らす。
    /// @note  「シーンでオーサリングし、スクリプトはきっかけだけ与える」用。
    FBZZ_ENGINE_API void Play() const;
    FBZZ_ENGINE_API void Play(std::string_view clipPath) const;
    FBZZ_ENGINE_API void Play(const AudioClipRef& clip) const;
    FBZZ_ENGINE_API void Stop() const;
    /// @note  再生位置を保ったまま止める。Resume() で続きから鳴る。
    FBZZ_ENGINE_API void Pause() const;
    /// @note  Pause() した音を続きから再開する。停止中・未再生なら何もしない。
    FBZZ_ENGINE_API void Resume() const;
    FBZZ_ENGINE_API void SetVolume(float v) const;
    FBZZ_ENGINE_API void SetLoop(bool loop) const;

    FBZZ_ENGINE_API bool  IsPlaying() const;
    FBZZ_ENGINE_API float GetVolume() const;
    FBZZ_ENGINE_API void  SetPitch(float pitch) const;
    FBZZ_ENGINE_API float GetPitch() const;
    FBZZ_ENGINE_API bool  GetLoop() const;
    /// @note  Pause() 中は IsPlaying() が false になるため、「止めた」と「一時停止した」の
    /// @note  区別が要る側 (ポーズ解除で鳴らし直すか、Resume するか) はこちらも見る。
    FBZZ_ENGINE_API bool  IsPaused() const;
    FBZZ_ENGINE_API void  SetSpatialBlend(float blend) const;
    FBZZ_ENGINE_API float GetSpatialBlend() const;
    FBZZ_ENGINE_API void  Set3DDistances(float minDistance, float maxDistance, float rolloff = 1.0f) const;
    /// @note  主 voice を止めずに 1 度だけ重ねて鳴らす。同じフレームに何度呼んでも
    /// @note  すべて鳴る (被弾が同時多発しても取りこぼさない)。
    /// @param[in] volumeScale AudioSource の volume に掛ける倍率。強弱を付ける用。
    FBZZ_ENGINE_API void  PlayOneShot(std::string_view clipPath, float volumeScale = 1.0f) const;
    FBZZ_ENGINE_API void  PlayOneShot(const AudioClipRef& clip, float volumeScale = 1.0f) const;
    /// @}

    /// @name 位置を指定した使い捨て再生
    /// @note  AudioSource を持たないオブジェクトの音や、発生源が既に消えている音
    /// @note  (弾着・撃破) 向け。距離減衰とパンは呼び出し時点の Listener を基準に
    /// @note  一度だけ計算して焼き込む。鳴っている間に音像は動かない。
    /// @{
    FBZZ_ENGINE_API void PlayAtPoint(std::string_view clipPath, const math::Vector3& position,
                     float volume = 1.0f) const;
    FBZZ_ENGINE_API void PlayAtPoint(const AudioClipRef& clip, const math::Vector3& position,
                     float volume = 1.0f) const;
    FBZZ_ENGINE_API void PlayClipAtPoint(SynthClip clip, const math::Vector3& position,
                         float volume = 1.0f) const;
    /// @}

    /// @name 背景音楽
    /// @note  常に 1 本だけ鳴る専用スロット。AudioSource を経由しないので
    /// @note  シーンにオブジェクトを置かなくても切り替えられる。
    /// @{
    /// @param[in] fadeSeconds 0 より大きいと、鳴っていた曲を消しながら新しい曲を
    /// @note         立ち上げる (クロスフェード)。場面転換で音が途切れない。
    FBZZ_ENGINE_API void PlayBGM(std::string_view clipPath, bool loop = true, float fadeSeconds = 0.0f) const;
    FBZZ_ENGINE_API void PlayBGM(const AudioClipRef& clip, bool loop = true, float fadeSeconds = 0.0f) const;
    FBZZ_ENGINE_API void StopBGM(float fadeSeconds = 0.0f) const;
    [[nodiscard]] FBZZ_ENGINE_API bool IsBGMPlaying() const;
    /// @}

    /// @name フェード (自 GameObject の主 voice)
    /// @note  環境音のループを場面に合わせて出し入れする用。AudioSource の volume とは
    /// @note  別枠で掛かるので、距離減衰や遮蔽の計算と喧嘩しない。
    /// @{
    FBZZ_ENGINE_API void FadeTo(float gain, float seconds) const;
    /// @note  フェードし切ったところで停止する。呼んだ時点で IsPlaying() は false になる。
    FBZZ_ENGINE_API void FadeOutAndStop(float seconds) const;
    /// @}

    /// @name 手続き効果音
    /// @{
    /// @note  プリセットの基準パラメーター。seed が 0 以外なら派生を返す。
    [[nodiscard]] FBZZ_ENGINE_API audio::SynthSpec MakeSpec(audio::SynthPreset preset, uint32_t seed = 0) const;
    /// @note  base を ±amount の割合で揺らした派生。amount は 0-1。
    [[nodiscard]] FBZZ_ENGINE_API audio::SynthSpec MutateSpec(const audio::SynthSpec& base,
                                              float amount, uint32_t seed) const;
    /// @note  .synth アセットのパラメーターを可変コピーとして取り出す。
    /// @return 読めなければ false。out は変更しない。
    [[nodiscard]] FBZZ_ENGINE_API bool LoadSpec(const AudioClipRef& synthAsset, audio::SynthSpec& out) const;
    [[nodiscard]] FBZZ_ENGINE_API bool LoadSpec(std::string_view synthAssetPath, audio::SynthSpec& out) const;

    /// @note  spec を合成してハンドルを得る。同じ spec は同じハンドルを返すので、
    /// @note  繰り返し鳴らす音は OnStart で 1 度作って使い回す。
    [[nodiscard]] FBZZ_ENGINE_API SynthClip Synthesize(const audio::SynthSpec& spec) const;
    [[nodiscard]] FBZZ_ENGINE_API SynthClip Synthesize(audio::SynthPreset preset, uint32_t seed = 0) const;
    /// @note  不要になったハンドルを手放す。呼ばなくても Play 終了時にまとめて解放される。
    FBZZ_ENGINE_API void ReleaseClip(SynthClip clip) const;

    /// @note  生成済みクリップを自 GameObject の AudioSource で鳴らす (3D 減衰・遮蔽が効く)。
    FBZZ_ENGINE_API void PlayClip(SynthClip clip) const;
    /// @note  主 voice として鳴らす。AudioSource の loop 設定に従う。
    FBZZ_ENGINE_API void PlayClipAsSource(SynthClip clip) const;

    /// @note  合成して即座に 1 度だけ鳴らす。使い捨ての音向け。
    FBZZ_ENGINE_API void PlaySynth(const audio::SynthSpec& spec) const;
    FBZZ_ENGINE_API void PlaySynth(audio::SynthPreset preset, uint32_t seed = 0) const;

    /// @note  Listener に依存しない 2D 再生。AudioSource を持たない UI やシステム音向け。
    FBZZ_ENGINE_API void PlaySynth2D(const audio::SynthSpec& spec, std::string_view bus = "UI") const;
    FBZZ_ENGINE_API void PlayClip2D(SynthClip clip, std::string_view bus = "UI") const;
    /// @}

    /// @name ミキサーバス
    /// @note  バス名は Project Settings > Audio で定義したもの。未知の名前は Master へ落ちる。
    /// @{
    /// @note  自 GameObject の AudioSource の出力先を変える。
    FBZZ_ENGINE_API void  SetBus(std::string_view bus) const;
    [[nodiscard]] FBZZ_ENGINE_API std::string_view GetBus() const;
    FBZZ_ENGINE_API void  SetBusVolume(std::string_view bus, float volume) const;
    [[nodiscard]] FBZZ_ENGINE_API float GetBusVolume(std::string_view bus) const;
    /// @note  バス全体に低域通過を掛ける (0-1、1 で無加工)。水中や気絶の表現に使う。
    FBZZ_ENGINE_API void  SetBusLowPass(std::string_view bus, float normalizedCutoff) const;
    /// @}
};

} // namespace fbzz::scene
