/// @file    ShadowConstants.hpp
/// @brief   影の定数バッファの更新と組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {
/// @param[in] core 照明の入力・カメラ・資源の持ち主を読む共通部分。
/// @param[in] shadow 影の設定 (解像度・ぼかし・PCF の幅)。
FBZZ_GRAPHICS_API void UpdateShadowConstants(const ViewCore& core, const ShadowSettings& shadow);
/// @param[in] core 照明の入力・資源の持ち主を読む共通部分。
/// @param[in] shadow 影の設定 (点光源の PCF の幅)。
FBZZ_GRAPHICS_API void UpdatePunctualShadowConstants(const ViewCore& core, const ShadowSettings& shadow);
/// @note GPU へ書き込まず、当該ビューの現在のライト／影入力を値として組み立てる。
[[nodiscard]] FBZZ_GRAPHICS_API ShadowConstantsCB MakeShadowConstants(const ViewCore& core, const ShadowSettings& shadow);
/// @note b12 の光源形状と sourceRadius は影・cookie provider を外す捕捉でも維持する。
[[nodiscard]] FBZZ_GRAPHICS_API PunctualShadowConstantsCB MakePunctualShadowConstants(const ViewCore& core, const ShadowSettings& shadow);
}
