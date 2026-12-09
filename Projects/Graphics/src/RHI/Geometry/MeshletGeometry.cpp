/// @file    MeshletGeometry.cpp
/// @brief   静的な形状を meshlet (小さな三角形の束) に分け、その結果のキャッシュの寿命を管理する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include "StaticClusterLod.hpp"

#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {

namespace {

// meshlet とキャッシュの上限値。
// 1 meshlet が持てる頂点数・三角形数。局所番号を uint8 で持ち、1 つのグループとして GPU の 1 スレッドグループで処理するための小さな単位。
// 64 頂点・126 三角形は NVIDIA が推奨する上限。三角形の索引は 128 バイト単位で確保され、先頭 4 バイトを三角形の数に使うので、
// 3 x 126 + 4 = 382 バイトがちょうど 3 ブロック (384 バイト) に収まる。127 個にすると次のブロックへはみ出す。
// @see https://developer.nvidia.com/blog/introduction-turing-mesh-shaders/ Introduction to Turing Mesh Shaders
constexpr uint32_t kMaximumMeshletVertices = 64;
constexpr uint32_t kMaximumMeshletPrimitives = 126;
// 1 つのジオメトリが持てる meshlet 数の上限。
constexpr uint32_t kMaximumMeshletCount = 65535;
// 1 つのブロブ (記述子 + 頂点参照 + 三角形の表) の最大バイト数と、キャッシュ全体の最大バイト数・最大件数。メモリの使いすぎを防ぐ。
constexpr size_t kMaximumBlobBytes = 256u * 1024u * 1024u;
constexpr size_t kMaximumCacheBytes = 512u * 1024u * 1024u;
constexpr size_t kMaximumCacheEntries = 2048;
// 「まだ meshlet 内の番号が決まっていない頂点」の印。局所番号は uint8 なので、その最大値 (255) を使う (上限は 64 頂点なので本物の番号とは重ならない)。
constexpr uint8_t kUnassignedLocalIndex = (std::numeric_limits<uint8_t>::max)();
// 地形の頂点 1 つぶんのバイト数。地形はバッファの大きさから頂点数を逆算する。
constexpr uint32_t kTerrainVertexStride = 44;
static_assert(sizeof(std::array<uint32_t, 3>) == 12);

// 組み立て中の meshlet。三角形を 1 つずつ足し、上限に達したら確定させて次の meshlet を始める。
struct WorkingMeshlet {
    std::vector<uint32_t> vertices;  ///< meshlet が参照する頂点番号。
    std::vector<std::array<uint32_t, 3>> primitives;  ///< meshlet の三角形 (meshlet 内の頂点番号の組)。
    std::array<float, 3> boundsMin{
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)() };
    std::array<float, 3> boundsMax{
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)() };
};

// 確定した meshlet の記述子と、頂点参照・三角形の表の中での位置 (要素単位)。
// 最後に表の大きさが決まってからバイト位置へ直すので、それまでは要素番号で持つ。
struct StagedDescriptor {
    MeshletDescriptor descriptor{};
    uint32_t vertexLookupElementOffset = 0;
    uint32_t primitiveElementOffset = 0;
};

// 地形の meshlet の「法線の円錐」。軸と cutoff を 8 ビットずつ詰めた値 + 頂点までの距離。GPU 側で、裏向きの meshlet を捨てる判定 (cone culling) に使う。
struct TerrainNormalCone {
    uint32_t packedAxisCutoff;
    float apexDistance;
};

// 掛け算が size_t であふれないか確かめてから計算する。あふれるなら false。サイズ計算の安全のため。
[[nodiscard]] bool CheckedMultiply(size_t left, size_t right, size_t& out)
{
    if (left != 0 && right > (std::numeric_limits<size_t>::max)() / left) {
        return false;
    }
    out = left * right;
    return true;
}

// 足し算が size_t であふれないか確かめてから計算する。あふれるなら false。
[[nodiscard]] bool CheckedAdd(size_t left, size_t right, size_t& out)
{
    if (right > (std::numeric_limits<size_t>::max)() - left) {
        return false;
    }
    out = left + right;
    return true;
}

// meshlet の境界ボックス (AABB) を、この頂点の位置を含むように広げる。
void IncludePosition(WorkingMeshlet& meshlet, const float position[3])
{
    for (size_t axis = 0; axis < 3; ++axis) {
        meshlet.boundsMin[axis] = (std::min)(meshlet.boundsMin[axis], position[axis]);
        meshlet.boundsMax[axis] = (std::max)(meshlet.boundsMax[axis], position[axis]);
    }
}

// 組み立て中の meshlet を空に戻す (境界ボックスも「何も含まない」状態へ)。
void ResetWorkingMeshlet(WorkingMeshlet& meshlet)
{
    meshlet.vertices.clear();
    meshlet.primitives.clear();
    meshlet.boundsMin = {
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)() };
    meshlet.boundsMax = {
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)() };
}

// 頂点バッファから、頂点番号の位置 (先頭の float 3 つ) を読む。NaN や無限大が混じっていれば false (壊れた頂点を meshlet に入れないため)。
[[nodiscard]] bool ReadPosition(const uint8_t* vertexData, uint32_t vertexStride,
                                uint32_t vertexIndex, float position[3])
{
    const size_t offset = static_cast<size_t>(vertexIndex) * vertexStride;
    std::memcpy(position, vertexData + offset, sizeof(float) * 3);
    return std::isfinite(position[0]) && std::isfinite(position[1]) &&
           std::isfinite(position[2]);
}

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

// ブロブ用のバッファをまとめて解放する。キャッシュのロックを外した後で呼ぶ (解放がロックの中で他の処理を呼ばないように)。
void ReleaseBlobs(ResourceRegistry& resources,
                  const std::vector<ResourceHandle<BufferTag>>& handles)
{
    for (ResourceHandle<BufferTag> handle : handles) {
        if (handle.IsValid()) {
            resources.Release(handle);
        }
    }
}

// 頂点・インデックスバッファの中身が、構築を始めたときの版 (contentVersion) のままかを確かめる。構築中に書き換えられていたら false。
[[nodiscard]] bool SameInputVersions(const BufferResourceMetadata& vertexMetadata,
                                     const BufferResourceMetadata& indexMetadata,
                                     uint64_t vertexVersion, uint64_t indexVersion)
{
    return vertexMetadata.contentVersion == vertexVersion &&
           indexMetadata.contentVersion == indexVersion;
}

