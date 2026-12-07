/// @file    RenderExtensionDemands.hpp
/// @brief   描画拡張が通常経路の処理へ求める、拡張の名前を持たない汎用の要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 拡張が決めた値を通常経路のパスが読む。通常経路は、どの拡張が登録されているかを知らない。
/// @note 値は IRenderExtension::ContributeDemands が埋め、RenderPassContext::extensionDemands に預ける。
/// @see Docs/design/graphics-library.md 拡張点 (IRenderExtension)
#pragma once

namespace fbzz::renderer {

/// @brief 拡張が通常経路へ求める要求の集合。既定値は「何も求めない」。
struct RenderExtensionDemands {
    bool keepsAllSkinningOutputs = false; ///< 可視判定にかかわらず、スキニングの出力をすべて残す必要があるか。画面外から読む拡張が求める。
    bool boundsProbeCapture = false; ///< 反射プローブの捕捉を 1 フレームあたりの予算で絞る必要があるか。重い描画を足す拡張が求める。
};

} // namespace fbzz::renderer
