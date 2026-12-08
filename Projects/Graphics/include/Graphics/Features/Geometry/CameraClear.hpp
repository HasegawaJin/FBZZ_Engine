/// @file    CameraClear.hpp
/// @brief   描画開始時の HDR 初期化 (カメラのクリア方法)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
/// @note 背景色とクリア方法は CameraComponent が持ち、renderer::Camera 経由で各パスへ届く。
/// @note 既定値は renderer::kDefaultBackgroundColor が正本。ここに定数を置くと、
/// @note カメラ設定を無視して塗る経路が生まれるため置かない。

/// @brief 描画開始時の hdrRT 初期化。clearMode の判断はこの 1 関数に閉じる。
/// @note Forward と Deferred が同じ判断を別々に書くと、片方だけ新しいモードに追従し損ね «描画パスによって背景が違う» という壊れ方をする。
inline void ClearForCamera(renderer::IRenderContext& commands, const renderer::Camera& camera)
{
    if (camera.m_clearMode == renderer::CameraClearMode::DepthOnly) {
        // カラーは前に描かれたものを残し、深度だけリセットする。
        // IRenderContext::Clear は色と深度を両方消すため、ここでは使えない。
        commands.ClearDepth();
        return;
    }
    commands.Clear(camera.m_backgroundColor);
}
}
