/// @file    MeshletTerrainCone.cpp
/// @brief   地形の meshlet の「法線の円錐」(裏向きの meshlet を GPU で捨てるための軸と角度) を求める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "MeshletInternal.hpp"

#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace fbzz::renderer::meshlet_detail {

namespace {

/// @brief 地形の meshlet の円錐を作る途中経過。頂点の位置、三角形ごとの法線、その合計をまとめる。
struct ConeGeometry {
    std::array<math::Vector3, kMaximumMeshletVertices> positions;  ///< meshlet が参照する頂点の位置。
    std::array<math::Vector3, kMaximumMeshletPrimitives> normals;  ///< 三角形ごとの正規化済みの法線。
    math::Vector3 normalSum{};  ///< 法線の合計。向きが円錐の軸の元になる。
    float coordinateMagnitude = 1.0f;  ///< 座標成分の絶対値の最大 (下限 1)。判定の余裕の尺度に使う。
};

/// @brief 円錐の軸と、その軸を使う計算の基準点・余裕。
struct ConeFrame {
    math::Vector3 axis;  ///< 量子化して戻した円錐の軸。長さは 1 とは限らない。
    int32_t axisX = 0;  ///< 軸 x を -127〜127 に量子化した値。
    int32_t axisY = 0;  ///< 軸 y を -127〜127 に量子化した値。
    int32_t axisZ = 0;  ///< 軸 z を -127〜127 に量子化した値。
    math::Vector3 center;  ///< meshlet の境界ボックスの中心。ここから軸の逆向きへ進んだ点を頂点 (apex) とする。
    float planeGuard = 0.0f;  ///< 面の表裏判定に足す余裕。座標の大きさに比例させる。
};

/// @brief 円錐の計算で使う数値の余裕。float の丸め誤差の 128 倍を、「ほぼ 0」とみなす閾値にする。
constexpr float kConeGuard = 128.0f * std::numeric_limits<float>::epsilon();

/// @brief meshlet の頂点の位置を読み、座標の大きさの最大も求める。壊れた位置があれば false。
[[nodiscard]] bool ReadConePositions(const WorkingMeshlet& meshlet, const uint8_t* vertexData,
                                     uint32_t vertexStride, ConeGeometry& geometry)
{
    for (size_t vertex = 0; vertex < meshlet.vertices.size(); ++vertex) {
        float xyz[3];
        if (!ReadPosition(vertexData, vertexStride, meshlet.vertices[vertex], xyz)) {
            return false;
        }
        geometry.positions[vertex] = {xyz[0], xyz[1], xyz[2]};
        for (float value : xyz) {
            geometry.coordinateMagnitude = std::max(geometry.coordinateMagnitude, std::abs(value));
        }
    }
    return true;
}

/// @brief 三角形ごとの向き付き法線を求めて合計する。小さすぎる・潰れた三角形があれば false。
[[nodiscard]] bool AccumulateConeNormals(const WorkingMeshlet& meshlet, ConeGeometry& geometry)
{
    using math::Vector3;
    for (size_t primitive = 0; primitive < meshlet.primitives.size(); ++primitive) {
        const auto& indices = meshlet.primitives[primitive];
        const auto p0 = geometry.positions[indices[0]];
        const auto p1 = geometry.positions[indices[1]];
        const auto p2 = geometry.positions[indices[2]];
        // 向き付きの法線は double で求める。float だと、ほぼ平行な辺どうしの外積で桁落ちして、円錐が不正に狭くなることがあるため。
        const double ax = static_cast<double>(p1.x) - p0.x;
        const double ay = static_cast<double>(p1.y) - p0.y;
        const double az = static_cast<double>(p1.z) - p0.z;
        const double bx = static_cast<double>(p2.x) - p0.x;
        const double by = static_cast<double>(p2.y) - p0.y;
        const double bz = static_cast<double>(p2.z) - p0.z;
        const double nx = ay * bz - az * by;
        const double ny = az * bx - ax * bz;
        const double nz = ax * by - ay * bx;
        const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
        const double edgeScale = std::max(ax * ax + ay * ay + az * az, bx * bx + by * by + bz * bz);
        // 小さすぎる三角形や潰れた三角形は、変換後に表裏が不安定になりうる。そのときは円錐を作らず (return false)、常に描く側へ倒す。
        if (!std::isfinite(length) || length <= kConeGuard * edgeScale) {
            return false;
        }
        const Vector3 normal{static_cast<float>(nx / length), static_cast<float>(ny / length),
            static_cast<float>(nz / length)};
        geometry.normals[primitive] = normal;
        geometry.normalSum += normal;
    }
    return true;
}

/// @brief 法線の合計の向きを軸にし、1 バイト (-127〜127) に量子化して、軸・中心・余裕をまとめる。
/// @note GPU 側ではこの量子化後の軸を戻して使うので、以降の計算も量子化後の軸で行う。
[[nodiscard]] bool BuildConeFrame(const WorkingMeshlet& meshlet, const ConeGeometry& geometry, ConeFrame& frame)
{
    using math::Vector3;
    const float sumLength = geometry.normalSum.Length();
    if (!std::isfinite(sumLength) || sumLength <= kConeGuard) {
        return false;
    }
    const auto unitAxis = geometry.normalSum / sumLength;
    const auto quantizeAxis = [](float component) {
        return static_cast<int32_t>(std::lround(std::clamp(component, -1.0f, 1.0f) * 127.0f));
    };
    frame.axisX = quantizeAxis(unitAxis.x);
    frame.axisY = quantizeAxis(unitAxis.y);
    frame.axisZ = quantizeAxis(unitAxis.z);
    constexpr float axisScale = 1.0f / 127.0f;
    frame.axis = Vector3{static_cast<float>(frame.axisX) * axisScale, static_cast<float>(frame.axisY) * axisScale,
        static_cast<float>(frame.axisZ) * axisScale};
    const Vector3 low{meshlet.boundsMin[0], meshlet.boundsMin[1], meshlet.boundsMin[2]};
    const Vector3 high{meshlet.boundsMax[0], meshlet.boundsMax[1], meshlet.boundsMax[2]};
    // meshlet の境界ボックスの中心。ここから軸の逆向きへ apexDistance だけ進んだ点を頂点 (apex) とする。
    frame.center = low * 0.5f + high * 0.5f;
    frame.planeGuard = kConeGuard * geometry.coordinateMagnitude;
    return true;
}

/// @brief 全三角形が軸と十分に同じ向きかを確かめ、軸と法線の外積の最大 (cutoff の元) と、頂点を全三角形の裏側へ置くための距離を求める。
[[nodiscard]] bool MeasureCone(const WorkingMeshlet& meshlet, const ConeGeometry& geometry,
                               const ConeFrame& frame, float& maxCross, float& apexDistance)
{
    using math::Vector3;
    for (size_t primitive = 0; primitive < meshlet.primitives.size(); ++primitive) {
        const auto normal = geometry.normals[primitive];
        const auto point = geometry.positions[meshlet.primitives[primitive][0]];
        const float facing = Vector3::Dot(frame.axis, normal);
        if (!std::isfinite(facing) || facing <= 0.1f) {
            return false;
        }
        // 量子化して戻した軸は長さが 1 とは限らない。ただし外積の大きさが内積と同じ尺度で出るので、cutoff はそのまま整合する。
        maxCross = std::max(maxCross, Vector3::Cross(frame.axis, normal).Length());
        const float distance = (Vector3::Dot(frame.center - point, normal) + frame.planeGuard) / facing;
        if (!std::isfinite(distance)) {
            return false;
        }
        apexDistance = std::max(apexDistance, distance);
    }
    return true;
}

/// @brief 頂点 (apex) が全三角形の裏側にあるかを確かめる。
/// @note シェーダーが「掛け算と引き算」を FMA (融合積和) にまとめても、別々に計算しても、証明が崩れないよう、両方の計算で確かめる。
[[nodiscard]] bool IsApexBehindAllFaces(const WorkingMeshlet& meshlet, const ConeGeometry& geometry,
                                        const ConeFrame& frame, float apexDistance)
{
    using math::Vector3;
    const auto apex = frame.center - frame.axis * apexDistance;
    const Vector3 fusedApex{std::fma(-frame.axis.x, apexDistance, frame.center.x),
        std::fma(-frame.axis.y, apexDistance, frame.center.y), std::fma(-frame.axis.z, apexDistance, frame.center.z)};
    for (size_t primitive = 0; primitive < meshlet.primitives.size(); ++primitive) {
        const auto point = geometry.positions[meshlet.primitives[primitive][0]];
        const float side = Vector3::Dot(apex - point, geometry.normals[primitive]);
        const float fusedSide = Vector3::Dot(fusedApex - point, geometry.normals[primitive]);
        if (!std::isfinite(side) || side > -0.5f * frame.planeGuard
            || !std::isfinite(fusedSide) || fusedSide > -0.5f * frame.planeGuard) {
            return false;
        }
    }
    return true;
}

} // namespace


