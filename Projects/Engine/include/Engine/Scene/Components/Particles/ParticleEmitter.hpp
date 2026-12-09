/// @file    ParticleEmitter.hpp
/// @brief   パーティクルエミッター Component。設定は ParticleEmitterSettings.hpp、実行時状態は ParticleRuntime.hpp。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterSettings.hpp>
#include <Engine/Scene/Components/Particles/ParticleRuntime.hpp>
#include <cstdint>

namespace fbzz::scene {

/// @brief runtimeGradient を作り直す。入力が変わっていなければ何もしないので、どこから呼んでもよい。
/// @note 黒体モードでは各キーの時刻で温度カーブを引き、色温度 → リニア RGB → sRGB で
/// @note 格納する。キーは常にsRGBで、colorSpaceは格納空間ではなくキー間の補間空間を選ぶ。
/// @note CPUとGPUは同じタグで補間し、描画色を最後にリニアへ戻す。
/// @note 自由関数にしたのは、焼き込みが settings→runtime の純粋な変換で済むため。実体を持たない
/// @note VFX グラフのノードでも、Inspector が焼き込み後の色を出せる。
FBZZ_ENGINE_API void RefreshParticleRuntimeGradient(const ParticleEmitterSettings& settings, ParticleRuntime& runtime);

/// @brief パーティクルを放出するエミッターのコンポーネント。
struct ParticleEmitter {
    ParticleEmitterSettings settings; ///< オーサリング設定。VFXGraphNode などが持つ塊と同じ型。
    ParticleRuntime runtime; ///< 実行中にしか意味を持たない状態。シーンにも .particle にも保存しない。

    /// @brief 設定のグラデーションから実行時の参照値を作り直す。
    void RefreshRuntimeGradient() { RefreshParticleRuntimeGradient(settings, runtime); }

    /// @brief 実効プレビュー速度。エディターからの書き込みが 2 フレーム以上途絶えていたら 1.0 に戻す。
    /// @note ゲーム実行時 (エディターなし) は書き込みが存在しないため常に 1.0 になり、影響しない。
    FBZZ_ENGINE_API float GetEditorTimeScale(uint64_t currentFrame) const;

    /// @brief 再生状態と粒子を先頭へ巻き戻す。Inspector / VFX Editor の Restart とスクラブ前処理が共用する。
    /// @note リセットすべきランタイム状態が多く、呼び出し側ごとに列挙すると漏れが出るため一箇所に集約する。
    FBZZ_ENGINE_API void ResetPlayback();

    /// @brief Inspector / Script / Operator が共有する再生制御。
    /// @note UI と ScriptProxy がそれぞれランタイム状態を列挙すると、Clear や Restart の
    /// @note 対象漏れが経路ごとに発生する。エミッター自身に責務を集め、AI も同じ挙動を使う。
    FBZZ_ENGINE_API void Play(bool restart = false);

    /// @brief 放出を一時停止する。粒子は残る。
    void Pause() { settings.playing = false; }

    /// @brief 放出を止める。
    /// @param[in] clear true なら既存の粒子も消す。
    FBZZ_ENGINE_API void Stop(bool clear = false);

    /// @note 生成要求は設定済みプール容量まで受け付ける。超過分はそのフレームで破棄する。
    FBZZ_ENGINE_API void Burst(int count);

    /// @brief 生存しているパーティクルをすべて消す。
    FBZZ_ENGINE_API void ClearParticles();

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Particle Emitter"; }

    /// @brief 設定へ転送する。保存対象は settings の中身と一致するので、正本は 1 つで済む。
    void Reflect(IReflector& r)
    {
        const uint32_t seedBefore = settings.randomSeed;
        settings.Reflect(r);
        // 種を編集したら乱数列も追従させる。Reflect は Inspector / AI バスの入口なので、
        // ここで揃えないと「種を変えたのに絵が変わらない」になる。
        if (settings.randomSeed != seedBefore) {
            runtime.randomState = settings.randomSeed;
        }
    }
};

}
