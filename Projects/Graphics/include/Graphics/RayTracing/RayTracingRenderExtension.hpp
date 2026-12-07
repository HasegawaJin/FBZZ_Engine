/// @file    RayTracingRenderExtension.hpp
/// @brief   RayTracing / PathTracing を IRenderExtension として通常経路へ差し込む拡張の生成口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 開発保留中の実験機能。登録しなければ RT のパス・計画値・準備は一切走らない。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/View/IRenderExtension.hpp>
#include <memory>

namespace fbzz::renderer {

/// @brief RT・PathTracing の拡張を作る。ホストが登録する側へ渡す。
/// @return 拡張の所有。同じインスタンスを複数のビューで共有してよい (描画スレッド専用)。
[[nodiscard]] FBZZ_GRAPHICS_API std::shared_ptr<IRenderExtension> MakeRayTracingRenderExtension();

} // namespace fbzz::renderer
