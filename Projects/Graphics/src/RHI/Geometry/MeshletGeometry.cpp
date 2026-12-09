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

/// @note 頂点 (apex) は、集めたすべての三角形の面の「裏側」に置く。こうすると、視点が頂点より手前から見て全部裏向きなら、meshlet 丸ごとを 1 回の判定で捨てられる (透視投影でも成り立つ)。
/// @see https://github.com/zeux/meshoptimizer/blob/master/src/meshoptimizer.h meshopt_Bounds cone culling contract.
// 地形の meshlet の法線の円錐を作る。流れは、(1) 頂点の位置を読む、(2) 三角形ごとの法線を求めて平均を軸にする、
// (3) 軸と各法線の角度の広がりから cutoff を決める、(4) 頂点 (apex) が全三角形の裏側にあることを確かめる。
// どこかで安全に決められなければ false を返し、その meshlet は円錐による判定を受けない (常に描く)。
[[nodiscard]] bool BuildTerrainNormalCone(const WorkingMeshlet& meshlet, const uint8_t* vertexData,
                                         uint32_t vertexStride, TerrainNormalCone& out)
{
    using math::Vector3;
    std::array<Vector3, kMaximumMeshletVertices> positions;
    float coordinateMagnitude = 1.0f;
    for (size_t vertex = 0; vertex < meshlet.vertices.size(); ++vertex) {
        float xyz[3];
        if (!ReadPosition(vertexData, vertexStride, meshlet.vertices[vertex], xyz)) {
            return false;
        }
        positions[vertex] = {xyz[0], xyz[1], xyz[2]};
        for (float value : xyz) {
            coordinateMagnitude = std::max(coordinateMagnitude, std::abs(value));
        }
    }

    constexpr float guard = 128.0f * std::numeric_limits<float>::epsilon();
    std::array<Vector3, kMaximumMeshletPrimitives> normals;
    Vector3 sum{};
    for (size_t primitive = 0; primitive < meshlet.primitives.size(); ++primitive) {
        const auto& indices = meshlet.primitives[primitive];
        const auto p0 = positions[indices[0]];
        const auto p1 = positions[indices[1]];
        const auto p2 = positions[indices[2]];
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
        if (!std::isfinite(length) || length <= guard * edgeScale) {
            return false;
        }
        const Vector3 normal{static_cast<float>(nx / length), static_cast<float>(ny / length),
            static_cast<float>(nz / length)};
        normals[primitive] = normal;
        sum += normal;
    }

    const float sumLength = sum.Length();
    if (!std::isfinite(sumLength) || sumLength <= guard) {
        return false;
    }
    // 平均の向きを軸にし、1 バイト (-127〜127) に量子化する。GPU 側ではこれを戻して使うので、以降の計算も量子化後の軸で行う。
    const auto unitAxis = sum / sumLength;
    const auto quantizeAxis = [](float component) {
        return static_cast<int32_t>(std::lround(std::clamp(component, -1.0f, 1.0f) * 127.0f));
    };
    const int32_t axisX = quantizeAxis(unitAxis.x);
    const int32_t axisY = quantizeAxis(unitAxis.y);
    const int32_t axisZ = quantizeAxis(unitAxis.z);
    constexpr float axisScale = 1.0f / 127.0f;
    const Vector3 axis{static_cast<float>(axisX) * axisScale, static_cast<float>(axisY) * axisScale,
        static_cast<float>(axisZ) * axisScale};
    const Vector3 low{meshlet.boundsMin[0], meshlet.boundsMin[1], meshlet.boundsMin[2]};
    const Vector3 high{meshlet.boundsMax[0], meshlet.boundsMax[1], meshlet.boundsMax[2]};
    // meshlet の境界ボックスの中心。ここから軸の逆向きへ apexDistance だけ進んだ点を頂点 (apex) とする。
    const auto center = low * 0.5f + high * 0.5f;
    const float planeGuard = guard * coordinateMagnitude;
    float maxCross = 0.0f;
    float apexDistance = 0.0f;
    for (size_t primitive = 0; primitive < meshlet.primitives.size(); ++primitive) {
        const auto normal = normals[primitive];
        const auto point = positions[meshlet.primitives[primitive][0]];
        const float facing = Vector3::Dot(axis, normal);
        if (!std::isfinite(facing) || facing <= 0.1f) {
            return false;
        }
        // 量子化して戻した軸は長さが 1 とは限らない。ただし外積の大きさが内積と同じ尺度で出るので、cutoff はそのまま整合する。
        maxCross = std::max(maxCross, Vector3::Cross(axis, normal).Length());
        const float distance = (Vector3::Dot(center - point, normal) + planeGuard) / facing;
        if (!std::isfinite(distance)) {
            return false;
        }
        apexDistance = std::max(apexDistance, distance);
    }

    const auto apex = center - axis * apexDistance;
    // シェーダーが「掛け算と引き算」を FMA (融合積和) にまとめても、別々に計算しても、頂点が全三角形の裏側にある証明が崩れないよう、両方の計算で確かめる。
    const Vector3 fusedApex{std::fma(-axis.x, apexDistance, center.x), std::fma(-axis.y, apexDistance, center.y),
        std::fma(-axis.z, apexDistance, center.z)};
    for (size_t primitive = 0; primitive < meshlet.primitives.size(); ++primitive) {
        const auto point = positions[meshlet.primitives[primitive][0]];
        const float side = Vector3::Dot(apex - point, normals[primitive]);
        const float fusedSide = Vector3::Dot(fusedApex - point, normals[primitive]);
        if (!std::isfinite(side) || side > -0.5f * planeGuard
            || !std::isfinite(fusedSide) || fusedSide > -0.5f * planeGuard) {
            return false;
        }
    }
    // cutoff を 0〜255 に量子化する (切り上げて、判定が緩い側に倒れるようにする)。255 以上は円錐が広すぎて役に立たないので使わない。
    const uint32_t cutoff = static_cast<uint32_t>(std::ceil((maxCross + guard) * 255.0f));
    if (cutoff >= 255u) {
        return false;
    }
    // 符号付きの成分を、下位 8 ビットだけ取り出して詰める (軸 x/y/z と cutoff を 1 つの uint32 にまとめる)。
    const auto axisByte = [](int32_t component) { return static_cast<uint32_t>(component) & 0xffu; };
    out = {axisByte(axisX) | (axisByte(axisY) << 8u) | (axisByte(axisZ) << 16u) | (cutoff << 24u), apexDistance};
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

// 頂点・インデックスの配列から meshlet のブロブを作る (このファイルの中心の処理)。
// 三角形を順に見て、頂点数 64・三角形数 126 の上限に達するたびに meshlet を確定する。
// ブロブの並びは [記述子 x N][頂点参照表 (uint32)][三角形表 (局所番号 3 つ)]。cluster 指定があるときは、クラスター (LOD の単位) の境目でも meshlet を切る。
// 呼び出しは、メッシュを初めて描くとき (キャッシュに無いとき) などで、描画前の準備として CPU で行う。
bool BuildMeshlets(const uint8_t* vertexData, size_t vertexDataBytes,
                                   uint32_t vertexCount, uint32_t vertexStride,
                                   const uint8_t* indexData, size_t indexDataBytes,
                                   uint32_t indexCount, bool terrainCones,
                                   std::vector<uint8_t>& outBlob,
                                   uint32_t& outMeshletCount,
                                   std::span<const StaticClusterRange> clusterRanges = {})
{
    if (!vertexData || !indexData || vertexCount == 0 || vertexStride < 12 ||
        (vertexStride & 3u) != 0 ||
        indexCount == 0 || indexCount % 3 != 0) {
        return false;
    }

    size_t requiredVertexBytes = 0;
    size_t requiredIndexBytes = 0;
    if (!CheckedMultiply(vertexCount, vertexStride, requiredVertexBytes) ||
        !CheckedMultiply(indexCount, sizeof(uint32_t), requiredIndexBytes) ||
        requiredVertexBytes > vertexDataBytes || requiredIndexBytes > indexDataBytes ||
        requiredVertexBytes > kMaximumBlobBytes ||
        requiredVertexBytes > (std::numeric_limits<uint32_t>::max)() ||
        requiredIndexBytes > kMaximumBlobBytes) {
        return false;
    }
    if (vertexCount > kMaximumBlobBytes / sizeof(uint32_t)) {
        return false;
    }

    // 入力の大きさを確かめた後、作業用の表を用意する。localIndex は「元の頂点番号 → 現在の meshlet 内の番号」の対応で、未割り当ては kUnassignedLocalIndex。
    std::vector<StagedDescriptor> stagedDescriptors;
    std::vector<uint32_t> vertexLookup;
    std::vector<std::array<uint32_t, 3>> primitives;
    std::vector<uint8_t> localIndex(vertexCount, kUnassignedLocalIndex);
    WorkingMeshlet current;
    size_t clusterRangeIndex = 0;
    current.vertices.reserve(kMaximumMeshletVertices);
    current.primitives.reserve(kMaximumMeshletPrimitives);
    const size_t estimatedMeshletCount = (indexCount / 3u + kMaximumMeshletPrimitives - 1u) /
                                         kMaximumMeshletPrimitives;
    stagedDescriptors.reserve((std::min)(estimatedMeshletCount,
                                         static_cast<size_t>(kMaximumMeshletCount)));

    // 組み立て中の meshlet を確定して表へ追加し、作業用の状態を空に戻す。上限を超える・サイズがあふれるなら false。
    auto flushMeshlet = [&]() -> bool {
        if (current.primitives.empty()) {
            return true;
        }
        if (stagedDescriptors.size() >= kMaximumMeshletCount ||
            vertexLookup.size() > (std::numeric_limits<uint32_t>::max)() ||
            primitives.size() > (std::numeric_limits<uint32_t>::max)()) {
            return false;
        }

        StagedDescriptor staged{};
        staged.vertexLookupElementOffset = static_cast<uint32_t>(vertexLookup.size());
        staged.primitiveElementOffset = static_cast<uint32_t>(primitives.size());
        staged.descriptor.vertexCount = static_cast<uint32_t>(current.vertices.size());
        staged.descriptor.primitiveCount = static_cast<uint32_t>(current.primitives.size());
        for (size_t axis = 0; axis < 3; ++axis) {
            staged.descriptor.boundsMin[axis] = current.boundsMin[axis];
            staged.descriptor.boundsMax[axis] = current.boundsMax[axis];
        }
        if (terrainCones) {
            TerrainNormalCone cone;
            if (BuildTerrainNormalCone(current, vertexData, vertexStride, cone)) {
                // 地形は、バウンディングボックスの 4 つ目の要素 (w、幾何の境界には使わない余白) に円錐の情報を詰める。円錐を使わない通常の静的 meshlet では 0 のまま。
                staged.descriptor.boundsMin[3] = std::bit_cast<float>(cone.packedAxisCutoff);
                staged.descriptor.boundsMax[3] = cone.apexDistance;
            }
        }
        if (!clusterRanges.empty()) {
            staged.descriptor.boundsMin[3] = std::bit_cast<float>(clusterRanges[clusterRangeIndex].node);
        }
        stagedDescriptors.push_back(staged);
        vertexLookup.insert(vertexLookup.end(), current.vertices.begin(), current.vertices.end());
        primitives.insert(primitives.end(), current.primitives.begin(), current.primitives.end());
        size_t descriptorBytes = 0;
        size_t lookupBytes = 0;
        size_t primitiveBytes = 0;
        size_t stagedBytes = 0;
        if (!CheckedMultiply(stagedDescriptors.size(), sizeof(MeshletDescriptor), descriptorBytes) ||
            !CheckedMultiply(vertexLookup.size(), sizeof(uint32_t), lookupBytes) ||
            !CheckedMultiply(primitives.size(), sizeof(std::array<uint32_t, 3>), primitiveBytes) ||
            !CheckedAdd(descriptorBytes, lookupBytes, stagedBytes) ||
            !CheckedAdd(stagedBytes, primitiveBytes, stagedBytes) ||
            stagedBytes > kMaximumBlobBytes) {
            return false;
        }
        for (uint32_t vertexIndex : current.vertices) {
            localIndex[vertexIndex] = kUnassignedLocalIndex;
        }
        ResetWorkingMeshlet(current);
        return true;
    };

    // 三角形を 1 つずつ見る。まず、クラスターの境目なら今の meshlet を確定する (別のクラスターの三角形を混ぜないため)。
    for (size_t firstIndex = 0; firstIndex < indexCount; firstIndex += 3) {
        if (!clusterRanges.empty() && firstIndex == clusterRanges[clusterRangeIndex].endIndex) {
            if (!flushMeshlet()) {
                return false;
            }
            ++clusterRangeIndex;
        }
        uint32_t triangle[3]{};
        std::memcpy(triangle, indexData + firstIndex * sizeof(uint32_t),
                    sizeof(triangle));
        for (uint32_t vertexIndex : triangle) {
            if (vertexIndex >= vertexCount) {
                return false;
            }
        }

        // この三角形を足すと、meshlet に何個新しい頂点が増えるかを数える。同じ三角形の中で同じ頂点が重なる場合は 1 回だけ数える。
        uint32_t additionalVertices = 0;
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t candidate = triangle[corner];
            if (localIndex[candidate] != kUnassignedLocalIndex) {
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

        // 三角形数か頂点数が上限を超えるなら、先に今の meshlet を確定して新しく始める。
        if (current.primitives.size() == kMaximumMeshletPrimitives ||
            current.vertices.size() + additionalVertices > kMaximumMeshletVertices) {
            if (!flushMeshlet()) {
                return false;
            }
        }

        // 三角形の 3 つの頂点を meshlet 内の番号に直して追加する。初めて出てきた頂点は、位置を読んで番号を振り、境界ボックスも広げる。
        std::array<uint32_t, 3> localTriangle{};
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t vertexIndex = triangle[corner];
            uint8_t local = localIndex[vertexIndex];
            if (local == kUnassignedLocalIndex) {
                float position[3]{};
                if (!ReadPosition(vertexData, vertexStride, vertexIndex, position)) {
                    return false;
                }
                local = static_cast<uint8_t>(current.vertices.size());
                localIndex[vertexIndex] = local;
                current.vertices.push_back(vertexIndex);
                IncludePosition(current, position);
            }
            localTriangle[corner] = local;
        }
        current.primitives.push_back(localTriangle);
    }

    // 最後の meshlet を確定し、全体の大きさ (記述子 + 頂点参照 + 三角形表) を検査する。32 ビットで表せて、4 の倍数であることも確認する。
    if (!flushMeshlet() || stagedDescriptors.empty() ||
        stagedDescriptors.size() > kMaximumMeshletCount) {
        return false;
    }

    size_t descriptorBytes = 0;
    size_t vertexLookupBytes = 0;
    size_t primitiveBytes = 0;
    size_t totalBytes = 0;
    if (!CheckedMultiply(stagedDescriptors.size(), sizeof(MeshletDescriptor), descriptorBytes)
        || !CheckedMultiply(vertexLookup.size(), sizeof(uint32_t), vertexLookupBytes)
        || !CheckedMultiply(primitives.size(), sizeof(std::array<uint32_t, 3>), primitiveBytes)) {
        return false;
    }
    if (!CheckedAdd(descriptorBytes, vertexLookupBytes, totalBytes)
        || !CheckedAdd(totalBytes, primitiveBytes, totalBytes)) {
        return false;
    }
    const bool validBlobSize = totalBytes != 0 && totalBytes <= kMaximumBlobBytes
        && totalBytes <= (std::numeric_limits<uint32_t>::max)() && (totalBytes & 3u) == 0;
    if (!validBlobSize) {
        return false;
    }

    // 記述子に、頂点参照表と三角形表の先頭位置 (ブロブの先頭からのバイト数) を書き込む。表の大きさが決まった今、初めて計算できる。
    std::vector<MeshletDescriptor> descriptors;
    descriptors.reserve(stagedDescriptors.size());
    for (const StagedDescriptor& staged : stagedDescriptors) {
        const size_t vertexOffset = descriptorBytes +
            static_cast<size_t>(staged.vertexLookupElementOffset) * sizeof(uint32_t);
        const size_t primitiveOffset = descriptorBytes + vertexLookupBytes +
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

    // 記述子・頂点参照・三角形表を、この順に 1 つのブロブへ詰める。
    std::vector<uint8_t> blob(totalBytes);
    std::memcpy(blob.data(), descriptors.data(), descriptorBytes);
    std::memcpy(blob.data() + descriptorBytes, vertexLookup.data(), vertexLookupBytes);
    std::memcpy(blob.data() + descriptorBytes + vertexLookupBytes,
                primitives.data(), primitiveBytes);
    outBlob.swap(blob);
    outMeshletCount = static_cast<uint32_t>(descriptors.size());
    return true;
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
    if (!BuildMeshlets(vertexBytes, vertices.size_bytes(), static_cast<uint32_t>(vertices.size()), sizeof(VertexType),
        indexBytes, hierarchy.indices.size() * sizeof(uint32_t), static_cast<uint32_t>(hierarchy.indices.size()),
        false, packed.bytes, packed.meshletCount, hierarchy.ranges)) {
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
    return BuildMeshlets(vertexData, vertexDataBytes, vertexCount, vertexStride, indexData,
        indexDataBytes, indexCount, false, outBlob, outMeshletCount);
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
    return PrepareImpl(resources, vertexBuffer, indexBuffer, vertexCount, vertexStride,
        indexCount, false, outGeometry, clusters, paged);
}

// 地形用に meshlet を用意する。頂点数はバッファの大きさと固定のストライドから逆算し、法線の円錐も作る。
bool MeshletGeometryCache::PrepareTerrain(ResourceManager& resources,
    ResourceHandle<BufferTag> vertexBuffer, ResourceHandle<BufferTag> indexBuffer,
    uint32_t indexCount, MeshletGeometry& outGeometry)
{
    return PrepareImpl(resources, vertexBuffer, indexBuffer, 0, kTerrainVertexStride,
        indexCount, true, outGeometry, nullptr, false);
}

// meshlet の準備の本体。流れは、(1) 引数とバッファの性質を検査、(2) キャッシュを探す (内容の版が同じなら再利用)、
// (3) CPU で meshlet を構築 (またはクラスターの結果を使う)、(4) 構築中にバッファが書き換わっていないか確認、(5) GPU 用のブロブバッファを作ってキャッシュへ登録、の順。
// 構築のような重い処理は、キャッシュのロックの外で行う (他のスレッドを待たせないため)。ロックを取り直したときは、状態が変わっていないかをもう一度確かめる。
bool MeshletGeometryCache::PrepareImpl(ResourceManager& resources,
    ResourceHandle<BufferTag> vertexBuffer, ResourceHandle<BufferTag> indexBuffer,
    uint32_t vertexCount, uint32_t vertexStride, uint32_t indexCount,
    bool terrainCones, MeshletGeometry& outGeometry, const MeshletClusterData* clusters, bool paged)
{
    if (!vertexBuffer.IsValid() || !indexBuffer.IsValid() || (!terrainCones && vertexCount == 0) ||
        vertexStride < 12 || (vertexStride & 3u) != 0 ||
        indexCount == 0 || indexCount % 3 != 0 ||
        static_cast<uint64_t>(indexCount / 3u) >
            static_cast<uint64_t>(kMaximumMeshletCount) * kMaximumMeshletPrimitives) {
        return false;
    }

    BufferResourceMetadata vertexMetadata{};
    BufferResourceMetadata indexMetadata{};
    if (!resources.Buffers().GetMetadata(vertexBuffer, vertexMetadata)
        || !resources.Buffers().GetMetadata(indexBuffer, indexMetadata)) {
        return false;
    }

    // CPU が読める安定した頂点・インデックス列だけを構築元に使う。
    const bool readableVertexData = vertexMetadata.cpuReadable && !vertexMetadata.gpuWritable
        && !vertexMetadata.indexBuffer;
    if (!readableVertexData) {
        return false;
    }
    const bool readableIndexData = indexMetadata.cpuReadable && !indexMetadata.gpuWritable && indexMetadata.indexBuffer;
    if (!readableIndexData) {
        return false;
    }
    if (vertexMetadata.stride != vertexStride || vertexMetadata.contentVersion == 0 || indexMetadata.contentVersion == 0) {
        return false;
    }

    if (terrainCones) {
        const size_t count = vertexMetadata.sizeBytes / vertexStride;
        if (vertexMetadata.sizeBytes % vertexStride != 0 || count == 0 || count > UINT32_MAX) {
            return false;
        }
        vertexCount = static_cast<uint32_t>(count);
    }
    // 取り込み時に作った階層 (クラスター) は、元の頂点・インデックスバッファの中身を指している。更新されたバッファでは番号が合わなくなるので、その場合は使わず従来の経路で作る。
    if (clusters && (vertexMetadata.contentVersion != 1 || indexMetadata.contentVersion != 1)) {
        return false;
    }

    size_t requiredVertexBytes = 0;
    size_t requiredIndexBytes = 0;
    if (!CheckedMultiply(vertexCount, vertexStride, requiredVertexBytes) ||
        !CheckedMultiply(indexCount, sizeof(uint32_t), requiredIndexBytes) ||
        requiredVertexBytes > vertexMetadata.sizeBytes ||
        requiredIndexBytes > indexMetadata.sizeBytes ||
        requiredVertexBytes > kMaximumBlobBytes ||
        requiredVertexBytes > (std::numeric_limits<uint32_t>::max)() ||
        (vertexMetadata.sizeBytes & 3u) != 0) {
        return false;
    }

    if (paged && (!clusters || clusters->streamMetadata.empty())) {
        return false;
    }
    // キャッシュの検索キー。バッファ・サイズ・種類 (地形・クラスター・ページ) の組み合わせ。
    const InputKey key{ vertexBuffer, indexBuffer, vertexCount, vertexStride, indexCount, terrainCones, clusters != nullptr, paged };
    std::vector<ResourceHandle<BufferTag>> releaseHandles;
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

        // 同じキーで、しかも頂点・インデックスの版も同じなら、前回の結果をそのまま返す。版が違う古いエントリは捨てる (ブロブの解放はロックの外で行う)。
        auto found = m_entries.find(key);
        if (found != m_entries.end() &&
            found->second.vertexVersion == vertexMetadata.contentVersion &&
            found->second.indexVersion == indexMetadata.contentVersion) {
            found->second.lastUseStamp = ++m_useStamp;
            if (found->second.rejected) {
                return false;
            }
            outGeometry = found->second.geometry;
            return true;
        }
        if (found != m_entries.end()) {
            m_cachedBytes -= found->second.blobBytes;
            if (found->second.geometry.blob.IsValid()) {
                releaseHandles.push_back(found->second.geometry.blob);
            }
            m_entries.erase(found);
        }
    }
    ReleaseBlobs(resources, releaseHandles);

    // 構築に進む。GPU から読める (bindless の SRV 番号を持つ) 頂点バッファでなければ使えない。
    IBuffer* sourceVertexBuffer = resources.Get(vertexBuffer);
    if (!sourceVertexBuffer || sourceVertexBuffer->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }

    // meshlet の中身を作る。クラスターの結果があればそれを使い、無ければバッファの中身を CPU に読み戻して構築する。
    std::vector<uint8_t> generated;
    uint32_t meshletCount = 0;
    bool validBlob = true;
    if (clusters) {
        meshletCount = clusters->meshletCount;
    } else {
        std::vector<uint8_t> vertexBytes(requiredVertexBytes);
        std::vector<uint8_t> indexBytes(requiredIndexBytes);
        IBuffer* sourceIndexBuffer = resources.Get(indexBuffer);
        if (!sourceIndexBuffer || !sourceVertexBuffer->CopyData(0, requiredVertexBytes, vertexBytes.data())
            || !sourceIndexBuffer->CopyData(0, requiredIndexBytes, indexBytes.data())) {
            return false;
        }
        validBlob = BuildMeshlets(vertexBytes.data(), vertexBytes.size(), vertexCount, vertexStride,
            indexBytes.data(), indexBytes.size(), indexCount, terrainCones, generated, meshletCount);
    }
    const auto& blobBytes = clusters ? (paged ? clusters->streamMetadata : clusters->bytes) : generated;

    // 構築に時間がかかっている間に、元のバッファが書き換えられていないかを再確認する。
    BufferResourceMetadata verifiedVertexMetadata{};
    BufferResourceMetadata verifiedIndexMetadata{};
    if (!resources.Buffers().GetMetadata(vertexBuffer, verifiedVertexMetadata) ||
        !resources.Buffers().GetMetadata(indexBuffer, verifiedIndexMetadata) ||
        !SameInputVersions(verifiedVertexMetadata, verifiedIndexMetadata,
                           vertexMetadata.contentVersion, indexMetadata.contentVersion)) {
        return false;
    }

    // 構築に失敗した場合は、失敗した事実もキャッシュに残す (rejected)。同じ入力で何度も重い構築をやり直さないため。
        // ただし別のスレッドが先に成功結果を登録していたら、それを使う。
    if (!validBlob) {
        std::vector<ResourceHandle<BufferTag>> evictedHandles;
        bool reusedGeometry = false;
        bool wasRejected = false;
        bool rememberedFailure = false;
        {
            std::lock_guard lock(m_mutex);
            if (!m_releasing && m_ownerInstanceId == resources.GetInstanceId()) {
                auto found = m_entries.find(key);
                if (found != m_entries.end() &&
                    found->second.vertexVersion == vertexMetadata.contentVersion &&
                    found->second.indexVersion == indexMetadata.contentVersion) {
                    found->second.lastUseStamp = ++m_useStamp;
                    wasRejected = found->second.rejected;
                    if (!wasRejected) {
                        outGeometry = found->second.geometry;
                        reusedGeometry = true;
                    }
                } else {
                    if (found != m_entries.end()) {
                        m_cachedBytes -= found->second.blobBytes;
                        if (found->second.geometry.blob.IsValid()) {
                            evictedHandles.push_back(found->second.geometry.blob);
                        }
                        m_entries.erase(found);
                    }
                    while (m_entries.size() >= kMaximumCacheEntries && !m_entries.empty()) {
                        auto oldest = std::min_element(m_entries.begin(), m_entries.end(),
                            [](const auto& left, const auto& right) {
                                return left.second.lastUseStamp < right.second.lastUseStamp;
                            });
                        if (oldest == m_entries.end()) {
                            break;
                        }
                        m_cachedBytes -= oldest->second.blobBytes;
                        if (oldest->second.geometry.blob.IsValid()) {
                            evictedHandles.push_back(oldest->second.geometry.blob);
                        }
                        m_entries.erase(oldest);
                    }
                    if (m_entries.size() < kMaximumCacheEntries) {
                        Entry entry{};
                        entry.vertexVersion = vertexMetadata.contentVersion;
                        entry.indexVersion = indexMetadata.contentVersion;
                        entry.lastUseStamp = ++m_useStamp;
                        entry.rejected = true;
                        m_entries.emplace(key, entry);
                        rememberedFailure = true;
                    }
                }
            }
        }
        ReleaseBlobs(resources, evictedHandles);
        if (reusedGeometry) {
            return true;
        }
        if (rememberedFailure) {
            FBZZ_LOG_WARN("MeshletGeometryCache: geometry failed meshlet validation or blob capacity");
        }
        return false;
    }

    // 全体の境界ボックスを求め、記述子の値が壊れていないかも兼ねて検査する。
    std::array<float, 3> aggregateBoundsMin{};
    std::array<float, 3> aggregateBoundsMax{};
    if (!CalculateAggregateBounds(blobBytes, meshletCount,
                                  aggregateBoundsMin, aggregateBoundsMax)) {
        FBZZ_LOG_ERROR("MeshletGeometryCache: packed descriptors contain invalid aggregate bounds");
        return false;
    }

    if (blobBytes.size() > kMaximumCacheBytes) {
        return false;
    }
    // ブロブを GPU のバッファとして作る (シェーダーが meshlet の情報を読む)。作れなかった・SRV が無いなら、解放して失敗とする。
    ResourceHandle<BufferTag> blob = resources.Buffers().CreateVertex(
        blobBytes.data(), blobBytes.size(), sizeof(uint32_t));
    if (!blob.IsValid()) {
        FBZZ_LOG_WARN("MeshletGeometryCache: backend failed to create the packed blob buffer");
        return false;
    }

    IBuffer* uploadedBlob = resources.Get(blob);
    if (!uploadedBlob || uploadedBlob->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        resources.Release(blob);
        return false;
    }

    // 登録の直前にも版を確かめる。バッファ作成の間に書き換えられていたら、作ったブロブは捨てる。
    BufferResourceMetadata finalVertexMetadata{};
    BufferResourceMetadata finalIndexMetadata{};
    if (!resources.Buffers().GetMetadata(vertexBuffer, finalVertexMetadata) ||
        !resources.Buffers().GetMetadata(indexBuffer, finalIndexMetadata) ||
        !SameInputVersions(finalVertexMetadata, finalIndexMetadata,
                           vertexMetadata.contentVersion, indexMetadata.contentVersion)) {
        resources.Release(blob);
        return false;
    }

    // 結果をまとめ、キャッシュへ登録する。入れる余地がなければ、使用時刻 (lastUseStamp) が一番古いエントリから順に追い出す (LRU 方式)。
    MeshletGeometry geometry{ blob, meshletCount, vertexCount, vertexStride, indexCount };
    geometry.boundsMin = aggregateBoundsMin;
    geometry.boundsMax = aggregateBoundsMax;
    geometry.clusterNodeOffsetBytes = clusters ? (paged ? clusters->streamNodeOffsetBytes : clusters->nodeOffsetBytes) : 0;
    std::vector<ResourceHandle<BufferTag>> evictedHandles;
    bool stored = false;
    bool accepted = false;
    {
        std::lock_guard lock(m_mutex);
        if (!m_releasing && m_ownerInstanceId == resources.GetInstanceId()) {
            auto found = m_entries.find(key);
            if (found != m_entries.end() &&
                found->second.vertexVersion == vertexMetadata.contentVersion &&
                found->second.indexVersion == indexMetadata.contentVersion) {
                found->second.lastUseStamp = ++m_useStamp;
                outGeometry = found->second.geometry;
                accepted = true;
            } else {
                if (found != m_entries.end()) {
                    m_cachedBytes -= found->second.blobBytes;
                    if (found->second.geometry.blob.IsValid()) {
                        evictedHandles.push_back(found->second.geometry.blob);
                    }
                    m_entries.erase(found);
                }
                while (!m_entries.empty() &&
                       (m_entries.size() >= kMaximumCacheEntries ||
                        blobBytes.size() > kMaximumCacheBytes - m_cachedBytes)) {
                    auto oldest = std::min_element(m_entries.begin(), m_entries.end(),
                        [](const auto& left, const auto& right) {
                            return left.second.lastUseStamp < right.second.lastUseStamp;
                        });
                    if (oldest == m_entries.end()) {
                        break;
                    }
                    m_cachedBytes -= oldest->second.blobBytes;
                    if (oldest->second.geometry.blob.IsValid()) {
                        evictedHandles.push_back(oldest->second.geometry.blob);
                    }
                    m_entries.erase(oldest);
                }
                if (m_entries.size() < kMaximumCacheEntries &&
                    blobBytes.size() <= kMaximumCacheBytes - m_cachedBytes) {
                    Entry entry{};
                    entry.vertexVersion = vertexMetadata.contentVersion;
                    entry.indexVersion = indexMetadata.contentVersion;
                    entry.lastUseStamp = ++m_useStamp;
                    entry.blobBytes = blobBytes.size();
                    entry.geometry = geometry;
                    m_entries.emplace(key, entry);
                    m_cachedBytes += blobBytes.size();
                    outGeometry = geometry;
                    stored = true;
                    accepted = true;
                }
            }
        }
    }
    ReleaseBlobs(resources, evictedHandles);
    if (!stored) {
        resources.Release(blob);
    }
    return accepted;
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
