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
    /// @brief ハンドルが合成済みクリップを指すか返す。
    [[nodiscard]] bool IsValid() const { return id != 0; }
};

/// @brief 所有 Script と音源の寿命が有効な間だけ操作できるループ音のハンドル。
class AudioLoop {
public:
    /// @brief ループ音の所有者と音源がまだ有効か返す。
    [[nodiscard]] FBZZ_ENGINE_API bool IsValid() const;
private:
    EntityID m_source = EntityID::INVALID; ///< 再生を開始したシーンオブジェクトの Entity ID。
    std::weak_ptr<audio::VoiceLifetime> m_lifetime; ///< 再生中か確認する音声の生存状態への弱参照。
    const Script* m_owner = nullptr; ///< このハンドルを発行した Script を照合する非所有参照。
    friend struct ScriptAudioProxy;
};

/// @brief ループ音を作るときの音量バスと距離減衰の設定。
struct AudioLoopSettings {
    std::string label = "Loop"; ///< 生成するループ音声を識別する表示名。
    std::string bus = "SE"; ///< 生成する音声を送るミキサーバス名。
    float spatialBlend = 1.0f; ///< 非空間音声と 3D 音声を混ぜる係数。
    float minDistance = 2.0f; ///< 3D 音声の距離減衰が始まる距離 [m]。
    float maxDistance = 22.0f; ///< 3D 音声の距離減衰を評価する最遠距離 [m]。
};

