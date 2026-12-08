/// @file    RenderEnvironmentExtractor.hpp
/// @brief   Graphics へ渡す環境値の抽出境界。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/View/Lighting/RenderEnvironment.hpp>
namespace fbzz::scene {
struct RenderPassContext;
/// @brief 空・太陽月・雲・水中・コースティクス・拡張の環境値をまとめて Graphics 向けの入力へ変換する。
/// @param[in,out] context ビューの実行文脈。水面の準備で Scene を更新する。
/// @return Graphics へ渡す環境入力。
FBZZ_ENGINE_API renderer::RenderEnvironmentInput ExtractRenderEnvironment(RenderPassContext& context);
}
