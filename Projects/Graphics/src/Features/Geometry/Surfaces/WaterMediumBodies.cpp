/// @file    WaterMediumBodies.cpp
/// @brief   水中媒質の水域候補の検査 (入力の有効性・視錐台・ビュー範囲への切り詰め・除外領域とプルームの収集)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumPlan.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::renderer::water_medium {
namespace {
[[nodiscard]] bool ComputeWorldSurfaceYBounds(const RenderWaterInput& input,
                                              float& outMinimumY,
                                              float& outMaximumY)
{
    // 水面の箱 (ローカル空間) の 8 つの角をワールド空間へ変換し、水面の高さ (Y) の最小・最大を求める。媒質の水面の高さも含める。数値が不正なら偽を返す。
    outMinimumY = std::numeric_limits<float>::infinity();
    outMaximumY = -std::numeric_limits<float>::infinity();
    for (uint32_t corner = 0u; corner < 8u; ++corner) {
        const math::Vector3 local{
            (corner & 1u) != 0u ? input.aabbMax.x : input.aabbMin.x,
            (corner & 2u) != 0u ? input.aabbMax.y : input.aabbMin.y,
            (corner & 4u) != 0u ? input.aabbMax.z : input.aabbMin.z
        };
        const math::Vector4 world = input.constants.worldMatrix * math::Vector4{ local.x, local.y, local.z, 1.0f };
        if (!IsFinite(world) || std::abs(world.w) <= 1.0e-7f) {
            return false;
        }
        const float worldY = world.y / world.w;
        if (!IsFinite(worldY)) {
            return false;
        }
        outMinimumY = (std::min)(outMinimumY, worldY);
        outMaximumY = (std::max)(outMaximumY, worldY);
    }
    outMinimumY = (std::min)(outMinimumY, input.medium.surfaceY);
    outMaximumY = (std::max)(outMaximumY, input.medium.surfaceY);
    return IsFinite(outMinimumY) && IsFinite(outMaximumY) && outMaximumY >= outMinimumY;
}

[[nodiscard]] bool ComputeWorldAabb(const WaterMediumExclusionInput& exclusion, Bounds3& outBounds)
{
    // 水に入らない領域 (排除ボックス: 水の中でも水が無い乾いた空間) を、ワールド空間でその領域を囲む、軸に平行な箱へ変換する。
    // 領域はワールドからローカルへの変換 (3×3 の行列と平行移動) で表されているので、逆行列を求めて、ローカルの箱の半径とともにワールドの範囲を計算する。行列式が小さすぎる (逆行列が無い) ときは偽を返す。
    if (!IsFinite(exclusion.worldToLocalRows) || !IsFinite(exclusion.halfExtent)
        || exclusion.halfExtent.x < 0.0f || exclusion.halfExtent.y < 0.0f
        || exclusion.halfExtent.z < 0.0f) {
        return false;
    }

    const double matrix[3][3] = {
        { exclusion.worldToLocalRows[0].x, exclusion.worldToLocalRows[0].y, exclusion.worldToLocalRows[0].z },
        { exclusion.worldToLocalRows[1].x, exclusion.worldToLocalRows[1].y, exclusion.worldToLocalRows[1].z },
        { exclusion.worldToLocalRows[2].x, exclusion.worldToLocalRows[2].y, exclusion.worldToLocalRows[2].z }
    };
    const double translation[3] = { exclusion.worldToLocalRows[0].w,
                                    exclusion.worldToLocalRows[1].w,
                                    exclusion.worldToLocalRows[2].w };
    // 3×3 行列の行列式を求める。0 に近いと逆行列が作れず、箱がつぶれているので使えない。
    const double determinant = matrix[0][0] * (matrix[1][1] * matrix[2][2] - matrix[1][2] * matrix[2][1])
        - matrix[0][1] * (matrix[1][0] * matrix[2][2] - matrix[1][2] * matrix[2][0])
        + matrix[0][2] * (matrix[1][0] * matrix[2][1] - matrix[1][1] * matrix[2][0]);
    if (!std::isfinite(determinant) || std::abs(determinant) <= 1.0e-24) {
        return false;
    }

    const double inverseDeterminant = 1.0 / determinant;
    // 逆行列を、余因子 (小行列の行列式) の転置を行列式で割って求める。
    const double inverse[3][3] = {
        { (matrix[1][1] * matrix[2][2] - matrix[1][2] * matrix[2][1]) * inverseDeterminant,
          (matrix[0][2] * matrix[2][1] - matrix[0][1] * matrix[2][2]) * inverseDeterminant,
          (matrix[0][1] * matrix[1][2] - matrix[0][2] * matrix[1][1]) * inverseDeterminant },
        { (matrix[1][2] * matrix[2][0] - matrix[1][0] * matrix[2][2]) * inverseDeterminant,
          (matrix[0][0] * matrix[2][2] - matrix[0][2] * matrix[2][0]) * inverseDeterminant,
          (matrix[0][2] * matrix[1][0] - matrix[0][0] * matrix[1][2]) * inverseDeterminant },
        { (matrix[1][0] * matrix[2][1] - matrix[1][1] * matrix[2][0]) * inverseDeterminant,
          (matrix[0][1] * matrix[2][0] - matrix[0][0] * matrix[2][1]) * inverseDeterminant,
          (matrix[0][0] * matrix[1][1] - matrix[0][1] * matrix[1][0]) * inverseDeterminant }
    };
    const double halfExtent[3] = { exclusion.halfExtent.x, exclusion.halfExtent.y, exclusion.halfExtent.z };
    double minimum[3] = {};
    double maximum[3] = {};
    // 軸ごとに、箱の中心 (逆変換の平行移動) と、半径 (逆行列の各成分の絶対値 × ローカルの半径の合計) を求める。回転しても漏れなく囲える。
    for (uint32_t axis = 0; axis < 3u; ++axis) {
        double center = 0.0;
        double extent = 0.0;
        for (uint32_t localAxis = 0; localAxis < 3u; ++localAxis) {
            center -= inverse[axis][localAxis] * translation[localAxis];
            extent += std::abs(inverse[axis][localAxis]) * halfExtent[localAxis];
        }
        minimum[axis] = center - extent;
        maximum[axis] = center + extent;
        if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis])) {
            return false;
        }
    }
    outBounds.minimum = { static_cast<float>(minimum[0]), static_cast<float>(minimum[1]), static_cast<float>(minimum[2]) };
    outBounds.maximum = { static_cast<float>(maximum[0]), static_cast<float>(maximum[1]), static_cast<float>(maximum[2]) };
    return IsFinite(outBounds.minimum) && IsFinite(outBounds.maximum);
}

