/// @file    SystemContext.hpp
/// @brief   SceneManager から Scheduler を経由して各 System に渡す実行コンテキスト。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <cstdint>

namespace fbzz::scene    { class Scene; }
namespace fbzz::physics  { class World; }
namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::audio    { class AudioManager; }

namespace fbzz {

struct SystemContext {
    scene::Scene&               scene; ///< 更新対象のシーン。
    physics::World&             world; ///< 物理ワールド。
    renderer::ResourceManager*  resources;    ///< Update と LateUpdate で利用できる。リソース所有元が無ければ null。
    audio::AudioManager*        audioManager; ///< SetAudioManager で設定するまで null
    float                       dt; ///< このフレームの経過時間 [s]。
    float                       fixedDt;      ///< 固定ステップの実行中に Scheduler が設定する秒数。
    bool                        simulating; ///< シミュレーション中か。false なら停止中。
    bool                        playing = false; ///< Pause 中も Play セッションと Script のライフサイクルは続く。simulating だけが false になる。
    float                       interpolationAlpha = 0.0f; ///< 固定ステップ間の描画補間係数 [0, 1]
    /// @name フレーム時間 (ホストが毎フレーム 1 度だけ Time から写す。System は Time を直接読まない)
    /// @{
    uint64_t                    frameCount = 0;         ///< 起動からのフレーム数。フレーム開始時点の Time::frameCount と等しい。1 フレーム 1 回の実行ガードに使う。
    float                       time = 0.0f;            ///< TimeScale 適用済みの累積秒。フレーム開始時点の Time::time と等しい。
    float                       deltaTime = 0.0f;       ///< TimeScale 適用済みのフレーム秒。フレーム開始時点の Time::deltaTime と等しい。dt はホストが渡す別値で、これとは一致しない場合がある。
    float                       unscaledDeltaTime = 0.0f; ///< TimeScale 未適用のフレーム秒。フレーム開始時点の Time::unscaledDeltaTime と等しい。
    /// @}
};

} // namespace fbzz