// すべての meshlet の記述子から、ジオメトリ全体の境界ボックスを求める。値が壊れている (NaN、最小が最大より大きい) と false。
[[nodiscard]] bool CalculateAggregateBounds(const std::vector<uint8_t>& blob,
                                            uint32_t meshletCount,
                                            std::array<float, 3>& outMin,
                                            std::array<float, 3>& outMax)
{
    // 先頭に meshlet の記述子 (descriptor) が meshletCount 個ならんでいる。その分のバイト数がブロブに収まっているかを確かめる。
    size_t descriptorBytes = 0;
    if (meshletCount == 0 ||
        !CheckedMultiply(meshletCount, sizeof(MeshletDescriptor), descriptorBytes) ||
        descriptorBytes > blob.size()) {
        return false;
    }

    std::array<float, 3> boundsMin{
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)(),
        (std::numeric_limits<float>::max)() };
    std::array<float, 3> boundsMax{
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)(),
        (std::numeric_limits<float>::lowest)() };
    for (uint32_t meshletIndex = 0; meshletIndex < meshletCount; ++meshletIndex) {
        MeshletDescriptor descriptor{};
        const size_t descriptorOffset = static_cast<size_t>(meshletIndex) * sizeof(descriptor);
        std::memcpy(&descriptor, blob.data() + descriptorOffset, sizeof(descriptor));
        for (size_t axis = 0; axis < boundsMin.size(); ++axis) {
            if (!std::isfinite(descriptor.boundsMin[axis]) ||
                !std::isfinite(descriptor.boundsMax[axis]) ||
                descriptor.boundsMin[axis] > descriptor.boundsMax[axis]) {
                return false;
            }
            boundsMin[axis] = (std::min)(boundsMin[axis], descriptor.boundsMin[axis]);
            boundsMax[axis] = (std::max)(boundsMax[axis], descriptor.boundsMax[axis]);
        }
    }
    outMin = boundsMin;
    outMax = boundsMax;
    return true;
}

/// @brief BuildMeshlets への入力一式。頂点・インデックスのバイト列と、構築の種類 (地形の円錐・クラスター境界) を渡す。
struct MeshletSource {
    const uint8_t* vertexData = nullptr;  ///< 頂点のバイト列。各頂点の先頭に位置の xyz が並ぶ。
    size_t vertexDataBytes = 0;  ///< vertexData の大きさ [byte]。
    uint32_t vertexCount = 0;  ///< 頂点数。
    uint32_t vertexStride = 0;  ///< 頂点 1 つぶんの間隔 [byte]。12 以上で 4 の倍数。
    const uint8_t* indexData = nullptr;  ///< uint32 の三角形インデックス列。
    size_t indexDataBytes = 0;  ///< indexData の大きさ [byte]。
    uint32_t indexCount = 0;  ///< インデックス数。0 より大きい 3 の倍数。
    bool terrainCones = false;  ///< 地形の法線の円錐を記述子へ詰めるか。
    std::span<const StaticClusterRange> clusterRanges;  ///< クラスター (LOD の単位) ごとのインデックス範囲。空ならクラスター境界で切らない。
};

/// @brief ブロブの内訳 (記述子・頂点参照表・三角形表のバイト数と合計)。
struct BlobLayout {
    size_t descriptorBytes = 0;  ///< 記述子の表のバイト数。
    size_t lookupBytes = 0;  ///< 頂点参照表のバイト数。
    size_t primitiveBytes = 0;  ///< 三角形表のバイト数。
    size_t totalBytes = 0;  ///< 3 つの合計。
};

/// @brief 3 つの表の要素数からブロブの内訳を求める。掛け算・足し算が size_t であふれるなら false。
[[nodiscard]] bool MeasureBlob(size_t descriptorCount, size_t lookupCount, size_t primitiveCount, BlobLayout& layout)
{
    return CheckedMultiply(descriptorCount, sizeof(MeshletDescriptor), layout.descriptorBytes)
        && CheckedMultiply(lookupCount, sizeof(uint32_t), layout.lookupBytes)
        && CheckedMultiply(primitiveCount, sizeof(std::array<uint32_t, 3>), layout.primitiveBytes)
        && CheckedAdd(layout.descriptorBytes, layout.lookupBytes, layout.totalBytes)
        && CheckedAdd(layout.totalBytes, layout.primitiveBytes, layout.totalBytes);
}

/// @brief 入力の大きさ・ストライド・インデックス数が妥当か (バッファの範囲に収まり、上限を超えないか) を確かめる。
[[nodiscard]] bool ValidateMeshletSource(const MeshletSource& source)
{
    if (!source.vertexData || !source.indexData || source.vertexCount == 0 || source.vertexStride < 12 ||
        (source.vertexStride & 3u) != 0 ||
        source.indexCount == 0 || source.indexCount % 3 != 0) {
        return false;
    }
    size_t requiredVertexBytes = 0;
    size_t requiredIndexBytes = 0;
    if (!CheckedMultiply(source.vertexCount, source.vertexStride, requiredVertexBytes) ||
        !CheckedMultiply(source.indexCount, sizeof(uint32_t), requiredIndexBytes) ||
        requiredVertexBytes > source.vertexDataBytes || requiredIndexBytes > source.indexDataBytes ||
        requiredVertexBytes > kMaximumBlobBytes ||
        requiredVertexBytes > (std::numeric_limits<uint32_t>::max)() ||
        requiredIndexBytes > kMaximumBlobBytes) {
        return false;
    }
    return source.vertexCount <= kMaximumBlobBytes / sizeof(uint32_t);
}

/// @brief 三角形を 1 つずつ足して meshlet を組み立てる。頂点数 64・三角形数 126 の上限に達するたびに meshlet を確定し、
/// @note 最後に記述子・頂点参照表・三角形表を 1 つのブロブへ詰める。
class MeshletAssembler {
public:
    /// @brief 作業用の表 (元の頂点番号 → 現在の meshlet 内の番号) を、すべて未割り当てで用意する。
    explicit MeshletAssembler(const MeshletSource& source)
        : m_source(source), m_localIndex(source.vertexCount, kUnassignedLocalIndex)
    {
        m_current.vertices.reserve(kMaximumMeshletVertices);
        m_current.primitives.reserve(kMaximumMeshletPrimitives);
        const size_t estimatedMeshletCount = (source.indexCount / 3u + kMaximumMeshletPrimitives - 1u) /
                                             kMaximumMeshletPrimitives;
        m_staged.reserve((std::min)(estimatedMeshletCount, static_cast<size_t>(kMaximumMeshletCount)));
    }

    /// @brief 全三角形を順に足す。クラスターの境目では今の meshlet を確定する (別のクラスターの三角形を混ぜないため)。
    [[nodiscard]] bool AddAllTriangles()
    {
        const auto& ranges = m_source.clusterRanges;
        for (size_t firstIndex = 0; firstIndex < m_source.indexCount; firstIndex += 3) {
            if (!ranges.empty() && firstIndex == ranges[m_clusterRangeIndex].endIndex) {
                if (!Flush()) {
                    return false;
                }
                ++m_clusterRangeIndex;
            }
            uint32_t triangle[3]{};
            std::memcpy(triangle, m_source.indexData + firstIndex * sizeof(uint32_t), sizeof(triangle));
            for (uint32_t vertexIndex : triangle) {
                if (vertexIndex >= m_source.vertexCount) {
                    return false;
                }
            }
            if (!AddTriangle(triangle)) {
                return false;
            }
        }
        return true;
    }