[[nodiscard]] bool Intersects(const Bounds3& left, const math::Vector3& rightMinimum,
                              const math::Vector3& rightMaximum)
{
    // 2 つの軸に平行な箱が重なるかを返す。
    return left.maximum.x >= rightMinimum.x && left.minimum.x <= rightMaximum.x
        && left.maximum.y >= rightMinimum.y && left.minimum.y <= rightMaximum.y
        && left.maximum.z >= rightMinimum.z && left.minimum.z <= rightMaximum.z;
}

[[nodiscard]] bool Intersects(const math::Vector4& sphere, const math::Vector3& minimum,
                              const math::Vector3& maximum)
{
    // 球 (xyz が中心、w が半径) と、軸に平行な箱が重なるかを返す。球の数値が不正なとき (半径が負など) は偽を返す。
    if (!IsFinite(sphere) || sphere.w < 0.0f) {
        return false;
    }
    return sphere.x + sphere.w >= minimum.x && sphere.x - sphere.w <= maximum.x
        && sphere.y + sphere.w >= minimum.y && sphere.y - sphere.w <= maximum.y
        && sphere.z + sphere.w >= minimum.z && sphere.z - sphere.w <= maximum.z;
}

}

/// @brief 水中描画向けの検索境界と GPU 定数を作れる水域か確認する。
/// @param[in] input 水域の境界、変換と光学パラメーター。
/// @return パックに使う値が有限で、境界と距離の範囲が成立する場合は true。
[[nodiscard]] bool HasValidSource(const RenderWaterInput& input)
{
    // 水域の情報が、水中の描画のための検索範囲と、GPU の定数を作れる内容かを確かめる。数値がすべて有限で、範囲や距離が成り立つときだけ真を返す。
    const WaterMediumInput& medium = input.medium;
    // 空間グリッド (検索用の格子) に登録するため、ワールドの XZ の両方向に幅が要る。
    // 空間グリッドに登録するには、ワールド XZ の両方向に幅が必要になる。
    const auto& worldBounds = medium.worldBoundsXZ;
    const bool validWorldBounds = IsFinite(worldBounds)
        && worldBounds.z > worldBounds.x && worldBounds.w > worldBounds.y;
    if (!validWorldBounds || !IsFinite(medium.worldToLocalRows)) {
        return false;
    }

    // GPU の表に入れる、光の吸収・散乱の係数と、水深の値が有限かを確かめる。
    // GPU テーブルに格納する光学係数と水深の値が有限か確かめる。
    if (!IsFinite(medium.absorptionPhaseG) || !IsFinite(medium.scatteringLight)) {
        return false;
    }
    const bool finiteDepthRange = IsFinite(medium.surfaceY) && IsFinite(medium.bottomY)
        && IsFinite(medium.depthLimit) && IsFinite(medium.maxDistance) && IsFinite(medium.transitionDepth);
    if (!finiteDepthRange || !IsFinite(medium.causticsIntensity) || !IsFinite(medium.distortion)) {
        return false;
    }

    // 水面の形から検索範囲を作るので、変換・ローカルの箱・波による変位の余白が正しいかを確かめる。
    // 水面形状から検索境界を作るため、変換とローカル境界、変位の余白を確認する。
    const bool finiteSurfaceGeometry = IsFinite(medium.localHalfExtent) && IsFinite(input.constants.worldMatrix)
        && IsFinite(input.aabbMin) && IsFinite(input.aabbMax);
    if (!finiteSurfaceGeometry) {
        return false;
    }
    const bool validMargins = IsFinite(input.margin.horizontal) && IsFinite(input.margin.vertical)
        && input.margin.horizontal >= 0.0f && input.margin.vertical >= 0.0f;
    if (!validMargins) {
        return false;
    }
    const bool orderedLocalBounds = input.aabbMin.x <= input.aabbMax.x && input.aabbMin.y <= input.aabbMax.y
        && input.aabbMin.z <= input.aabbMax.z;
    if (!orderedLocalBounds) {
        return false;
    }

    const bool validDepthRange = medium.depthLimit >= 0.0f && medium.bottomY <= medium.surfaceY + 1.0e-3f
        && medium.maxDistance >= 0.0f;
    if (!validDepthRange || medium.localHalfExtent.x < 0.0f || medium.localHalfExtent.y < 0.0f) {
        return false;
    }

    // 端の値が有限でも、その差 (格子のセルの幅を求めるのに使う) が桁あふれして無限になることがある。差も確かめる。
    // 端点が有限でも、グリッドのセル幅を求める差分がオーバーフローする場合がある。
    return IsFinite(worldBounds.z - worldBounds.x) && IsFinite(worldBounds.w - worldBounds.y);
}