/// @note 頂点 (apex) は、集めたすべての三角形の面の「裏側」に置く。こうすると、視点が頂点より手前から見て全部裏向きなら、meshlet 丸ごとを 1 回の判定で捨てられる (透視投影でも成り立つ)。
/// @see https://github.com/zeux/meshoptimizer/blob/master/src/meshoptimizer.h meshopt_Bounds cone culling contract.
// 地形の meshlet の法線の円錐を作る。流れは、(1) 頂点の位置を読む、(2) 三角形ごとの法線を求めて平均を軸にする、
// (3) 軸と各法線の角度の広がりから cutoff を決める、(4) 頂点 (apex) が全三角形の裏側にあることを確かめる。
// どこかで安全に決められなければ false を返し、その meshlet は円錐による判定を受けない (常に描く)。
[[nodiscard]] bool BuildTerrainNormalCone(const WorkingMeshlet& meshlet, const uint8_t* vertexData,
                                         uint32_t vertexStride, TerrainNormalCone& out)
{
    ConeGeometry geometry;
    if (!ReadConePositions(meshlet, vertexData, vertexStride, geometry) || !AccumulateConeNormals(meshlet, geometry)) {
        return false;
    }
    ConeFrame frame;
    if (!BuildConeFrame(meshlet, geometry, frame)) {
        return false;
    }
    float maxCross = 0.0f;
    float apexDistance = 0.0f;
    if (!MeasureCone(meshlet, geometry, frame, maxCross, apexDistance)
        || !IsApexBehindAllFaces(meshlet, geometry, frame, apexDistance)) {
        return false;
    }
    // cutoff を 0〜255 に量子化する (切り上げて、判定が緩い側に倒れるようにする)。255 以上は円錐が広すぎて役に立たないので使わない。
    const uint32_t cutoff = static_cast<uint32_t>(std::ceil((maxCross + kConeGuard) * 255.0f));
    if (cutoff >= 255u) {
        return false;
    }
    // 符号付きの成分を、下位 8 ビットだけ取り出して詰める (軸 x/y/z と cutoff を 1 つの uint32 にまとめる)。
    const auto axisByte = [](int32_t component) { return static_cast<uint32_t>(component) & 0xffu; };
    out = {axisByte(frame.axisX) | (axisByte(frame.axisY) << 8u) | (axisByte(frame.axisZ) << 16u) | (cutoff << 24u), apexDistance};
    return true;
}

} // namespace fbzz::renderer::meshlet_detail
