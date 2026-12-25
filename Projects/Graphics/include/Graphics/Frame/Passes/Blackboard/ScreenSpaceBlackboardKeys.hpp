/// @file    ScreenSpaceBlackboardKeys.hpp
/// @brief   SSR と速度バッファがパス間へ渡す結果のブラックボードキー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

namespace fbzz::renderer::bbkey {

/// @note 値はすべてフレーム開始時に false。書き手のパスが載らないフレームも false として読める。
/// @note 書き手は SSRPass、読み手は DeferredLightingPass・SSRResolvePass・RayReflectionPass。
inline constexpr BlackboardKey<bool> SSR_DISPATCH_RECORDED{ "ssrDispatchRecorded" }; ///< 当該ビューの SSR 出力への GPU 記録が受理されたかどうか。
/// @note 書き手は SSRResolvePass・SSRPass (計算と合成を 1 つの記録にまとめる構成)・DeferredLightingPass (ハイブリッド反射の最終合成)、読み手は TaaPass。TAA はこの値で照明履歴を照合する。
/// @note SSRPass が書く値は、描画スレッドが最後に終えた記録の結果。記録の失敗は次のフレームで伝わる。
inline constexpr BlackboardKey<bool> SSR_CONTRIBUTION_SUBMITTED{ "ssrContributionSubmitted" }; ///< SSR を読んで HDR へ反映する描画を提出したかどうか。
/// @note 書き手は VelocityPass、読み手は TaaPass・MotionBlurPass とカスタムポストプロセス。消去・更新した場合だけ true。
inline constexpr BlackboardKey<bool> VELOCITY_WRITTEN{ "velocityWritten" }; ///< 今回のビューで速度バッファを消去・更新し、後続パスから読めるかどうか。

}
