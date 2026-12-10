/// @file    MeshletDrawCandidates.cpp
/// @brief   メッシュレット描画の候補判定 (形状・材質・視錐台との交わり) と、GPU へ渡す視錐台の定数の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "MeshletDrawInternal.hpp"
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace fbzz::renderer {

namespace meshlet_draw_detail {

bool HasStandardPbrVariant(const RenderMeshItem& item)
{
    // 標準の PBR (物理ベースの材質) 用の頂点・サーフェスの形式で、標準のバリアントを持つ材質かを判定する。メッシュレットはこの形式だけを扱える。
    const ShaderCapabilities& shader = item.material.shaderCapabilities;
    return (shader.vertex == ShaderVertexContract::STANDARD_SURFACE || shader.vertex == ShaderVertexContract::STANDARD_SKINNED)
        && shader.surface == ShaderSurfaceContract::STANDARD_PBR
        && shader.HasStandardVariants();
}

bool HasClusterLodMaterial(const RenderMeshItem& item)
{
    // クラスター LOD (詳細度を塊ごとに切り替える方式) で描ける材質かを判定する。不透明で、深度のバイアス (ずらし) が無いことが条件。
    return item.Geometry().clusterLod && IsOpaqueBlend(item.material.capabilities.blend)
        && item.material.depthBias == 0 && item.material.depthBiasSlope == 0.0f;
}

float MaterialGeometryParameter(const RenderMaterial& material, size_t byteOffset)
{
    // 材質の GBuffer 用パラメーターの byteOffset の位置から float 値を 1 つ読み出す (風の揺れ量など)。
    float value = 0.0f;
    std::memcpy(&value, material.gbufferParams.data() + byteOffset, sizeof(value));
    return value;
}

namespace {

/// @brief Vector3 の 3 成分がすべて有限か (NaN や無限大を含まないか)。
bool IsFiniteVector(const math::Vector3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

/// @brief 視錐台の平面として使えるか。法線と距離が有限で、法線が (ほぼ) 0 の長さではないこと。
bool IsUsablePlane(const math::Plane& plane)
{
    const float normalLengthSquared = plane.normal.LengthSq();
    return IsFiniteVector(plane.normal) && std::isfinite(plane.distance)
        && std::isfinite(normalLengthSquared) && normalLengthSquared > 1.0e-20f;
}

} // namespace

bool BuildConstants(const math::Frustum& frustum, uint32_t meshletCount,
                    uint32_t vertexStride, bool frustumCullingEnabled,
                    MeshletGeometryConstants& out)
{
    // 視錐台の 6 つの平面を、メッシュシェーダーの定数へ詰める。法線が壊れた平面があれば false を返す。
    out = {};
    out.meshletCount = meshletCount;
    out.vertexStride = vertexStride;
    out.positionOffset = 0;
    bool validFrustum = true;
    for (int i = 0; i < math::Frustum::PLANE_COUNT; ++i) {
        const math::Plane plane = frustum.GetPlane(i);
        if (!IsUsablePlane(plane)) {
            validFrustum = false;
            continue;
        }
        out.frustumPlanes[static_cast<size_t>(i)] = {
            plane.normal.x, plane.normal.y, plane.normal.z, plane.distance
        };
    }
    out.cullingEnabled = validFrustum && frustumCullingEnabled ? 1u : 0u;
    return validFrustum;
}

namespace {

/// @brief メッシュの境界ボックス (AABB) を、ワールド座標の中心と半分の大きさへ変換する。ローカルの境界が壊れている、
/// @note またはワールド行列が平行移動と拡縮だけの形 (最下行が 0,0,0,1) でない、変換結果が非有限なら false。
bool ComputeWorldBounds(const MeshletGeometry& geometry, const math::Matrix4& world,
                        math::Vector3& worldCenter, math::Vector3& worldExtents)
{
    const math::Vector3 localMin{geometry.boundsMin[0], geometry.boundsMin[1], geometry.boundsMin[2]};
    const math::Vector3 localMax{geometry.boundsMax[0], geometry.boundsMax[1], geometry.boundsMax[2]};
    if (!IsFiniteVector(localMin) || !IsFiniteVector(localMax)
        || localMin.x > localMax.x || localMin.y > localMax.y || localMin.z > localMax.z) {
        return false;
    }
    const math::Vector3 localCenter = (localMin + localMax) * 0.5f;
    const math::Vector3 localExtents = (localMax - localMin) * 0.5f;
    if (std::abs(world.m[3][0]) > 1.0e-6f || std::abs(world.m[3][1]) > 1.0e-6f
        || std::abs(world.m[3][2]) > 1.0e-6f || std::abs(world.m[3][3] - 1.0f) > 1.0e-6f) {
        return false;
    }
    const math::Vector4 worldCenter4 = world * math::Vector4{localCenter, 1.0f};
    const auto projectRow = [&](size_t row) {
        return std::abs(world.m[row][0]) * localExtents.x
            + std::abs(world.m[row][1]) * localExtents.y
            + std::abs(world.m[row][2]) * localExtents.z;
    };
    worldExtents = math::Vector3{projectRow(0), projectRow(1), projectRow(2)};
    worldCenter = math::Vector3{worldCenter4.x, worldCenter4.y, worldCenter4.z};
    if (!IsFiniteVector(worldCenter) || !std::isfinite(worldCenter4.w) || !IsFiniteVector(worldExtents)) {
        return false;
    }
    const float boundsMagnitude = (std::max)({
        std::abs(worldCenter.x), std::abs(worldCenter.y), std::abs(worldCenter.z),
        worldExtents.x, worldExtents.y, worldExtents.z });
    // 丸め誤差で、はみ出しの判定が不安定にならないよう、範囲をわずかに広げる。
    const float roundingGuard = (std::max)(1.0e-5f, boundsMagnitude * 1.0e-6f);
    worldExtents.x += roundingGuard;
    worldExtents.y += roundingGuard;
    worldExtents.z += roundingGuard;
    return true;
}

} // namespace

/// @brief メッシュレット単位の棄却が、メッシュシェーダーの起動費用を上回るかを見積もる。
/// @note 平面への食い込み量の閾値は計測を参考にした値で、実際の効果はメッシュレットの分布で決まる。
/// @see Docs/design/gpu-driven-geometry.md partial visibility crossover.
bool HasMeaningfulFrustumClipping(const MeshletGeometry& geometry,
    const math::Matrix4& world, const math::Frustum& frustum)
{
    // メッシュの境界ボックス (AABB) を、ワールド座標へ変換して、視錐台のどれかの面から十分にはみ出しているかを調べる。
    // 手順: ローカルの境界を検証 -> ワールドの中心と大きさに変換 -> 各面について、はみ出す割合を計算し、閾値以上なら true。
    math::Vector3 worldCenter;
    math::Vector3 worldExtents;
    if (!ComputeWorldBounds(geometry, world, worldCenter, worldExtents)) {
        return false;
    }
    // 6 つの面を順に調べる。support は、面の法線方向へ見たボックスの半分の幅。centerDistance は、ボックスの中心から面までの符号付き距離 (負なら内側の反対側)。
    for (int planeIndex = 0; planeIndex < math::Frustum::PLANE_COUNT; ++planeIndex) {
        const math::Plane plane = frustum.GetPlane(planeIndex);
        if (!IsUsablePlane(plane)) {
            return false;
        }
        const float support = std::abs(plane.normal.x) * worldExtents.x
            + std::abs(plane.normal.y) * worldExtents.y
            + std::abs(plane.normal.z) * worldExtents.z;
        const float centerDistance = math::Vector3::Dot(plane.normal, worldCenter) + plane.distance;
        if (!std::isfinite(support) || !std::isfinite(centerDistance)) {
            return false;
        }
        if (support <= 1.0e-20f) {
            if (centerDistance < 0.0f) {
                return true;
            }
            continue;
        }
        // はみ出す割合 = (半分の幅 - 中心の距離) / 全幅。閾値以上ならメッシュレット単位の棄却に意味がある。
        const float clippedFraction = (support - centerDistance) / (2.0f * support);
        if (std::isfinite(clippedFraction) && clippedFraction >= kMinimumMeshletClippedFraction) {
            return true;
        }
    }
    return false;
}

} // namespace meshlet_draw_detail

using meshlet_draw_detail::HasClusterLodMaterial;
using meshlet_draw_detail::HasStandardPbrVariant;
using meshlet_draw_detail::MaterialGeometryParameter;
using meshlet_draw_detail::kMeshletMinimumTriangleCount;
using meshlet_draw_detail::BuildConstants;
using meshlet_draw_detail::HasMeaningfulFrustumClipping;

namespace {
/// @brief 形状の条件 (頂点・インデックスの形式、三角形の数、標準 PBR の材質があるか) を満たすか。パスには依存しない。
bool HasMeshletCompatibleGeometry(const RenderMeshItem& item, bool skinned)
{
    const auto& mesh = item.Geometry();
    return !(skinned ? !mesh.clusterLod || mesh.vertexStride != sizeof(SkinnedVertex) : mesh.deformedVertexBuffer.IsValid())
        && mesh.vertexBuffer.IsValid() && mesh.indexBuffer.IsValid()
        && item.material.valid
        && mesh.vertexCount != 0 && mesh.indexCount >= (mesh.clusterLod ? CLUSTER_MIN_TRIANGLES : kMeshletMinimumTriangleCount) * 3u
        && mesh.indexCount % 3u == 0 && mesh.vertexPositionOffset == 0
        && HasStandardPbrVariant(item);
}

/// @brief 影のパス (通常の影・マスク付きの影) の候補条件。位置だけを読むので頂点形式の制約はゆるい。
/// @note マスク付きの影はクラスター LOD でアルファや風を持つ材質、通常の影はアルファも風も持たない材質だけが対象になる。
bool IsShadowMeshletCandidate(const RenderMeshItem& item, bool skinned, MeshletDrawPass pass)
{
    const auto& mesh = item.Geometry();
    const bool alphaOrWind = item.material.alphaCutoff > 0.0f
        || MaterialGeometryParameter(item.material, 64u) > 0.0f
        || MaterialGeometryParameter(item.material, 68u) > 0.0f;
    if (mesh.vertexStride < sizeof(math::Vector3) || mesh.vertexStride % sizeof(uint32_t) != 0
        || !IsOpaqueBlend(item.material.capabilities.blend)) {
        return false;
    }
    if (pass == MeshletDrawPass::SHADOW_MASKED) {
        return mesh.clusterLod && alphaOrWind && (skinned || mesh.vertexStride == sizeof(Vertex));
    }
    return !alphaOrWind;
}
} // namespace

bool IsMeshletDrawCandidate(const RenderMeshItem& item, bool skinned, MeshletDrawPass pass)
{
    // メッシュをメッシュシェーダーで描く候補にできるかを判定する。頂点やインデックスの形式、三角形の数、材質の条件 (標準 PBR、不透明、風・アルファの扱いなど) を全て満たす必要がある。
    // pass は GBuffer、影、マスク付きの影のどれか。skinned は骨で変形するメッシュかどうか。
    if (!HasMeshletCompatibleGeometry(item, skinned)) {
        return false;
    }
    if (pass == MeshletDrawPass::GBUFFER) {
        return (skinned || item.Geometry().vertexStride == sizeof(Vertex))
            && item.material.capabilities.gbufferEquivalentShader
            && !item.material.capabilities.advancedLobe
            && item.material.shaderCapabilities.SupportsGBuffer();
    }
    return IsShadowMeshletCandidate(item, skinned, pass);
}

bool CanUseGBufferClusterLod(const RenderObject& object, const RenderMeshItem& item)
{
    // GBuffer の描画でクラスター LOD を使えるかを判定する。LOD のディザや風のパディングが無く、頂点・インデックスの版が 1 で、候補の条件も満たすとき。
    return object.lodDither == 0.0f && object.leafWindBoundsPadding >= 0.0f
        && item.Geometry().vertexContentVersion == 1u && item.Geometry().indexContentVersion == 1u
        && HasClusterLodMaterial(item) && IsMeshletDrawCandidate(item, object.skinned, MeshletDrawPass::GBUFFER);
}

} // namespace fbzz::renderer