    /// @brief 最後の meshlet を確定し、全体の大きさを検査して、1 つのブロブへ詰める。成功したときだけ出力を書き換える。
    [[nodiscard]] bool Finish(std::vector<uint8_t>& outBlob, uint32_t& outMeshletCount)
    {
        if (!Flush() || m_staged.empty() || m_staged.size() > kMaximumMeshletCount) {
            return false;
        }
        // 32 ビットで表せて、4 の倍数であることも確認する。
        BlobLayout layout;
        if (!MeasureBlob(m_staged.size(), m_vertexLookup.size(), m_primitives.size(), layout)) {
            return false;
        }
        const bool validBlobSize = layout.totalBytes != 0 && layout.totalBytes <= kMaximumBlobBytes
            && layout.totalBytes <= (std::numeric_limits<uint32_t>::max)() && (layout.totalBytes & 3u) == 0;
        std::vector<MeshletDescriptor> descriptors;
        if (!validBlobSize || !ResolveOffsets(layout, descriptors)) {
            return false;
        }
        // 記述子・頂点参照・三角形表を、この順に 1 つのブロブへ詰める。
        std::vector<uint8_t> blob(layout.totalBytes);
        std::memcpy(blob.data(), descriptors.data(), layout.descriptorBytes);
        std::memcpy(blob.data() + layout.descriptorBytes, m_vertexLookup.data(), layout.lookupBytes);
        std::memcpy(blob.data() + layout.descriptorBytes + layout.lookupBytes, m_primitives.data(), layout.primitiveBytes);
        outBlob.swap(blob);
        outMeshletCount = static_cast<uint32_t>(descriptors.size());
        return true;
    }

private:
    /// @brief 組み立て中の meshlet を確定して表へ追加し、作業用の状態を空に戻す。上限を超える・サイズがあふれるなら false。
    bool Flush()
    {
        if (m_current.primitives.empty()) {
            return true;
        }
        if (m_staged.size() >= kMaximumMeshletCount ||
            m_vertexLookup.size() > (std::numeric_limits<uint32_t>::max)() ||
            m_primitives.size() > (std::numeric_limits<uint32_t>::max)()) {
            return false;
        }
        m_staged.push_back(MakeStagedDescriptor());
        m_vertexLookup.insert(m_vertexLookup.end(), m_current.vertices.begin(), m_current.vertices.end());
        m_primitives.insert(m_primitives.end(), m_current.primitives.begin(), m_current.primitives.end());
        BlobLayout layout;
        if (!MeasureBlob(m_staged.size(), m_vertexLookup.size(), m_primitives.size(), layout) ||
            layout.totalBytes > kMaximumBlobBytes) {
            return false;
        }
        for (uint32_t vertexIndex : m_current.vertices) {
            m_localIndex[vertexIndex] = kUnassignedLocalIndex;
        }
        ResetWorkingMeshlet(m_current);
        return true;
    }

    /// @brief 今の meshlet の記述子を作る。表の中の位置は、まだバイトではなく要素番号で持つ。
    StagedDescriptor MakeStagedDescriptor() const
    {
        StagedDescriptor staged{};
        staged.vertexLookupElementOffset = static_cast<uint32_t>(m_vertexLookup.size());
        staged.primitiveElementOffset = static_cast<uint32_t>(m_primitives.size());
        staged.descriptor.vertexCount = static_cast<uint32_t>(m_current.vertices.size());
        staged.descriptor.primitiveCount = static_cast<uint32_t>(m_current.primitives.size());
        for (size_t axis = 0; axis < 3; ++axis) {
            staged.descriptor.boundsMin[axis] = m_current.boundsMin[axis];
            staged.descriptor.boundsMax[axis] = m_current.boundsMax[axis];
        }
        if (m_source.terrainCones) {
            TerrainNormalCone cone;
            if (BuildTerrainNormalCone(m_current, m_source.vertexData, m_source.vertexStride, cone)) {
                // 地形は、バウンディングボックスの 4 つ目の要素 (w、幾何の境界には使わない余白) に円錐の情報を詰める。円錐を使わない通常の静的 meshlet では 0 のまま。
                staged.descriptor.boundsMin[3] = std::bit_cast<float>(cone.packedAxisCutoff);
                staged.descriptor.boundsMax[3] = cone.apexDistance;
            }
        }
        if (!m_source.clusterRanges.empty()) {
            staged.descriptor.boundsMin[3] = std::bit_cast<float>(m_source.clusterRanges[m_clusterRangeIndex].node);
        }
        return staged;
    }

    /// @brief この三角形を足すと、meshlet に何個新しい頂点が増えるかを数える。同じ三角形の中で同じ頂点が重なる場合は 1 回だけ数える。
    uint32_t CountAdditionalVertices(const uint32_t (&triangle)[3]) const
    {
        uint32_t additionalVertices = 0;
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t candidate = triangle[corner];
            if (m_localIndex[candidate] != kUnassignedLocalIndex) {
                continue;
            }
            bool repeated = false;
            for (size_t earlier = 0; earlier < corner; ++earlier) {
                repeated = repeated || triangle[earlier] == candidate;
            }
            if (!repeated) {
                ++additionalVertices;
            }
        }
        return additionalVertices;
    }

    /// @brief 三角形の 3 つの頂点を meshlet 内の番号に直す。初めて出てきた頂点は、位置を読んで番号を振り、境界ボックスも広げる。
    bool ToLocalTriangle(const uint32_t (&triangle)[3], std::array<uint32_t, 3>& localTriangle)
    {
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t vertexIndex = triangle[corner];
            uint8_t local = m_localIndex[vertexIndex];
            if (local == kUnassignedLocalIndex) {
                float position[3]{};
                if (!ReadPosition(m_source.vertexData, m_source.vertexStride, vertexIndex, position)) {
                    return false;
                }
                local = static_cast<uint8_t>(m_current.vertices.size());
                m_localIndex[vertexIndex] = local;
                m_current.vertices.push_back(vertexIndex);
                IncludePosition(m_current, position);
            }
            localTriangle[corner] = local;
        }
        return true;
    }

    /// @brief 三角形を 1 つ足す。三角形数か頂点数が上限を超えるなら、先に今の meshlet を確定して新しく始める。
    bool AddTriangle(const uint32_t (&triangle)[3])
    {
        const uint32_t additionalVertices = CountAdditionalVertices(triangle);
        if (m_current.primitives.size() == kMaximumMeshletPrimitives ||
            m_current.vertices.size() + additionalVertices > kMaximumMeshletVertices) {
            if (!Flush()) {
                return false;
            }
        }
        std::array<uint32_t, 3> localTriangle{};
        if (!ToLocalTriangle(triangle, localTriangle)) {
            return false;
        }
        m_current.primitives.push_back(localTriangle);
        return true;
    }

    /// @brief 記述子に、頂点参照表と三角形表の先頭位置 (ブロブの先頭からのバイト数) を書き込む。表の大きさが決まった今、初めて計算できる。
    bool ResolveOffsets(const BlobLayout& layout, std::vector<MeshletDescriptor>& descriptors) const
    {
        descriptors.reserve(m_staged.size());
        for (const StagedDescriptor& staged : m_staged) {
            const size_t vertexOffset = layout.descriptorBytes +
                static_cast<size_t>(staged.vertexLookupElementOffset) * sizeof(uint32_t);
            const size_t primitiveOffset = layout.descriptorBytes + layout.lookupBytes +
                static_cast<size_t>(staged.primitiveElementOffset) * sizeof(std::array<uint32_t, 3>);
            if (vertexOffset > (std::numeric_limits<uint32_t>::max)() ||
                primitiveOffset > (std::numeric_limits<uint32_t>::max)()) {
                return false;
            }
            MeshletDescriptor descriptor = staged.descriptor;
            descriptor.vertexOffsetBytes = static_cast<uint32_t>(vertexOffset);
            descriptor.primitiveOffsetBytes = static_cast<uint32_t>(primitiveOffset);
            descriptors.push_back(descriptor);
        }
        return true;
    }

    const MeshletSource& m_source;  ///< 構築元の入力。呼び出しの間だけ有効。
    std::vector<StagedDescriptor> m_staged;  ///< 確定済みの meshlet の記述子。
    std::vector<uint32_t> m_vertexLookup;  ///< 確定済みの meshlet が参照する頂点番号を並べた表。
    std::vector<std::array<uint32_t, 3>> m_primitives;  ///< 確定済みの meshlet の三角形 (meshlet 内の頂点番号の組) を並べた表。
    std::vector<uint8_t> m_localIndex;  ///< 元の頂点番号 → 現在の meshlet 内の番号。未割り当ては kUnassignedLocalIndex。
    WorkingMeshlet m_current;  ///< 組み立て中の meshlet。
    size_t m_clusterRangeIndex = 0;  ///< 今のクラスター範囲の番号。
};

