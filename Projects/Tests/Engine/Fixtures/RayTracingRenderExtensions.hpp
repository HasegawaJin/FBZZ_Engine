/// @file    RayTracingRenderExtensions.hpp
/// @brief   RT を使う Engine のテストが、RayTracing の拡張を登録簿へ登録するための補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note include したテスト実行ファイルは、実行の間ずっと RayTracing の拡張を登録した状態になる。
/// @note 拡張が無い状態を確かめるテストは、本体の中で `ScopedRenderExtensions` に空の一覧を渡して切り替える。
#pragma once
#include <Engine/Rendering/Extension/RayTracingExtensionSet.hpp>
#include <vector>

namespace fbzz::tests {

/// @brief 実行ファイルの起動時に RayTracing の拡張を登録し、終了時に元へ戻す。
inline const scene::ScopedRenderExtensions RAY_TRACING_RENDER_EXTENSIONS{
    std::vector<scene::RenderExtensionSet>{scene::MakeRayTracingExtensionSet()}};

} // namespace fbzz::tests
