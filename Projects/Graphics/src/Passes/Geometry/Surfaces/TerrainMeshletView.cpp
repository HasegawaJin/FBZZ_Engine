/// @file    TerrainMeshletView.cpp
/// @brief   地形のメッシュシェーダー描画の視点定数の組み立てと、パッチの描画呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainMeshletView.hpp"
#include "TerrainGpuResources.hpp"
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cmath>

namespace fbzz::renderer {

namespace {
constexpr uint32_t kTerrainMeshletMinimumIndices = 126 * 3;

math::Vector3 TerrainMatrixRow3(const math::Matrix4& matrix, int row)
{
    return {matrix.m[row][0], matrix.m[row][1], matrix.m[row][2]};
}

/// @note Only clip x, y, and w determine projected winding. Derive the eye from these rows of the actual draw matrix.
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc FrontCounterClockwise.
math::Vector4 TerrainMeshletLocalEye(const math::Matrix4& world, const math::Matrix4& viewProjection)
{
    using math::Vector3;
    const auto x = TerrainMatrixRow3(world, 0);
    const auto y = TerrainMatrixRow3(world, 1);
    const auto z = TerrainMatrixRow3(world, 2);
    const float orientation = Vector3::Dot(Vector3::Cross(x, y), z);
    const float worldScale = x.Length() * y.Length() * z.Length();
    if (!std::isfinite(orientation) || !std::isfinite(worldScale) || orientation <= worldScale * 0.1f) {
        return {};
    }

    const math::Matrix4 localClip = viewProjection * world;
    const auto clipX = TerrainMatrixRow3(localClip, 0);
    const auto clipY = TerrainMatrixRow3(localClip, 1);
    const auto clipW = TerrainMatrixRow3(localClip, 3);
    const auto normal = Vector3::Cross(clipX, clipY);
    if (clipW.x == 0.0f && clipW.y == 0.0f && clipW.z == 0.0f) {
        const float length = normal.Length();
        if (!std::isfinite(localClip.m[3][3]) || localClip.m[3][3] <= 0.0f || !std::isfinite(length)
            || length <= clipX.Length() * clipY.Length() * 0.1f) {
            return {};
        }
        return {-normal / length, 2.0f};
    }

    // The perspective eye is the common intersection of the clip x=0, y=0, and w=0 planes.
    const float determinant = Vector3::Dot(normal, clipW);
    const float clipScale = clipX.Length() * clipY.Length() * clipW.Length();
    if (!std::isfinite(determinant) || !std::isfinite(clipScale) || determinant <= clipScale * 0.1f) {
        return {};
    }
    const auto eye = (Vector3::Cross(clipY, clipW) * -localClip.m[0][3]
        + Vector3::Cross(clipW, clipX) * -localClip.m[1][3]
        + normal * -localClip.m[3][3]) / determinant;
    if (!std::isfinite(eye.x) || !std::isfinite(eye.y) || !std::isfinite(eye.z)) {
        return {};
    }
    return {eye, 1.0f};
}
} // namespace

bool TerrainMeshletView::IsSupported(const RenderPassContext& ctx)
{
    return !ctx.gpuOcclusionTerrain && ctx.frustumCullingEnabled && !ctx.settings.IsWireframe()
        && ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.renderer.SupportsMeshShaders();
}

TerrainMeshletView TerrainMeshletView::Make(ResourceHandle<ShaderTag> shader, const math::Frustum& frustum,
    const math::Matrix4& world, const math::Matrix4& viewProjection)
{
    if (!shader.IsValid() || world.m[3][0] != 0.0f || world.m[3][1] != 0.0f
        || world.m[3][2] != 0.0f || world.m[3][3] != 1.0f) {
        return {};
    }
    TerrainMeshletView view;
    for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
        const auto plane = frustum.GetPlane(index);
        const float lengthSquared = plane.normal.LengthSq();
        if (!std::isfinite(lengthSquared) || lengthSquared <= 1.0e-20f || !std::isfinite(plane.distance)) {
            return {};
        }
        view.m_constants.frustumPlanes[index] = {plane.normal, plane.distance};
    }
    view.m_shader = shader;
    view.m_constants.localEye = TerrainMeshletLocalEye(world, viewProjection);
    return view;
}

bool TerrainMeshletView::Bind(ResourceManager& resources, DrawCall& call)
{
    if (!m_shader.IsValid() || call.indexCount < kTerrainMeshletMinimumIndices) {
        return false;
    }
    MeshletGeometry geometry;
    if (!resources.Buffers().Meshlets().PrepareTerrain(resources, call.vertexBuffer, call.indexBuffer,
        call.indexCount, geometry) || geometry.meshletCount == 0 || geometry.meshletCount > kTerrainMeshletMaximumGroups) {
        return false;
    }
    if (!m_constantsHandle.IsValid()) {
        const auto handle = TerrainGpuResources::EnsureMeshletConstants(resources);
        if (!handle.IsValid()) {
            return false;
        }
        resources.Update(handle, &m_constants, sizeof(m_constants));
        m_constantsHandle = handle;
    }

    call.shader = m_shader;
    call.constantBuffers[cb::MESHLET_GEOMETRY] = m_constantsHandle;
    call.vsRawBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = call.vertexBuffer;
    call.vsRawBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = geometry.blob;
    call.vertexBuffer = {};
    call.indexBuffer = {};
    call.meshGroupCountX = geometry.meshletCount;
    call.meshGroupCountY = 1;
    call.meshGroupCountZ = 1;
    return true;
}

} // namespace fbzz::renderer