// 頂点・インデックスの配列から meshlet のブロブを作る (このファイルの中心の処理)。
// ブロブの並びは [記述子 x N][頂点参照表 (uint32)][三角形表 (局所番号 3 つ)]。cluster 指定があるときは、クラスター (LOD の単位) の境目でも meshlet を切る。
// 呼び出しは、メッシュを初めて描くとき (キャッシュに無いとき) などで、描画前の準備として CPU で行う。
bool BuildMeshlets(const MeshletSource& source, std::vector<uint8_t>& outBlob, uint32_t& outMeshletCount)
{
    if (!ValidateMeshletSource(source)) {
        return false;
    }
    MeshletAssembler assembler(source);
    return assembler.AddAllTriangles() && assembler.Finish(outBlob, outMeshletCount);
}

/// @see https://dev.epicgames.com/documentation/unreal-engine/nanite-technical-details Streaming geometry and always-resident detail.
// クラスター (LOD の単位) の meshlet を、深さごとのページ (64 KiB) に分けて、ストリーミング用の表を作る。
// ページは「同じ深さの meshlet をまとめた塊」で、深さの順に GPU へ読み込めるようにする。
// 手順は、(1) ノードの深さと全体の境界を求める、(2) meshlet を深さごとに分ける、(3) ページへ頂点参照と三角形表を詰め、表に位置を記録する。
void BuildClusterStream(MeshletClusterData& data, std::span<const StaticClusterNode> nodes)
{
    // 1 ページの大きさ。uint32 の個数で数える。
    constexpr size_t PAGE_WORDS = (64u * 1024u) / sizeof(uint32_t);
    std::vector<uint32_t> depths(nodes.size());
    uint32_t maxDepth = 0;
    auto low = nodes.front().boundsMin;
    auto high = nodes.front().boundsMax;
    for (size_t i = nodes.size(); i > 0; --i) {
        const uint32_t parent = nodes[i - 1].parent;
        if (parent != UINT32_MAX) {
            depths[i - 1] = depths[parent] + 1u;
        }
        else {
            const auto& node = nodes[i - 1];
            data.streamRootError = (std::max)(data.streamRootError, node.error);
            low = {(std::min)(low.x, node.boundsMin.x), (std::min)(low.y, node.boundsMin.y),
                (std::min)(low.z, node.boundsMin.z)};
            high = {(std::max)(high.x, node.boundsMax.x), (std::max)(high.y, node.boundsMax.y),
                (std::max)(high.z, node.boundsMax.z)};
        }
        maxDepth = (std::max)(maxDepth, depths[i - 1]);
    }
    data.streamBoundsCenter = low * 0.5f + high * 0.5f;
    data.streamBoundsRadius = (high * 0.5f - low * 0.5f).Length();
    std::vector<std::vector<uint32_t>> depthMeshlets(maxDepth + 1u);
    const size_t descriptorBytes = data.meshletCount * sizeof(MeshletDescriptor);
    data.streamMetadata.assign(data.bytes.begin(), data.bytes.begin() + descriptorBytes);
    data.streamNodeOffsetBytes = static_cast<uint32_t>(descriptorBytes);
    data.streamMetadata.insert(data.streamMetadata.end(), data.bytes.begin() + data.nodeOffsetBytes, data.bytes.end());
    data.streamTable = depths;
    data.streamTable.resize(nodes.size() + data.meshletCount * 3u);
    for (uint32_t i = 0; i < data.meshletCount; ++i) {
        uint32_t node = 0;
        std::memcpy(&node, data.bytes.data() + i * sizeof(MeshletDescriptor) + 12u, sizeof(node));
        depthMeshlets[depths[node]].push_back(i);
    }
    for (uint32_t depth = 0; depth <= maxDepth; ++depth) {
        MeshletStreamPage* page = nullptr;
        for (uint32_t index : depthMeshlets[depth]) {
            MeshletDescriptor descriptor;
            const size_t offset = index * sizeof(MeshletDescriptor);
            std::memcpy(&descriptor, data.bytes.data() + offset, sizeof(descriptor));
            const size_t primitiveWords = descriptor.primitiveCount * 3u;
            if (!page || page->words.size() + descriptor.vertexCount + primitiveWords > PAGE_WORDS) {
                data.streamPages.push_back({depth, {}});
                page = &data.streamPages.back();
            }
            const size_t row = nodes.size() + index * 3u;
            data.streamTable[row] = static_cast<uint32_t>(data.streamPages.size() - 1u);
            const auto append = [&](uint32_t field, uint32_t source, size_t count) {
                const size_t first = page->words.size();
                data.streamTable[row + field] = static_cast<uint32_t>(first);
                page->words.resize(first + count);
                std::memcpy(page->words.data() + first, data.bytes.data() + source, count * sizeof(uint32_t));
            };
            append(1, descriptor.vertexOffsetBytes, descriptor.vertexCount);
            append(2, descriptor.primitiveOffsetBytes, primitiveWords);
            descriptor.boundsMax[3] = std::bit_cast<float>(index);
            std::memcpy(data.streamMetadata.data() + offset, &descriptor, sizeof(descriptor));
        }
    }
}

