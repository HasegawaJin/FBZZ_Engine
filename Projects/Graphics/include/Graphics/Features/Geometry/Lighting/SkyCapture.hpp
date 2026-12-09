/// @file    SkyCapture.hpp
/// @brief   空の撮影とライトのベイク。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteSkyCapturePass(const RenderViewInputs& ctx, bool animateCloudSettings = false);
FBZZ_GRAPHICS_API void ExecuteSkyLightBakePass(const RenderViewInputs& ctx);
}
