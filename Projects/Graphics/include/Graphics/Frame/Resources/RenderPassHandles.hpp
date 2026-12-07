/// @file    RenderPassHandles.hpp
/// @brief   機能別のパス資源ハンドルを 1 ビュー分に束ねる。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/Resources/PassHandles/CommonPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/SkinningPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/ShadowPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/LightingPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/ScreenSpacePassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/PostProcessPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/SelectionPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/AtmospherePassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/WaterPassHandles.hpp>
#include <Graphics/Frame/Resources/PassHandles/VfxPassHandles.hpp>

namespace fbzz::renderer {

/// @brief 1 ビューが持つパス資源ハンドルの束。
/// @note 資源は機能別の基底型が持つ。パスは必要な基底型 (例: ShadowPassHandles) だけを受け取れる。
/// @note メンバー名と型は分割前と同じなので、handles.xxx の参照は変わらない。
/// @note 基底型は集成体の初期化順どおりに並ぶ。新しい資源は該当する機能別の基底型へ足す。
/// @see Docs/design/graphics-library.md
struct RenderPassHandles :
    CommonPassHandles,
    SkinningPassHandles,
    ShadowPassHandles,
    LightingPassHandles,
    ScreenSpacePassHandles,
    PostProcessPassHandles,
    SelectionPassHandles,
    AtmospherePassHandles,
    WaterPassHandles,
    VfxPassHandles {};

}