// クラスター LOD の階層を作り、その三角形の並びで meshlet のブロブを作って、結果をまとめる。
// 通常の頂点 (Vertex) のときは、ストリーミング用の表も作る。スキン付き頂点では、ボーンの重みの合計が 1 からどれだけずれているかも記録する。
template<class VertexType>
bool PackClusters(std::span<const VertexType> vertices,
    std::span<const uint32_t> indices, MeshletClusterData& output)
{
    StaticClusterBuild hierarchy;
    if (!BuildStaticClusterLod(vertices, indices, hierarchy)) {
        return false;
    }
    const auto* vertexBytes = static_cast<const uint8_t*>(static_cast<const void*>(vertices.data()));
    const auto* indexBytes = static_cast<const uint8_t*>(static_cast<const void*>(hierarchy.indices.data()));
    MeshletClusterData packed;
    const MeshletSource source{vertexBytes, vertices.size_bytes(), static_cast<uint32_t>(vertices.size()), sizeof(VertexType),
        indexBytes, hierarchy.indices.size() * sizeof(uint32_t), static_cast<uint32_t>(hierarchy.indices.size()),
        false, hierarchy.ranges};
    if (!BuildMeshlets(source, packed.bytes, packed.meshletCount)) {
        return false;
    }
    const size_t nodeBytes = hierarchy.nodes.size() * sizeof(StaticClusterNode);
    if (nodeBytes > kMaximumBlobBytes - packed.bytes.size()) {
        return false;
    }
    packed.nodeOffsetBytes = static_cast<uint32_t>(packed.bytes.size());
    packed.bytes.resize(packed.bytes.size() + nodeBytes);
    std::memcpy(packed.bytes.data() + packed.nodeOffsetBytes, hierarchy.nodes.data(), nodeBytes);
    if constexpr (std::is_same_v<VertexType, SkinnedVertex>) {
        for (const auto& vertex : vertices) {
            const double sum = static_cast<double>(vertex.boneWeights[0]) + vertex.boneWeights[1]
                + vertex.boneWeights[2] + vertex.boneWeights[3];
            packed.maximumSkinWeightError = (std::max)(packed.maximumSkinWeightError, static_cast<float>(std::abs(sum - 1.0)));
        }
    }
    if constexpr (std::is_same_v<VertexType, Vertex>) {
        BuildClusterStream(packed, hierarchy.nodes);
    }
    output = std::move(packed);
    return true;
}

} // namespace

// 通常の頂点用のクラスター構築。実体は PackClusters。
bool MeshletGeometryBuilder::BuildClusters(std::span<const Vertex> vertices,
    std::span<const uint32_t> indices, MeshletClusterData& output)
{
    return PackClusters(vertices, indices, output);
}

// スキン付き頂点用のクラスター構築。実体は PackClusters。
bool MeshletGeometryBuilder::BuildClusters(std::span<const SkinnedVertex> vertices,
    std::span<const uint32_t> indices, MeshletClusterData& output)
{
    return PackClusters(vertices, indices, output);
}

// クラスターなし・地形の円錐なしの、通常の meshlet ブロブを作る入口。実体は BuildMeshlets。
bool MeshletGeometryBuilder::Build(const uint8_t* vertexData, size_t vertexDataBytes,
                                   uint32_t vertexCount, uint32_t vertexStride,
                                   const uint8_t* indexData, size_t indexDataBytes,
                                   uint32_t indexCount,
                                   std::vector<uint8_t>& outBlob,
                                   uint32_t& outMeshletCount)
{
    const MeshletSource source{vertexData, vertexDataBytes, vertexCount, vertexStride, indexData,
        indexDataBytes, indexCount, false, {}};
    return BuildMeshlets(source, outBlob, outMeshletCount);
}

// キャッシュのキー (どのバッファの、どの形のデータか) のハッシュ値を作る。boost の hash_combine と同じ混ぜ方 (黄金比由来の定数を足してずらす)。
size_t MeshletGeometryCache::InputKeyHash::operator()(const InputKey& key) const
{
    size_t hash = static_cast<size_t>(key.vertexBuffer.id);
    const auto combine = [&hash](uint64_t value) {
        hash ^= std::hash<uint64_t>{}(value) + static_cast<size_t>(0x9e3779b97f4a7c15ull) +
                (hash << 6) + (hash >> 2);
    };
    combine(key.vertexBuffer.gen);
    combine(key.indexBuffer.id);
    combine(key.indexBuffer.gen);
    combine(key.vertexCount);
    combine(key.vertexStride);
    combine(key.indexCount);
    combine(key.terrainCones);
    combine(key.clustered);
    combine(key.paged);
    return hash;
}

// 通常のメッシュ用に、meshlet のブロブを用意する (すでにキャッシュにあればそれを返す)。描画の準備段階で呼ぶ。
bool MeshletGeometryCache::Prepare(ResourceManager& resources,
                                   ResourceHandle<BufferTag> vertexBuffer,
                                   ResourceHandle<BufferTag> indexBuffer,
                                   uint32_t vertexCount, uint32_t vertexStride,
                                   uint32_t indexCount, MeshletGeometry& outGeometry,
                                   const MeshletClusterData* clusters, bool paged)
{
    const MeshletPrepareRequest request{vertexBuffer, indexBuffer, vertexCount, vertexStride,
        indexCount, false, clusters, paged};
    return PrepareImpl(resources, request, outGeometry);
}

// 地形用に meshlet を用意する。頂点数はバッファの大きさと固定のストライドから逆算し、法線の円錐も作る。
bool MeshletGeometryCache::PrepareTerrain(ResourceManager& resources,
    ResourceHandle<BufferTag> vertexBuffer, ResourceHandle<BufferTag> indexBuffer,
    uint32_t indexCount, MeshletGeometry& outGeometry)
{
    const MeshletPrepareRequest request{vertexBuffer, indexBuffer, 0, kTerrainVertexStride,
        indexCount, true, nullptr, false};
    return PrepareImpl(resources, request, outGeometry);
}

