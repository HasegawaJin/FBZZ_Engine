/// @file    ShadowConstants.hpp
/// @brief   影の定数バッファの更新と組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void UpdateShadowConstants(RenderPassContext& ctx);
FBZZ_GRAPHICS_API void UpdatePunctualShadowConstants(RenderPassContext& ctx);
/// @note GPU へ書き込まず、当該ビューの現在のライト／影入力を値として組み立てる。
[[nodiscard]] FBZZ_GRAPHICS_API ShadowConstantsCB MakeShadowConstants(const RenderPassContext& ctx);
/// @note b12 の光源形状と sourceRadius は影・cookie provider を外す捕捉でも維持する。
[[nodiscard]] FBZZ_GRAPHICS_API PunctualShadowConstantsCB MakePunctualShadowConstants(const RenderPassContext& ctx);
}