/// @brief Script から音声再生と手続き効果音の生成を行うショートハンド。
struct ScriptAudioProxy {
    Script* script = nullptr; ///< 音声操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief 独立したループ音を開始・更新する。同一クリップの更新では再生位置を戻さない。
    /// @param[in,out] loop 対象のループ音のハンドル。
    /// @param[in] clipPath クリップのパス。
    /// @param[in] volume 音量。
    /// @param[in] pitch ピッチ倍率。
    /// @param[in] settings 生成時の設定。
    /// @return 更新・開始できたら true。
    /// @note 主 AudioSource は不要。音源は所有 GameObject に追従し、名前で共有しない。
    /// @note 空パス・volume <= 0.001 は停止。非有限値・別所有者のハンドルは false、変更なし。
    /// @note Script の無効化・破棄・再読み込みで失効する。再有効化後は新たに要求する。
    [[nodiscard]] FBZZ_ENGINE_API bool UpdateLoop(AudioLoop& loop, std::string_view clipPath, float volume,
                                  float pitch = 1.0f, const AudioLoopSettings& settings = {}) const;
    /// @brief 独立したループ音をクリップ参照で開始・更新する。
    /// @param[in,out] loop 対象のループ音のハンドル。
    /// @param[in] clip クリップの参照。
    /// @param[in] volume 音量。
    /// @param[in] pitch ピッチ倍率。
    /// @param[in] settings 生成時の設定。
    /// @return 更新・開始できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool UpdateLoop(AudioLoop& loop, const AudioClipRef& clip, float volume,
                                  float pitch = 1.0f, const AudioLoopSettings& settings = {}) const;
    /// @brief ループ音を止める。
    /// @param[in] loop 対象のループ音のハンドル。
    /// @return 停止を要求できたら true。
    /// @note 停止したハンドルは同じ所有者から再利用できる。停止要求は次の AudioSystem 更新で反映する。
    FBZZ_ENGINE_API bool StopLoop(const AudioLoop& loop) const;
    /// @brief ループ音の音源を手放す。
    /// @param[in,out] loop 対象のループ音のハンドル。
    /// @note 再利用しない音源を手放す。古いハンドルのコピーも失効する。
    FBZZ_ENGINE_API void ReleaseLoop(AudioLoop& loop) const;

    /// @brief クリップを再生せずに同期読み込みする。
    /// @param[in] clipPath 読み込むクリップのパス。
    /// @return 読み込めたら true。
    /// @note  再生せず同期読み込みする。AudioSource 不要、voice 枠を消費しない。
    /// @note  パス由来の PCM は AudioManager 終了まで保持。失敗は false とログで通知する。
    /// @note  メインスレッド専用。読み込み対象とタイミングは呼び出し側が決める。
    [[nodiscard]] FBZZ_ENGINE_API bool Preload(std::string_view clipPath) const;
    /// @brief クリップ参照を再生せずに読み込む。
    /// @param[in] clip クリップの参照。
    /// @return 読み込めたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool Preload(const AudioClipRef& clip) const;

    /// @name クリップ再生 (自 GameObject の AudioSource 経由)

    /// @brief 自 GameObject の AudioSource を先頭から再生する。
    /// @note  AudioSource が付いていない GameObject では、これらは何もせず
    /// @note  Console へ一度だけ警告を出す (無言で鳴らないのを防ぐため)。
    /// @{
    /// @note  Inspector で設定済みの clipPath を先頭から鳴らす。
    /// @note  「シーンでオーサリングし、スクリプトはきっかけだけ与える」用。
    FBZZ_ENGINE_API void Play() const;
    /// @brief 指定クリップを自 GameObject の AudioSource で再生する。
    /// @param[in] clipPath クリップのパス。
    FBZZ_ENGINE_API void Play(std::string_view clipPath) const;
    /// @brief 指定クリップ参照を自 GameObject の AudioSource で再生する。
    /// @param[in] clip クリップの参照。
    FBZZ_ENGINE_API void Play(const AudioClipRef& clip) const;
    /// @brief 自 GameObject の AudioSource を停止する。
    FBZZ_ENGINE_API void Stop() const;
    /// @brief 再生位置を保ったまま一時停止する。
    /// @note  再生位置を保ったまま止める。Resume() で続きから鳴る。
    FBZZ_ENGINE_API void Pause() const;
    /// @brief 一時停止した音を続きから再開する。
    /// @note  Pause() した音を続きから再開する。停止中・未再生なら何もしない。
    FBZZ_ENGINE_API void Resume() const;
    /// @brief AudioSource の音量を設定する。
    /// @param[in] v 音量。
    FBZZ_ENGINE_API void SetVolume(float v) const;
    /// @brief AudioSource のループ再生を設定する。
    /// @param[in] loop true ならループする。
    FBZZ_ENGINE_API void SetLoop(bool loop) const;

    /// @brief AudioSource が再生中か返す。
    FBZZ_ENGINE_API bool  IsPlaying() const;
    /// @brief AudioSource の音量を返す。
    FBZZ_ENGINE_API float GetVolume() const;
    /// @brief AudioSource のピッチを設定する。
    /// @param[in] pitch ピッチ倍率。
    FBZZ_ENGINE_API void  SetPitch(float pitch) const;
    /// @brief AudioSource のピッチを返す。
    FBZZ_ENGINE_API float GetPitch() const;
    /// @brief AudioSource がループ再生か返す。
    FBZZ_ENGINE_API bool  GetLoop() const;
    /// @brief AudioSource が一時停止中か返す。
    /// @note  Pause() 中は IsPlaying() が false になるため、「止めた」と「一時停止した」の
    /// @note  区別が要る側 (ポーズ解除で鳴らし直すか、Resume するか) はこちらも見る。
    FBZZ_ENGINE_API bool  IsPaused() const;
    /// @brief 2D と 3D の混合係数を設定する。
    /// @param[in] blend 0 で 2D、1 で 3D。
    FBZZ_ENGINE_API void  SetSpatialBlend(float blend) const;
    /// @brief 2D と 3D の混合係数を返す。
    FBZZ_ENGINE_API float GetSpatialBlend() const;
    /// @brief 3D 音声の距離減衰を設定する。
    /// @param[in] minDistance 減衰が始まる距離 [m]。
    /// @param[in] maxDistance 減衰を評価する最遠距離 [m]。
    /// @param[in] rolloff 減衰の強さ。
    FBZZ_ENGINE_API void  Set3DDistances(float minDistance, float maxDistance, float rolloff = 1.0f) const;
    /// @brief クリップを主 voice に重ねて 1 度だけ鳴らす。
    /// @param[in] clipPath クリップのパス。
    /// @note  主 voice を止めずに 1 度だけ重ねて鳴らす。同じフレームに何度呼んでも
    /// @note  すべて鳴る (被弾が同時多発しても取りこぼさない)。
    /// @param[in] volumeScale AudioSource の volume に掛ける倍率。強弱を付ける用。
    FBZZ_ENGINE_API void  PlayOneShot(std::string_view clipPath, float volumeScale = 1.0f) const;
    /// @brief クリップ参照を主 voice に重ねて 1 度だけ鳴らす。
    /// @param[in] clip クリップの参照。
    /// @param[in] volumeScale AudioSource の volume に掛ける倍率。
    FBZZ_ENGINE_API void  PlayOneShot(const AudioClipRef& clip, float volumeScale = 1.0f) const;
    /// @}

    /// @brief 指定位置でクリップを 1 度だけ鳴らす。
    /// @param[in] clipPath クリップのパス。
    /// @param[in] position ワールド座標 [m]。
    /// @param[in] volume 音量。
    /// @name 位置を指定した使い捨て再生
    /// @note  AudioSource を持たないオブジェクトの音や、発生源が既に消えている音
    /// @note  (弾着・撃破) 向け。距離減衰とパンは呼び出し時点の Listener を基準に
    /// @note  一度だけ計算して焼き込む。鳴っている間に音像は動かない。
    /// @{
    FBZZ_ENGINE_API void PlayAtPoint(std::string_view clipPath, const math::Vector3& position,
                     float volume = 1.0f) const;
    /// @brief 指定位置でクリップ参照を 1 度だけ鳴らす。
    /// @param[in] clip クリップの参照。
    /// @param[in] position ワールド座標 [m]。
    /// @param[in] volume 音量。
    FBZZ_ENGINE_API void PlayAtPoint(const AudioClipRef& clip, const math::Vector3& position,
                     float volume = 1.0f) const;
    /// @brief 指定位置で合成済みクリップを 1 度だけ鳴らす。
    /// @param[in] clip 合成済みクリップ。
    /// @param[in] position ワールド座標 [m]。
    /// @param[in] volume 音量。
    FBZZ_ENGINE_API void PlayClipAtPoint(SynthClip clip, const math::Vector3& position,
                         float volume = 1.0f) const;
    /// @}

    /// @brief 背景音楽をクリップのパスで再生する。
    /// @param[in] clipPath クリップのパス。
    /// @param[in] loop true ならループする。
    /// @name 背景音楽
    /// @note  常に 1 本だけ鳴る専用スロット。AudioSource を経由しないので
    /// @note  シーンにオブジェクトを置かなくても切り替えられる。
    /// @{
    /// @param[in] fadeSeconds 0 より大きいと、鳴っていた曲を消しながら新しい曲を
    /// @note         立ち上げる (クロスフェード)。場面転換で音が途切れない。
    FBZZ_ENGINE_API void PlayBGM(std::string_view clipPath, bool loop = true, float fadeSeconds = 0.0f) const;
    /// @brief 背景音楽をクリップ参照で再生する。
    /// @param[in] clip クリップの参照。
    /// @param[in] loop true ならループする。
    /// @param[in] fadeSeconds クロスフェードの秒数 [s]。
    FBZZ_ENGINE_API void PlayBGM(const AudioClipRef& clip, bool loop = true, float fadeSeconds = 0.0f) const;
    /// @brief 背景音楽を止める。
    /// @param[in] fadeSeconds フェードアウトの秒数 [s]。
    FBZZ_ENGINE_API void StopBGM(float fadeSeconds = 0.0f) const;
    /// @brief 背景音楽が再生中か返す。
    [[nodiscard]] FBZZ_ENGINE_API bool IsBGMPlaying() const;
    /// @}

    /// @brief 主 voice のゲインを指定値へ向けてフェードさせる。
    /// @param[in] gain 目標のゲイン。
    /// @param[in] seconds フェードの秒数 [s]。
    /// @name フェード (自 GameObject の主 voice)
    /// @note  環境音のループを場面に合わせて出し入れする用。AudioSource の volume とは
    /// @note  別枠で掛かるので、距離減衰や遮蔽の計算と喧嘩しない。
    /// @{
    FBZZ_ENGINE_API void FadeTo(float gain, float seconds) const;
    /// @brief 主 voice をフェードアウトして停止する。
    /// @param[in] seconds フェードの秒数 [s]。
    /// @note  フェードし切ったところで停止する。呼んだ時点で IsPlaying() は false になる。
    FBZZ_ENGINE_API void FadeOutAndStop(float seconds) const;
    /// @}

    /// @brief プリセットの合成パラメーターを作る。
    /// @param[in] preset プリセット。
    /// @param[in] seed 0 以外なら派生を返すシード。
    /// @name 手続き効果音
    /// @{
    /// @note  プリセットの基準パラメーター。seed が 0 以外なら派生を返す。
    [[nodiscard]] FBZZ_ENGINE_API audio::SynthSpec MakeSpec(audio::SynthPreset preset, uint32_t seed = 0) const;
    /// @brief 合成パラメーターを揺らした派生を作る。
    /// @param[in] base 元の合成パラメーター。
    /// @param[in] amount 揺らす割合 (0-1)。
    /// @param[in] seed 乱数のシード。
    /// @note  base を ±amount の割合で揺らした派生。amount は 0-1。
    [[nodiscard]] FBZZ_ENGINE_API audio::SynthSpec MutateSpec(const audio::SynthSpec& base,
                                              float amount, uint32_t seed) const;
    /// @brief .synth アセットから合成パラメーターを読む。
    /// @param[in] synthAsset .synth アセットの参照。
    /// @param[out] out 読み込んだ合成パラメーター。
    /// @note  .synth アセットのパラメーターを可変コピーとして取り出す。
    /// @return 読めなければ false。out は変更しない。
    [[nodiscard]] FBZZ_ENGINE_API bool LoadSpec(const AudioClipRef& synthAsset, audio::SynthSpec& out) const;
    /// @brief パス指定で .synth アセットから合成パラメーターを読む。
    /// @param[in] synthAssetPath .synth アセットのパス。
    /// @param[out] out 読み込んだ合成パラメーター。
    [[nodiscard]] FBZZ_ENGINE_API bool LoadSpec(std::string_view synthAssetPath, audio::SynthSpec& out) const;

    /// @brief 合成パラメーターからクリップを合成する。
    /// @param[in] spec 合成パラメーター。
    /// @note  spec を合成してハンドルを得る。同じ spec は同じハンドルを返すので、
    /// @note  繰り返し鳴らす音は OnStart で 1 度作って使い回す。
    [[nodiscard]] FBZZ_ENGINE_API SynthClip Synthesize(const audio::SynthSpec& spec) const;
    /// @brief プリセットからクリップを合成する。
    /// @param[in] preset プリセット。
    /// @param[in] seed 派生のシード。
    [[nodiscard]] FBZZ_ENGINE_API SynthClip Synthesize(audio::SynthPreset preset, uint32_t seed = 0) const;
    /// @brief 合成済みクリップを手放す。
    /// @param[in] clip 手放すクリップ。
    /// @note  不要になったハンドルを手放す。呼ばなくても Play 終了時にまとめて解放される。
    FBZZ_ENGINE_API void ReleaseClip(SynthClip clip) const;

    /// @brief 合成済みクリップを自 GameObject の AudioSource で鳴らす。
    /// @param[in] clip 合成済みクリップ。
    /// @note  生成済みクリップを自 GameObject の AudioSource で鳴らす (3D 減衰・遮蔽が効く)。
    FBZZ_ENGINE_API void PlayClip(SynthClip clip) const;
    /// @brief 合成済みクリップを主 voice として鳴らす。
    /// @param[in] clip 合成済みクリップ。
    /// @note  主 voice として鳴らす。AudioSource の loop 設定に従う。
    FBZZ_ENGINE_API void PlayClipAsSource(SynthClip clip) const;

    /// @brief 合成パラメーターから合成して 1 度だけ鳴らす。
    /// @param[in] spec 合成パラメーター。
    /// @note  合成して即座に 1 度だけ鳴らす。使い捨ての音向け。
    FBZZ_ENGINE_API void PlaySynth(const audio::SynthSpec& spec) const;
    /// @brief プリセットから合成して 1 度だけ鳴らす。
    /// @param[in] preset プリセット。
    /// @param[in] seed 派生のシード。
    FBZZ_ENGINE_API void PlaySynth(audio::SynthPreset preset, uint32_t seed = 0) const;

    /// @brief 合成パラメーターから合成して 2D で鳴らす。
    /// @param[in] spec 合成パラメーター。
    /// @param[in] bus 出力先のバス名。
    /// @note  Listener に依存しない 2D 再生。AudioSource を持たない UI やシステム音向け。
    FBZZ_ENGINE_API void PlaySynth2D(const audio::SynthSpec& spec, std::string_view bus = "UI") const;
    /// @brief 合成済みクリップを 2D で鳴らす。
    /// @param[in] clip 合成済みクリップ。
    /// @param[in] bus 出力先のバス名。
    FBZZ_ENGINE_API void PlayClip2D(SynthClip clip, std::string_view bus = "UI") const;
    /// @}

    /// @brief AudioSource の出力先バスを設定する。
    /// @param[in] bus バス名。
    /// @name ミキサーバス
    /// @note  バス名は Project Settings > Audio で定義したもの。未知の名前は Master へ落ちる。
    /// @{
    /// @note  自 GameObject の AudioSource の出力先を変える。
    FBZZ_ENGINE_API void  SetBus(std::string_view bus) const;
    /// @brief AudioSource の出力先バス名を返す。
    [[nodiscard]] FBZZ_ENGINE_API std::string_view GetBus() const;
    /// @brief バスの音量を設定する。
    /// @param[in] bus バス名。
    /// @param[in] volume 音量。
    FBZZ_ENGINE_API void  SetBusVolume(std::string_view bus, float volume) const;
    /// @brief バスの音量を返す。
    /// @param[in] bus バス名。
    [[nodiscard]] FBZZ_ENGINE_API float GetBusVolume(std::string_view bus) const;
    /// @brief バス全体に低域通過を掛ける。
    /// @param[in] bus バス名。
    /// @param[in] normalizedCutoff カットオフの正規化値。
    /// @note  バス全体に低域通過を掛ける (0-1、1 で無加工)。水中や気絶の表現に使う。
    FBZZ_ENGINE_API void  SetBusLowPass(std::string_view bus, float normalizedCutoff) const;
    /// @}
};

} // namespace fbzz::scene