namespace {
/// @brief PrepareImpl が確かめた入力の情報。2 つのバッファのメタデータと、検査済みの頂点数・必要バイト数。
struct PreparedInput {
    BufferResourceMetadata vertexMetadata{};  ///< 頂点バッファのメタデータ。
    BufferResourceMetadata indexMetadata{};  ///< インデックスバッファのメタデータ。
    uint32_t vertexCount = 0;  ///< 頂点数。地形ではバッファの大きさから逆算した値。
    size_t requiredVertexBytes = 0;  ///< 頂点 vertexCount 個ぶんのバイト数。
    size_t requiredIndexBytes = 0;  ///< インデックス indexCount 個ぶんのバイト数。
};

/// @brief meshlet を構築する結果。クラスターの結果を使う経路では bytes は空のまま、meshletCount だけ入る。
struct GeneratedMeshlets {
    std::vector<uint8_t> bytes;  ///< CPU で構築したブロブ。
    uint32_t meshletCount = 0;  ///< meshlet の数。
    bool valid = true;  ///< 構築に成功したか。false なら入力が不正で、失敗をキャッシュへ覚えておく。
};

/// @brief 要求の形 (ハンドル・ストライド・インデックス数・クラスターとの組み合わせ) が妥当か。バッファの中身はまだ見ない。
[[nodiscard]] bool IsValidRequestShape(const MeshletPrepareRequest& request)
{
    if (!request.vertexBuffer.IsValid() || !request.indexBuffer.IsValid() || (!request.terrainCones && request.vertexCount == 0) ||
        request.vertexStride < 12 || (request.vertexStride & 3u) != 0 ||
        request.indexCount == 0 || request.indexCount % 3 != 0 ||
        static_cast<uint64_t>(request.indexCount / 3u) >
            static_cast<uint64_t>(kMaximumMeshletCount) * kMaximumMeshletPrimitives) {
        return false;
    }
    return !request.paged || (request.clusters && !request.clusters->streamMetadata.empty());
}

/// @brief 2 つのバッファのメタデータを読み、CPU が読める安定した頂点・インデックス列だけを構築元に使えるか確かめる。
[[nodiscard]] bool LoadReadableMetadata(ResourceManager& resources, const MeshletPrepareRequest& request, PreparedInput& input)
{
    if (!resources.Buffers().GetMetadata(request.vertexBuffer, input.vertexMetadata)
        || !resources.Buffers().GetMetadata(request.indexBuffer, input.indexMetadata)) {
        return false;
    }
    const auto& vertexMetadata = input.vertexMetadata;
    const auto& indexMetadata = input.indexMetadata;
    const bool readableVertexData = vertexMetadata.cpuReadable && !vertexMetadata.gpuWritable
        && !vertexMetadata.indexBuffer;
    if (!readableVertexData) {
        return false;
    }
    const bool readableIndexData = indexMetadata.cpuReadable && !indexMetadata.gpuWritable && indexMetadata.indexBuffer;
    if (!readableIndexData) {
        return false;
    }
    return vertexMetadata.stride == request.vertexStride && vertexMetadata.contentVersion != 0 && indexMetadata.contentVersion != 0;
}

/// @brief 頂点数 (地形は逆算) と必要バイト数を求め、バッファの大きさと上限に収まるか確かめる。
[[nodiscard]] bool ResolveInputSizes(const MeshletPrepareRequest& request, PreparedInput& input)
{
    input.vertexCount = request.vertexCount;
    if (request.terrainCones) {
        const size_t count = input.vertexMetadata.sizeBytes / request.vertexStride;
        if (input.vertexMetadata.sizeBytes % request.vertexStride != 0 || count == 0 || count > UINT32_MAX) {
            return false;
        }
        input.vertexCount = static_cast<uint32_t>(count);
    }
    // 取り込み時に作った階層 (クラスター) は、元の頂点・インデックスバッファの中身を指している。更新されたバッファでは番号が合わなくなるので、その場合は使わず従来の経路で作る。
    if (request.clusters && (input.vertexMetadata.contentVersion != 1 || input.indexMetadata.contentVersion != 1)) {
        return false;
    }
    return CheckedMultiply(input.vertexCount, request.vertexStride, input.requiredVertexBytes) &&
        CheckedMultiply(request.indexCount, sizeof(uint32_t), input.requiredIndexBytes) &&
        input.requiredVertexBytes <= input.vertexMetadata.sizeBytes &&
        input.requiredIndexBytes <= input.indexMetadata.sizeBytes &&
        input.requiredVertexBytes <= kMaximumBlobBytes &&
        input.requiredVertexBytes <= (std::numeric_limits<uint32_t>::max)() &&
        (input.vertexMetadata.sizeBytes & 3u) == 0;
}

/// @brief meshlet の中身を作る。クラスターの結果があればそれを使い、無ければバッファの中身を CPU に読み戻して構築する。
/// @note 読み戻しに失敗したら false。構築した結果が不正な入力だった場合は true を返し、generated.valid を false にする。
[[nodiscard]] bool GenerateMeshlets(ResourceManager& resources, const MeshletPrepareRequest& request,
                                    const PreparedInput& input, GeneratedMeshlets& generated)
{
    if (request.clusters) {
        generated.meshletCount = request.clusters->meshletCount;
        return true;
    }
    IBuffer* sourceVertexBuffer = resources.Get(request.vertexBuffer);
    IBuffer* sourceIndexBuffer = resources.Get(request.indexBuffer);
    std::vector<uint8_t> vertexBytes(input.requiredVertexBytes);
    std::vector<uint8_t> indexBytes(input.requiredIndexBytes);
    if (!sourceIndexBuffer || !sourceVertexBuffer->CopyData(0, input.requiredVertexBytes, vertexBytes.data())
        || !sourceIndexBuffer->CopyData(0, input.requiredIndexBytes, indexBytes.data())) {
        return false;
    }
    const MeshletSource source{vertexBytes.data(), vertexBytes.size(), input.vertexCount, request.vertexStride,
        indexBytes.data(), indexBytes.size(), request.indexCount, request.terrainCones, {}};
    generated.valid = BuildMeshlets(source, generated.bytes, generated.meshletCount);
    return true;
}

/// @brief 登録する blob の中身。クラスターの結果があればページ分割の有無に応じた側を、無ければ CPU で構築したものを使う。
[[nodiscard]] const std::vector<uint8_t>& SelectBlobBytes(const MeshletPrepareRequest& request, const GeneratedMeshlets& generated)
{
    if (!request.clusters) {
        return generated.bytes;
    }
    return request.paged ? request.clusters->streamMetadata : request.clusters->bytes;
}

/// @brief blob 内のクラスター節点テーブルの開始位置 [byte]。クラスターを使わないなら 0。
[[nodiscard]] uint32_t ClusterNodeOffsetBytes(const MeshletPrepareRequest& request)
{
    if (!request.clusters) {
        return 0;
    }
    return request.paged ? request.clusters->streamNodeOffsetBytes : request.clusters->nodeOffsetBytes;
}

/// @brief 元の頂点・インデックスバッファの版が、構築を始めたときのままかを、メタデータを取り直して確かめる。
[[nodiscard]] bool InputsUnchanged(ResourceManager& resources, const MeshletPrepareRequest& request, const PreparedInput& input)
{
    BufferResourceMetadata vertexMetadata{};
    BufferResourceMetadata indexMetadata{};
    return resources.Buffers().GetMetadata(request.vertexBuffer, vertexMetadata) &&
           resources.Buffers().GetMetadata(request.indexBuffer, indexMetadata) &&
           SameInputVersions(vertexMetadata, indexMetadata,
                             input.vertexMetadata.contentVersion, input.indexMetadata.contentVersion);
}

/// @brief ブロブを GPU のバッファとして作る (シェーダーが meshlet の情報を読む)。作れなかった・SRV が無いなら、解放して無効なハンドルを返す。
[[nodiscard]] ResourceHandle<BufferTag> UploadBlob(ResourceManager& resources, const std::vector<uint8_t>& blobBytes)
{
    ResourceHandle<BufferTag> blob = resources.Buffers().CreateVertex(
        blobBytes.data(), blobBytes.size(), sizeof(uint32_t));
    if (!blob.IsValid()) {
        FBZZ_LOG_WARN("MeshletGeometryCache: backend failed to create the packed blob buffer");
        return {};
    }
    IBuffer* uploadedBlob = resources.Get(blob);
    if (!uploadedBlob || uploadedBlob->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        resources.Release(blob);
        return {};
    }
    return blob;
}
} // namespace

