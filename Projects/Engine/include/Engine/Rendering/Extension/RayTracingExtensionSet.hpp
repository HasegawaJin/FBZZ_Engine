/// @file    RayTracingExtensionSet.hpp
/// @brief   RayTracing / PathTracing の拡張の組 (Graphics 側と抽出側) を作って登録する入口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 開発保留中の実験機能。ホスト (Editor・Standalone) が起動時に 1 回登録する。登録しなければ RT は一切走らない。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>

namespace fbzz::scene {

/// @return RT・PathTracing の Graphics 側の拡張と抽出側の拡張の組。
[[nodiscard]] FBZZ_ENGINE_API RenderExtensionSet MakeRayTracingExtensionSet();

/// @brief RT・PathTracing の拡張を登録簿へ登録する。登録済みなら何もしない。
FBZZ_ENGINE_API void RegisterRayTracingRenderExtensions();

} // namespace fbzz::scene