bool BodyCandidate::BuildQueryBounds(const RenderWaterInput& input)
{
    // 水域 1 つについて、水中の検索範囲 (ほかの物がこの水域の影響を受けるかを調べる範囲) と、物理的な高さの範囲を作る。範囲が成り立てば真を返す。
    // 範囲は、水面の高さの最小・最大、水深の限界、底の高さ、光が届く最大距離から決める。波による高さの変化も、余白として加える。
    float surfaceMinimumY = 0.0f;
    float surfaceMaximumY = 0.0f;
    if (!ComputeWorldSurfaceYBounds(input, surfaceMinimumY, surfaceMaximumY)) {
        return false;
    }
    const WaterMediumInput& mediumInput = input.medium;
    const auto& worldY = input.constants.worldMatrix.m[1];
    const float verticalMargin = input.margin.vertical * (std::max)(1.0f, std::abs(worldY[1]))
        + input.margin.horizontal * (std::abs(worldY[0]) + std::abs(worldY[2]));
    const float displacement = (std::max)(std::abs(surfaceMinimumY - mediumInput.surfaceY),
        std::abs(surfaceMaximumY - mediumInput.surfaceY)) + verticalMargin;
    if (IsFinite(displacement)) {
        this->certifiedDisplacement = displacement + 1.0f;
    }
    const float verticalReach = mediumInput.maxDistance;
    this->physicalMinimumY = (std::min)(surfaceMinimumY - verticalMargin - mediumInput.depthLimit, mediumInput.bottomY);
    this->physicalMaximumY = surfaceMaximumY + verticalMargin;
    this->queryMinimum = { this->bounds.x,
        (std::min)(surfaceMinimumY - mediumInput.depthLimit, mediumInput.bottomY) - verticalReach,
        this->bounds.y };
    this->queryMaximum = { this->bounds.z, surfaceMaximumY + verticalReach, this->bounds.w };
    return IsFinite(this->queryMinimum) && IsFinite(this->queryMaximum)
        && this->queryMaximum.x >= this->queryMinimum.x
        && this->queryMaximum.y >= this->queryMinimum.y
        && this->queryMaximum.z >= this->queryMinimum.z;
}

