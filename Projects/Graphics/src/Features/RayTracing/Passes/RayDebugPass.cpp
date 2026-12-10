/// @file    RayDebugPass.cpp
/// @brief   Inline RayQuery の typed 入力と LDR 診断合成を記録する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <cmath>

namespace fbzz::renderer {
namespace {

/// 診断レイのクリップ距離・画面比率・視野角・正射影の高さが有限で正しい範囲かを返す。
bool IsCameraProjectionValid(const Camera& camera)
{
    // 診断レイのクリップ距離と、投影に使う画面比率と寸法を検査する。
    const bool validClipRange = std::isfinite(camera.m_near) && std::isfinite(camera.m_far)
        && camera.m_near > 0 && camera.m_far > camera.m_near;
    if (!validClipRange || !std::isfinite(camera.m_aspect) || camera.m_aspect <= 0) {
        return false;
    }
    const bool validPerspectiveFov = std::isfinite(camera.m_fovY) && camera.m_fovY > 0 && camera.m_fovY < 180;
    return validPerspectiveFov && std::isfinite(camera.m_orthoHeight) && camera.m_orthoHeight > 0;
}

} // namespace

bool MakeRayDebugCameraConstants(const Camera& camera, RayDebugConstants& output)
{
    if (!IsCameraProjectionValid(camera)) {
        return false;
    }

    // カメラの前方向と上方向から、診断レイの基底を組み立てる。
    auto forward = camera.GetForward();
    auto up = camera.GetUp();
    const auto finite = [](const math::Vector3& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z)
            && std::isfinite(value.LengthSq());
    };
    if (!finite(forward) || !finite(up) || !finite(camera.m_position)
        || forward.LengthSq() < 1e-6f || up.LengthSq() < 1e-6f) {
        return false;
    }
    forward = forward.Normalized();
    auto right = math::Vector3::Cross(up, forward);
    if (right.LengthSq() < 1e-6f) {
        return false;
    }
    right = right.Normalized();
    up = math::Vector3::Cross(forward, right);
    const float halfHeight = IsOrthographicProjection(camera.m_projection)
        ? camera.m_orthoHeight * 0.5f : std::tan(math::ToRad(camera.m_fovY) * 0.5f);
    const float halfWidth = halfHeight * camera.m_aspect;
    if (!std::isfinite(halfWidth) || halfWidth <= 0 || !std::isfinite(halfHeight)
        || halfWidth > 1e15f || camera.m_far / forward.Length() > 1e30f) {
        return false;
    }
    // 導出した画面寸法が有限のときだけシェーダーに渡す定数を更新する。
    output.cameraPosition = {camera.m_position.x, camera.m_position.y, camera.m_position.z, 1};
    output.cameraRight = {right.x, right.y, right.z, halfWidth};
    output.cameraUp = {up.x, up.y, up.z, halfHeight};
    output.cameraForward = {forward.x, forward.y, forward.z, 0};
    output.orthographic = IsOrthographicProjection(camera.m_projection);
    output.nearDistance = camera.m_near;
    output.farDistance = camera.m_far;
    return true;
}

void RayDebugPass::Setup(PassBuilder& builder) const
{
    using Purpose = RenderResourceAccessPurpose;
    builder.Write(resname::RAY_DEBUG_RESULT, Purpose::UAV);
    if (m_scene.instanceCount) {
        builder.Read(resname::RAY_SCENE_TLAS, Purpose::TRACE_READ);
        builder.Read(resname::RAY_HIT_RECORDS, Purpose::SHADER_READ);
        for (size_t i = 0; i < m_scene.readBuffers.size(); ++i) {
            builder.Read(IndexedResourceName(resname::RAY_READ_BUFFER_PREFIX, i), Purpose::SHADER_READ);
        }
    }
}

void RayDebugPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    RayDebugConstants constants{};
    if (!MakeRayDebugCameraConstants(in.core.GetCamera(), constants)) {
        return;
    }
    constants.width = in.layout.width;
    constants.height = in.layout.height;
    constants.mode = in.plan.viewMode == ViewMode::RayGeometricNormal ? 1u
        : in.plan.viewMode == ViewMode::RayInstanceId ? 2u : 0u;
    constants.instanceCount = m_scene.instanceCount;
    constants.incomplete = m_incomplete;
    in.core.Resources().Update(m_constants, &constants, sizeof(constants));
    ComputeCall call;
    call.shader = m_shader;
    call.constantBuffers[cb::RAY_DEBUG] = m_constants;
    call.uavOutputs[uav::RAY_RESULT] = resources.Texture(resname::RAY_DEBUG_RESULT);
    call.dispatchX = (in.layout.width + 7) / 8;
    call.dispatchY = (in.layout.height + 7) / 8;
    if (m_scene.instanceCount) {
        call.accelerationStructures[srv::RAY_SCENE] = resources.AccelerationStructure(resname::RAY_SCENE_TLAS);
        call.srvBuffers[srv::RAY_HIT_RECORDS] = resources.StructuredBuffer(resname::RAY_HIT_RECORDS);
        for (size_t i = 0; i < m_scene.readBuffers.size(); ++i) {
            call.indirectReadBuffers.push_back(resources.Buffer(IndexedResourceName(resname::RAY_READ_BUFFER_PREFIX, i)));
        }
    }
    in.core.Commands().Dispatch(call, in.core.Resources());
}

FBZZ_DEFINE_PASS_WITH(RayDebugPass, FBZZ_GRAPHICS_API);

void RayDebugCopyPass::Setup(PassBuilder& builder) const
{
    builder.Read(resname::RAY_DEBUG_RESULT, RenderResourceAccessPurpose::SHADER_READ);
    builder.ReadWrite(m_outputName);
}
void RayDebugCopyPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    in.core.Commands().SetRenderTarget(resources.Target(m_outputName), in.core.Resources());
    in.core.Commands().SetViewport(0, 0, static_cast<float>(in.layout.width), static_cast<float>(in.layout.height));
    DrawCall draw;
    draw.shader = m_shader;
    draw.pipelineState = m_state;
    draw.textures[srv::POST_COLOR] = resources.Texture(resname::RAY_DEBUG_RESULT);
    draw.vertexCount = 3;
    in.core.Commands().Submit(draw, in.core.Resources());
}

FBZZ_DEFINE_PASS_WITH(RayDebugCopyPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
