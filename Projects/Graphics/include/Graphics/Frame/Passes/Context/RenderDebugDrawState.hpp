/// @file    RenderDebugDrawState.hpp
/// @brief   ビュー 1 つぶんのデバッグ線描画の記録器を、描画パスの文脈へ持たせる。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>

namespace fbzz::renderer {

/// @brief ビューの持ち主 (RenderViewResources) が持つデバッグ線描画の記録器への借用。
/// @note 実体はビューごとにフレームをまたいで残る。バッチの容量を毎フレーム確保し直さないため、文脈では持たない。
/// @note デバッグパスは自分の Execute の中で BeginFrame〜Flush を完結させる。区間をパスの外へ持ち越さない。
/// @note ビューの組み立て時にスクリプトのギズモを記録する経路も、同じ実体の BeginCapture〜EndCapture を使う。
/// @note 補助ビューの文脈など、デバッグ描画を使わない文脈は null のまま。使う側 (デバッグパス) の文脈は組み立て側が必ず設定する。
struct RenderDebugDrawState {
    DebugDraw* debugDraw = nullptr; ///< このビューのデバッグ線・面の記録器。非所有。文脈より長く生きること。
};

} // namespace fbzz::renderer