bool BodyCandidate::GatherRelevantFeatures()
{
    // 水域の検索範囲に入る、排除ボックス (水の無い領域) と、プルーム (濁りなどが広がる球状の領域) だけを集める。1 つの水域が持てる数には上限があり、超えたら偽を返す。
    const WaterMediumInput& mediumInput = *this->medium;
    this->exclusionIndices.clear();
    this->plumeIndices.clear();
    for (size_t index = 0; index < mediumInput.exclusions.size(); ++index) {
        Bounds3 exclusionBounds;
        if (!ComputeWorldAabb(mediumInput.exclusions[index], exclusionBounds)) {
            return false;
        }
        if (!Intersects(exclusionBounds, this->queryMinimum, this->queryMaximum)) {
            continue;
        }
        this->exclusionIndices.push_back(static_cast<uint32_t>(index));
        if (this->exclusionIndices.size() > MAXIMUM_BOXES_PER_BODY) {
            return false;
        }
    }
    for (size_t index = 0; index < mediumInput.plumes.size(); ++index) {
        const WaterMediumPlumeInput& plume = mediumInput.plumes[index];
        if (!IsFinite(plume.worldPositionRadius) || !IsFinite(plume.scatteringDensity)
            || plume.worldPositionRadius.w < 0.0f) {
            return false;
        }
        if (!Intersects(plume.worldPositionRadius, this->queryMinimum, this->queryMaximum)) {
            continue;
        }
        this->plumeIndices.push_back(static_cast<uint32_t>(index));
        if (this->plumeIndices.size() > MAXIMUM_PLUMES_PER_BODY) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ComputeCameraXZBounds(const Camera& camera, math::Vector4& outBounds)
{
    // カメラに映る範囲 (視錐台の 8 つの角) を、ワールド空間へ戻して、水平面 (XZ) での範囲を求める。数値が不正なとき、または範囲の幅が 0 のときは偽を返す。
    const math::Matrix4 inverseViewProjection = math::Matrix4::Inverse(camera.GetViewProjection());
    float minimumX = std::numeric_limits<float>::infinity();
    float minimumZ = std::numeric_limits<float>::infinity();
    float maximumX = -std::numeric_limits<float>::infinity();
    float maximumZ = -std::numeric_limits<float>::infinity();

    for (float clipZ : { 0.0f, 1.0f }) {
        for (float clipY : { -1.0f, 1.0f }) {
            for (float clipX : { -1.0f, 1.0f }) {
                const math::Vector4 world = inverseViewProjection * math::Vector4{ clipX, clipY, clipZ, 1.0f };
                if (!IsFinite(world) || std::abs(world.w) <= 1.0e-7f) {
                    return false;
                }
                const float x = world.x / world.w;
                const float z = world.z / world.w;
                if (!IsFinite(x) || !IsFinite(z)) {
                    return false;
                }
                minimumX = (std::min)(minimumX, x);
                minimumZ = (std::min)(minimumZ, z);
                maximumX = (std::max)(maximumX, x);
                maximumZ = (std::max)(maximumZ, z);
            }
        }
    }
    if (!(maximumX > minimumX) || !(maximumZ > minimumZ)) {
        return false;
    }
    outBounds = { minimumX, minimumZ, maximumX, maximumZ };
    return true;
}

[[nodiscard]] bool IsVisibleInFrustum(const RenderWaterInput& input, const math::Frustum& frustum)
{
    // 水域の範囲 (波と水深の余白を含む) が、視錐台と交差するかを返す。
    const WaterMediumInput& medium = input.medium;
    const float verticalMargin = input.margin.vertical;
    const float horizontalMargin = input.margin.horizontal;
    const float minX = medium.worldBoundsXZ.x - horizontalMargin;
    const float maxX = medium.worldBoundsXZ.z + horizontalMargin;
    const float minZ = medium.worldBoundsXZ.y - horizontalMargin;
    const float maxZ = medium.worldBoundsXZ.w + horizontalMargin;
    float worldSurfaceMinY = 0.0f;
    float worldSurfaceMaxY = 0.0f;
    if (!ComputeWorldSurfaceYBounds(input, worldSurfaceMinY, worldSurfaceMaxY)) {
        return false;
    }
    const float minY = (std::min)(worldSurfaceMinY - medium.depthLimit, medium.bottomY) - verticalMargin;
    const float maxY = worldSurfaceMaxY + verticalMargin;
    const math::Vector3 center{
        static_cast<float>((static_cast<double>(minX) + maxX) * 0.5),
        static_cast<float>((static_cast<double>(minY) + maxY) * 0.5),
        static_cast<float>((static_cast<double>(minZ) + maxZ) * 0.5)
    };
    const math::Vector3 halfExtents{
        (maxX - minX) * 0.5f,
        (maxY - minY) * 0.5f,
        (maxZ - minZ) * 0.5f
    };
    return IsFinite(center) && IsFinite(halfExtents) && frustum.IntersectsAABB(center, halfExtents);
}

[[nodiscard]] bool ClipToViewAndLightRange(const WaterMediumInput& medium,
                                           const math::Vector4& viewBounds,
                                           float horizontalMargin,
                                           math::Vector4& outBounds)
{
    // 水域の範囲を、カメラから見える範囲と、光が届く距離で絞り込む。絞り込んだ範囲が小さすぎれば、描く必要がないので偽を返す。
    const double expansion = static_cast<double>((std::max)(medium.maxDistance, 0.0f))
        + static_cast<double>((std::max)(horizontalMargin, 0.0f));
    const double minX = (std::max)(static_cast<double>(medium.worldBoundsXZ.x) - horizontalMargin,
        static_cast<double>(viewBounds.x) - expansion);
    const double minZ = (std::max)(static_cast<double>(medium.worldBoundsXZ.y) - horizontalMargin,
        static_cast<double>(viewBounds.y) - expansion);
    const double maxX = (std::min)(static_cast<double>(medium.worldBoundsXZ.z) + horizontalMargin,
        static_cast<double>(viewBounds.z) + expansion);
    const double maxZ = (std::min)(static_cast<double>(medium.worldBoundsXZ.w) + horizontalMargin,
        static_cast<double>(viewBounds.w) + expansion);
    if (!(maxX - minX > MINIMUM_BOUNDS_SPAN) || !(maxZ - minZ > MINIMUM_BOUNDS_SPAN)) {
        return false;
    }
    outBounds = { static_cast<float>(minX), static_cast<float>(minZ),
                  static_cast<float>(maxX), static_cast<float>(maxZ) };
    return IsFinite(outBounds) && outBounds.z > outBounds.x && outBounds.w > outBounds.y;
}
}
