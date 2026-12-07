/// @file    CubemapCapture.hpp
/// @brief   照明キャプチャの面定数とスカイドーム描画を共有する。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/View/CubemapFaces.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>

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

/// @brief 捕捉先へ空を描く PSO (DrawCaptureSky が引く組み合わせ) を要求に足す。
/// @param[in,out] sink 撮影の入口で集める要求の受け取り口。
/// @param[in] handles スカイドームのシェーダーと PSO を持つハンドル群。
/// @param[in] target 空を描く捕捉先 (キューブまたは 2D)。作成済みであること。
inline void RequestCaptureSkyPipeline(PipelineRequestSink& sink, const RenderPassHandles& handles,
                                      ResourceHandle<RenderTargetTag> target)
{
    PipelineRequest request;
    request.shader = handles.skyShader;
    request.pipelineState = handles.skyPSO;
    request.target = target;
    sink.Add(request);
}

/// @brief 既に束縛した捕捉先へ、このカメラから見える空を描く。
inline void DrawCaptureSky(RenderPassContext& context, const PerFrameCB& frame)
{
    const auto& handles = context.handles;
    auto& resources = context.resources;
    auto& renderer = context.renderer;

    resources.Update(handles.skyCaptureFrameCB, &frame, sizeof(frame));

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

/// @brief 指定したキューブ面の mip 0 にスカイドームを描く。
inline void DrawSkyCubemapFace(RenderPassContext& context, ResourceHandle<RenderTargetTag> target,
                              uint32_t faceIndex, const PerFrameCB& frame)
{
    context.renderer.SetRenderTargetFace(target, faceIndex, 0, context.resources);
    context.renderer.ClearDepth();
    DrawCaptureSky(context, frame);
}

} // namespace fbzz::renderer