/// @brief 同じキーで版も一致するエントリの使用時刻を更新して返す。版が違う古いエントリは取り除いて evicted へ積み、nullptr を返す。
/// @note 呼び出し側は m_mutex を持っていること。
MeshletGeometryCache::Entry* MeshletGeometryCache::TouchMatchingEntry(const InputKey& key,
    const InputVersions& versions, std::vector<ResourceHandle<BufferTag>>& evicted)
{
    auto found = m_entries.find(key);
    if (found == m_entries.end()) {
        return nullptr;
    }
    if (found->second.vertexVersion == versions.vertex && found->second.indexVersion == versions.index) {
        found->second.lastUseStamp = ++m_useStamp;
        return &found->second;
    }
    DropEntry(found, evicted);
    return nullptr;
}

/// @brief エントリを取り除き、保持していたバイト数を差し引く。blob は呼び出し側がロックの外で解放できるよう evicted へ積む。
void MeshletGeometryCache::DropEntry(EntryIterator entry, std::vector<ResourceHandle<BufferTag>>& evicted)
{
    m_cachedBytes -= entry->second.blobBytes;
    if (entry->second.geometry.blob.IsValid()) {
        evicted.push_back(entry->second.geometry.blob);
    }
    m_entries.erase(entry);
}

/// @brief 使用時刻 (lastUseStamp) が一番古いエントリを 1 つ追い出す (LRU 方式)。空なら false。
bool MeshletGeometryCache::EvictOldest(std::vector<ResourceHandle<BufferTag>>& evicted)
{
    auto oldest = std::min_element(m_entries.begin(), m_entries.end(),
        [](const auto& left, const auto& right) {
            return left.second.lastUseStamp < right.second.lastUseStamp;
        });
    if (oldest == m_entries.end()) {
        return false;
    }
    DropEntry(oldest, evicted);
    return true;
}

/// @brief キャッシュを探す。同じキーで、しかも頂点・インデックスの版も同じなら、前回の結果をそのまま返す。
/// @note 戻り値は、見つからなければ nullopt。見つかれば PrepareImpl の結果 (失敗を覚えているエントリなら false)。
std::optional<bool> MeshletGeometryCache::LookupCached(ResourceManager& resources, const InputKey& key,
    const InputVersions& versions, MeshletGeometry& outGeometry)
{
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
    std::optional<bool> result;
    {
        std::lock_guard lock(m_mutex);
        if (m_releasing) {
            return false;
        }
        if (m_ownerInstanceId == 0) {
            m_ownerInstanceId = resources.GetInstanceId();
        } else if (m_ownerInstanceId != resources.GetInstanceId()) {
            // Reset では ResourceManager が Release してからこのキャッシュを作り直すので、世代は比べない。
            FBZZ_LOG_ERROR("MeshletGeometryCache: called with a different ResourceManager lifetime");
            return false;
        }
        // 版が違う古いエントリは捨てる (ブロブの解放はロックの外で行う)。
        if (const Entry* matched = TouchMatchingEntry(key, versions, releaseHandles)) {
            result = !matched->rejected;
            if (!matched->rejected) {
                outGeometry = matched->geometry;
            }
        }
    }
    ReleaseBlobs(resources, releaseHandles);
    return result;
}

/// @brief 構築に失敗した事実もキャッシュに残す (rejected)。同じ入力で何度も重い構築をやり直さないため。
/// @note ただし別のスレッドが先に成功結果を登録していたら、それを使う (Reused)。
MeshletGeometryCache::StoreOutcome MeshletGeometryCache::RememberRejected(ResourceManager& resources,
    const InputKey& key, const InputVersions& versions, MeshletGeometry& outGeometry)
{
    std::vector<ResourceHandle<BufferTag>> evictedHandles;
    StoreOutcome outcome = StoreOutcome::Skipped;
    {
        std::lock_guard lock(m_mutex);
        if (!m_releasing && m_ownerInstanceId == resources.GetInstanceId()) {
            if (const Entry* matched = TouchMatchingEntry(key, versions, evictedHandles)) {
                if (!matched->rejected) {
                    outGeometry = matched->geometry;
                    outcome = StoreOutcome::Reused;
                }
            } else {
                while (m_entries.size() >= kMaximumCacheEntries && EvictOldest(evictedHandles)) {
                }
                if (m_entries.size() < kMaximumCacheEntries) {
                    Entry entry{};
                    entry.vertexVersion = versions.vertex;
                    entry.indexVersion = versions.index;
                    entry.lastUseStamp = ++m_useStamp;
                    entry.rejected = true;
                    m_entries.emplace(key, entry);
                    outcome = StoreOutcome::Stored;
                }
            }
        }
    }
    ReleaseBlobs(resources, evictedHandles);
    if (outcome == StoreOutcome::Stored) {
        FBZZ_LOG_WARN("MeshletGeometryCache: geometry failed meshlet validation or blob capacity");
    }
    return outcome;
}

/// @brief 結果をキャッシュへ登録する。入れる余地がなければ、使用時刻が一番古いエントリから順に追い出す (LRU 方式)。
/// @note すでに同じ版の結果が登録されていれば、それを outGeometry へ返す (Reused)。登録できなければ Skipped。
MeshletGeometryCache::StoreOutcome MeshletGeometryCache::StoreGeometry(ResourceManager& resources,
    const InputKey& key, const InputVersions& versions, const MeshletGeometry& geometry, size_t blobBytes,
    MeshletGeometry& outGeometry)
{
    std::vector<ResourceHandle<BufferTag>> evictedHandles;
    StoreOutcome outcome = StoreOutcome::Skipped;
    {
        std::lock_guard lock(m_mutex);
        if (!m_releasing && m_ownerInstanceId == resources.GetInstanceId()) {
            if (const Entry* matched = TouchMatchingEntry(key, versions, evictedHandles)) {
                outGeometry = matched->geometry;
                outcome = StoreOutcome::Reused;
            } else {
                while (!m_entries.empty() &&
                       (m_entries.size() >= kMaximumCacheEntries || blobBytes > kMaximumCacheBytes - m_cachedBytes)) {
                    EvictOldest(evictedHandles);
                }
                if (m_entries.size() < kMaximumCacheEntries && blobBytes <= kMaximumCacheBytes - m_cachedBytes) {
                    Entry entry{};
                    entry.vertexVersion = versions.vertex;
                    entry.indexVersion = versions.index;
                    entry.lastUseStamp = ++m_useStamp;
                    entry.blobBytes = blobBytes;
                    entry.geometry = geometry;
                    m_entries.emplace(key, entry);
                    m_cachedBytes += blobBytes;
                    outGeometry = geometry;
                    outcome = StoreOutcome::Stored;
                }
            }
        }
    }
    ReleaseBlobs(resources, evictedHandles);
    return outcome;
}

