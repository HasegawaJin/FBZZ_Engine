/// @file    CubemapCapture.hpp
/// @brief   照明キャプチャの面定数とスカイドーム描画を共有する。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/View/CubemapFaces.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>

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

/// @brief 既に束縛した捕捉先へ、このカメラから見える空を描く。
inline void DrawCaptureSky(const RenderViewInputs& context, const PerFrameCB& frame)
{
    const auto& sky = ReadPart<SkyResources>(context);
    auto& resources = context.resources;
    auto& renderer = context.commands;
    // 球メッシュが無ければ描けない (呼び出し側は HasSkydome で確かめている)。
    if (!sky.skydomeMesh) {
        return;
    }

    resources.Update(sky.skyCaptureFrameCB, &frame, sizeof(frame));

    DrawCall draw{};
    draw.vertexBuffer = sky.skydomeMesh->vertexBuffer;
    draw.indexBuffer = sky.skydomeMesh->indexBuffer;
    draw.indexCount = sky.skydomeMesh->indexCount;
    draw.shader = sky.skydomeShader;
    draw.pipelineState = sky.skydomePSO;
    draw.constantBuffers[cb::CAMERA] = sky.skyCaptureFrameCB;
    draw.constantBuffers[cb::LIGHT] = ReadPart<CommonRenderResources>(context).lightCB;
    draw.constantBuffers[cb::POSTPROC] = ReadPart<PostProcessResources>(context).postprocCB;
    draw.constantBuffers[cb::ATMOSPHERE] = sky.atmCB;
    renderer.Submit(draw, resources);
}

/// @brief 指定したキューブ面の mip 0 にスカイドームを描く。
inline void DrawSkyCubemapFace(const RenderViewInputs& context, ResourceHandle<RenderTargetTag> target,
                              uint32_t faceIndex, const PerFrameCB& frame)
{
    context.commands.SetRenderTargetFace(target, faceIndex, 0, context.resources);
    context.commands.ClearDepth();
    DrawCaptureSky(context, frame);
}

} // namespace fbzz::renderer
