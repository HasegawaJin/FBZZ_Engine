/// @file    SkyCapture.hpp
/// @brief   空の撮影とライトのベイク。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
namespace fbzz::renderer {
/// @brief 空を 6 面のキューブマップ (SkyEnvCube) へ撮影する。空連動 IBL の最初の段で、畳み込みは ExecuteSkyLightBakePass が行う。
/// @param[in] core 撮影する側のビューの共通部分 (記録・資源・カメラの位置・照明の入力・時刻・空の環境を読む)。
/// @param[in] environment 環境の状態。environmentResources の指す先 (空連動 IBL の永続状態) へ撮影したキューブと畳み込みの要求を書く。null なら毎回撮り直し、公開はしない。
/// @param[in] animateCloudSettings 雲の設定の時間変化に合わせて撮り直してよいか (Play 中なら true)。
/// @note 空と雲が前回の撮影から変わっていなければ何も描かない。
FBZZ_GRAPHICS_API void ExecuteSkyCapturePass(const ViewCore& core, const RenderEnvironmentState& environment,
    bool animateCloudSettings = false);
/// @brief 撮影済みの空のキューブを、IBL の拡散・鏡面テクスチャへ畳み込み、完成した組を公開する。
/// @param[in] core ビューの共通部分 (記録・資源・資源操作を読む)。
/// @param[in] environment 環境の状態。environmentResources の指す先へ結果を公開する。null なら何もしない。
FBZZ_GRAPHICS_API void ExecuteSkyLightBakePass(const ViewCore& core, const RenderEnvironmentState& environment);
}
