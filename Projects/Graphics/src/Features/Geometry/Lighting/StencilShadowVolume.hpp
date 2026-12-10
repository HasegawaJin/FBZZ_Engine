/// @file    StencilShadowVolume.hpp
/// @brief   不透明メッシュから点光源の閉じた影ボリュームを描く。
/// @author  Hasegawa Jin
/// @date    2026-11-29
#pragma once
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

namespace fbzz::renderer {
struct RenderViewInputs;

/// @brief 現在の HDR 深度に対し、光を遮る表裏面をステンシルへ集計する。
/// @param[in,out] context 光源、ビューおよび描画先を持つ実行中の Deferred パス。
/// @return 影の照明パスを提出する必要がある場合に true。
bool DrawStencilShadowVolumes(const RenderViewInputs& context);
}
