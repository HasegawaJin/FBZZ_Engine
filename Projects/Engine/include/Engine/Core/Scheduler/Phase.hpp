/// @file    Phase.hpp
/// @brief   フレーム内実行フェーズ定義と固定ステップ設定。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <cstdint>

namespace fbzz {

enum class Phase : uint8_t {
    PreScript   = 0,   ///< Editor 専用。変換のプレビューに続けて NavMesh を生成する。
    Script,            ///< スクリプトを更新する ScriptSystem。
    PrePhysics,        ///< TransformSystem (Physics 前同期)
    Physics,           ///< PhysicsSystem (固定ステップ)
    PostPhysics,       ///< TransformSystem (Physics 書き戻し)
    Navigation,        ///< NavMesh のセンサー、巡回、移動の順に更新する。
    LateScript,        ///< スクリプトの後段更新を行う LateScriptSystem。
    Cleanup,           ///< 寿命を更新してから破棄要求を処理する。
    LateUpdate,        ///< 変換、アニメーション、IK を更新する。
    Count
};

enum class RunMode : uint8_t {
    Always,      ///< エディタ停止中・シミュレーション中どちらでも実行
    SimOnly,     ///< シミュレーション中のみ
    EditorOnly,  ///< エディタ停止中のみ
};

struct PhaseConfig {
    bool  fixedStep  = false; ///< true なら固定ステップで実行する。
    int   hz         = 60; ///< 固定ステップの頻度 [Hz]。
    float maxCatchUp = 8.0f;   ///< fixedDt × maxCatchUp が accumulator 上限
};

} // namespace fbzz
