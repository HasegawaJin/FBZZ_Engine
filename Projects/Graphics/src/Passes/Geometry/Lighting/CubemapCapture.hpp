/// @file    CubemapCapture.hpp
/// @brief   照明キャプチャの面定数とスカイドーム描画を共有する。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/View/CubemapFaces.hpp>

namespace fbzz::renderer {

/// @brief 捕捉位置から 1 面を描くためのカメラ定数を組み立てる。
/// @param[in] position ワールド空間の捕捉位置。
/// @param[in] faceIndex CUBEMAP_FACE_BASES の添字。
/// @param[in] projection 描画先の深度規約（通常 Z または Reversed-Z）に合わせた透視射影。
/// @param[in] nearDepth 捕捉位置から手前のクリップ面までの距離。
/// @param[in] farDepth 捕捉位置から奥のクリップ面までの距離。
[[nodiscard]] inline PerFrameCB MakeCubemapFaceFrame(
    const math::Vector3& position, uint32_t faceIndex,
    const math::Matrix4& projection, float nearDepth, float farDepth)
{
    const auto& basis = CUBEMAP_FACE_BASES[faceIndex];
    PerFrameCB frame{};
    frame.view = math::Matrix4::LookAt(position, position + basis.forward, basis.up);
    frame.projection = projection;
    frame.viewProjection = projection * frame.view;
    frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
    frame.cameraPos = position;
    frame.nearZ = nearDepth;
    frame.farZ = farDepth;
    return frame;
}

/// @brief 指定したキューブ面の mip 0 にスカイドームを描く。
/// @param[in,out] context アップロードと描画を記録するパスのコンテキスト。空の照明・大気定数は設定済みとする。
/// @param[in] target 捕捉先のキューブマップ。
/// @param[in] faceIndex 描画先のキューブ面の添字。
/// @param[in] frame 捕捉面のカメラ定数。描画後も同じ面が束縛された状態で戻る。
inline void DrawSkyCubemapFace(RenderPassContext& context, ResourceHandle<RenderTargetTag> target,
                              uint32_t faceIndex, const PerFrameCB& frame)
{
    const auto& handles = context.handles;
    auto& resources = context.resources;
    auto& renderer = context.renderer;

    // 当該面を設定し、空と後続の描画が共有する深度を初期化する。
    resources.Update(handles.skyCaptureFrameCB, &frame, sizeof(frame));
    renderer.SetRenderTargetFace(target, faceIndex, 0, resources);
    renderer.ClearDepth();

    DrawCall draw{};
    draw.vertexBuffer = handles.skyVB;
    draw.indexBuffer = handles.skyIB;
    draw.indexCount = handles.skyIndexCount;
    draw.shader = handles.skyShader;
    draw.pipelineState = handles.skyPSO;
    draw.constantBuffers[cb::CAMERA] = handles.skyCaptureFrameCB;
    draw.constantBuffers[cb::LIGHT] = handles.lightCB;
    draw.constantBuffers[cb::POSTPROC] = handles.postprocCB;
    draw.constantBuffers[cb::ATMOSPHERE] = handles.atmosphereCB;
    renderer.Submit(draw, resources);
}

} // namespace fbzz::renderer
