/// @file    RayTracingExtensionId.hpp
/// @brief   RayTracing 拡張の ID。拡張ごとの状態・ペイロードの箱のキーに使う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderExtension::Name・IRenderExtractionExtension::Name と同じ値にする。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <string_view>

namespace fbzz::renderer {

/// @brief RayTracing 拡張の ID。RenderExtensionState / RenderExtensionPayloads のキーと、両拡張の Name に使う。
inline constexpr std::string_view RAY_TRACING_EXTENSION_ID = "RayTracing";

} // namespace fbzz::renderer