// meshlet の準備の本体。流れは、(1) 引数とバッファの性質を検査、(2) キャッシュを探す (内容の版が同じなら再利用)、
// (3) CPU で meshlet を構築 (またはクラスターの結果を使う)、(4) 構築中にバッファが書き換わっていないか確認、(5) GPU 用のブロブバッファを作ってキャッシュへ登録、の順。
// 構築のような重い処理は、キャッシュのロックの外で行う (他のスレッドを待たせないため)。ロックを取り直したときは、状態が変わっていないかをもう一度確かめる。
bool MeshletGeometryCache::PrepareImpl(ResourceManager& resources, const MeshletPrepareRequest& request,
    MeshletGeometry& outGeometry)
{
    PreparedInput input;
    if (!IsValidRequestShape(request) || !LoadReadableMetadata(resources, request, input)
        || !ResolveInputSizes(request, input)) {
        return false;
    }
    // キャッシュの検索キー。バッファ・サイズ・種類 (地形・クラスター・ページ) の組み合わせ。
    const InputKey key{ request.vertexBuffer, request.indexBuffer, input.vertexCount, request.vertexStride,
        request.indexCount, request.terrainCones, request.clusters != nullptr, request.paged };
    const InputVersions versions{ input.vertexMetadata.contentVersion, input.indexMetadata.contentVersion };
    if (const std::optional<bool> cached = LookupCached(resources, key, versions, outGeometry)) {
        return *cached;
    }

    // 構築に進む。GPU から読める (bindless の SRV 番号を持つ) 頂点バッファでなければ使えない。
    IBuffer* sourceVertexBuffer = resources.Get(request.vertexBuffer);
    if (!sourceVertexBuffer || sourceVertexBuffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }
    GeneratedMeshlets generated;
    if (!GenerateMeshlets(resources, request, input, generated)) {
        return false;
    }
    // 構築に時間がかかっている間に、元のバッファが書き換えられていないかを再確認する。
    if (!InputsUnchanged(resources, request, input)) {
        return false;
    }
    if (!generated.valid) {
        return RememberRejected(resources, key, versions, outGeometry) == StoreOutcome::Reused;
    }

    // 全体の境界ボックスを求め、記述子の値が壊れていないかも兼ねて検査する。
    const std::vector<uint8_t>& blobBytes = SelectBlobBytes(request, generated);
    std::array<float, 3> aggregateBoundsMin{};
    std::array<float, 3> aggregateBoundsMax{};
    if (!CalculateAggregateBounds(blobBytes, generated.meshletCount, aggregateBoundsMin, aggregateBoundsMax)) {
        FBZZ_LOG_ERROR("MeshletGeometryCache: packed descriptors contain invalid aggregate bounds");
        return false;
    }
    if (blobBytes.size() > kMaximumCacheBytes) {
        return false;
    }
    const ResourceHandle<BufferTag> blob = UploadBlob(resources, blobBytes);
    if (!blob.IsValid()) {
        return false;
    }
    // 登録の直前にも版を確かめる。バッファ作成の間に書き換えられていたら、作ったブロブは捨てる。
    if (!InputsUnchanged(resources, request, input)) {
        resources.Release(blob);
        return false;
    }

    // 結果をまとめ、キャッシュへ登録する。
    MeshletGeometry geometry{ blob, generated.meshletCount, input.vertexCount, request.vertexStride, request.indexCount };
    geometry.boundsMin = aggregateBoundsMin;
    geometry.boundsMax = aggregateBoundsMax;
    geometry.clusterNodeOffsetBytes = ClusterNodeOffsetBytes(request);
    const StoreOutcome outcome = StoreGeometry(resources, key, versions, geometry, blobBytes.size(), outGeometry);
    if (outcome != StoreOutcome::Stored) {
        resources.Release(blob);
    }
    return outcome != StoreOutcome::Skipped;
}

// 指定したバッファを使っているエントリ (またはそのバッファ自身がブロブのエントリ) を、キャッシュから取り除く。バッファが解放・更新されるときに呼ばれる。
void MeshletGeometryCache::Invalidate(ResourceRegistry& resources,
                                      ResourceHandle<BufferTag> buffer)
{
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
    {
        std::lock_guard lock(m_mutex);
        if (m_ownerInstanceId != 0 && m_ownerInstanceId != resources.GetInstanceId()) {
            FBZZ_LOG_ERROR("MeshletGeometryCache: refused invalidation through a different ResourceManager");
            return;
        }
        for (auto entry = m_entries.begin(); entry != m_entries.end();) {
            const bool usesBuffer = entry->first.vertexBuffer == buffer ||
                                    entry->first.indexBuffer == buffer;
            const bool isBlob = entry->second.geometry.blob == buffer;
            if (!usesBuffer && !isBlob) {
                ++entry;
                continue;
            }
            m_cachedBytes -= entry->second.blobBytes;
            const ResourceHandle<BufferTag> blob = entry->second.geometry.blob;
            if (blob.IsValid() && blob != buffer) {
                releaseHandles.push_back(blob);
            }
            entry = m_entries.erase(entry);
        }
    }
    ReleaseBlobs(resources, releaseHandles);
}

// キャッシュの全エントリを解放して空にする。ResourceManager の終了・作り直しのときに呼ぶ。
// 解放中に別のスレッドが登録しないよう、m_releasing の旗を立てておく。
void MeshletGeometryCache::Release(ResourceRegistry& resources)
{
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
    {
        std::lock_guard lock(m_mutex);
        if (m_ownerInstanceId != 0 && m_ownerInstanceId != resources.GetInstanceId()) {
            FBZZ_LOG_ERROR("MeshletGeometryCache: refused release through a different ResourceManager");
            return;
        }
        m_releasing = true;
        releaseHandles.reserve(m_entries.size());
        for (const auto& [key, entry] : m_entries) {
            static_cast<void>(key);
            if (entry.geometry.blob.IsValid()) {
                releaseHandles.push_back(entry.geometry.blob);
            }
        }
        m_entries.clear();
        m_cachedBytes = 0;
        m_ownerInstanceId = 0;
        m_useStamp = 0;
    }
    ReleaseBlobs(resources, releaseHandles);
    {
        std::lock_guard lock(m_mutex);
        m_releasing = false;
    }
}

} // namespace fbzz::renderer
