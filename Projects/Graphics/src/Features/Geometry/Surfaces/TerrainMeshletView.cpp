/// @file    TerrainMeshletView.cpp
/// @brief   地形のメッシュシェーダー描画の視点定数の組み立てと、パッチの描画呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainMeshletView.hpp"
#include "TerrainGpuResources.hpp"
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cmath>

namespace fbzz::renderer {

namespace {
/// @brief メッシュシェーダーで描く最小のインデックス数。メッシュレット 1 つの三角形数の上限 (126 個) 分の頂点インデックス (三角形 1 つにつき 3 個) 未満の小さな区画は、通常の描画の方が効率がよいので対象にしない。
constexpr uint32_t kTerrainMeshletMinimumIndices = 126 * 3;

math::Vector3 TerrainMatrixRow3(const math::Matrix4& matrix, int row)
{
    // 行列の指定した行の先頭 3 要素を Vector3 として取り出す。
    return {matrix.m[row][0], matrix.m[row][1], matrix.m[row][2]};
}

/// @note 三角形の表裏 (巻き方向) は、クリップ座標の x・y・w だけで決まる。実際に描く行列のこれらの行から、視点の位置を求める。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc FrontCounterClockwise.
math::Vector4 TerrainMeshletLocalEye(const math::Matrix4& world, const math::Matrix4& viewProjection)
{
    // ローカル空間での視点 (カメラ) の位置を求める。メッシュレットごとの裏面カリング (カメラから見て裏向きの塊を丸ごと描かない処理) に使う。
    // 返す Vector4 の w は、1 なら透視投影の視点の位置、2 なら平行投影の視線の向き、0 なら求められない (裏面カリングを使わない) ことを表す。
    using math::Vector3;
    const auto x = TerrainMatrixRow3(world, 0);
    const auto y = TerrainMatrixRow3(world, 1);
    const auto z = TerrainMatrixRow3(world, 2);
    // ワールド行列の向きが反転していない (右手系のまま) か、つぶれすぎていないかを確かめる。反転・ほぼ 0 の拡大だと、巻き方向の判定が成り立たないので、使わない。
    const float orientation = Vector3::Dot(Vector3::Cross(x, y), z);
    const float worldScale = x.Length() * y.Length() * z.Length();
    if (!std::isfinite(orientation) || !std::isfinite(worldScale) || orientation <= worldScale * 0.1f) {
        return {};
    }

    // ローカル空間からクリップ空間への行列から、x・y・w の行を取り出す。w の行の 3 要素が 0 なら平行投影なので、視線の向きを返す。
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

    // 透視投影の視点は、クリップ空間の x=0・y=0・w=0 の 3 つの平面が交わる 1 点。3 平面の交点を、行列式を使って計算する。行列式が小さすぎるときは、数値が不安定なので、求めない。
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

bool TerrainMeshletView::IsSupported(const ViewVisibility& visibility)
{
    // 地形をメッシュシェーダー (メッシュレット単位の描画) で描ける状況かを返す。GPU 遮蔽を使わず、視錐台カリングが有効で、ワイヤーフレームではなく、描画モードがメッシュシェーダーで、GPU が対応しているときに真。
    return !visibility.occlusion.gpuOcclusionTerrain && visibility.culling.frustumCullingEnabled && !visibility.plan.IsWireframe()
        && visibility.geometry.drawMode == GeometryDrawMode::MESH_SHADER && visibility.core.Info().SupportsMeshShaders();
}

TerrainMeshletView TerrainMeshletView::Make(ResourceHandle<ShaderTag> shader, const math::Frustum& frustum,
    const math::Matrix4& world, const math::Matrix4& viewProjection)
{
    // 1 つの地形・1 つの視点 (カメラまたはライト) 用の、メッシュレット描画の定数を作る。
    // 視錐台の 6 平面とローカル空間の視点位置を持つ。ワールド行列が平行移動・回転・拡大だけではない場合や、数値が不正な場合は、空の値を返して使わない。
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
    // 地形の描画コールを、通常の頂点描画からメッシュシェーダー描画へ書き換える。書き換えられたら真を返す。
    if (!m_shader.IsValid() || call.indexCount < kTerrainMeshletMinimumIndices) {
        return false;
    }
    // 地形のメッシュを、メッシュレット (最大 64 頂点・126 三角形の塊) へ分けた形式を準備する。準備に失敗する・塊の数が上限を超えるときは、通常の描画に任せる。
    MeshletGeometry geometry;
    if (!resources.Buffers().Meshlets().PrepareTerrain(resources, call.vertexBuffer, call.indexBuffer,
        call.indexCount, geometry) || geometry.meshletCount == 0 || geometry.meshletCount > kTerrainMeshletMaximumGroups) {
        return false;
    }
    // 視点の定数 (視錐台・視点位置) を、最初の 1 回だけ定数バッファへ書き込む。
    if (!m_constantsHandle.IsValid()) {
        const auto handle = TerrainGpuResources::EnsureMeshletConstants(resources);
        if (!handle.IsValid()) {
            return false;
        }
        resources.Update(handle, &m_constants, sizeof(m_constants));
        m_constantsHandle = handle;
    }

    // 描画コールを、メッシュシェーダー用に組み替える。元の頂点とメッシュレットのデータを生のバッファとして渡し、頂点・インデックスのバッファは外し、塊の数だけシェーダーグループを起動する。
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
