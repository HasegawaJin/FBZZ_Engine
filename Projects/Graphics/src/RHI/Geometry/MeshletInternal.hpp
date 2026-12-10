/// @file    MeshletInternal.hpp
/// @brief   meshlet の構築 (組み立て・地形の円錐) とキャッシュが共有する、src 内部だけの定義。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include "StaticClusterLod.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace fbzz::renderer::meshlet_detail {


/// meshlet とキャッシュの上限値。
/// 1 meshlet が持てる頂点数・三角形数。局所番号を uint8 で持ち、1 つのグループとして GPU の 1 スレッドグループで処理するための小さな単位。
/// 64 頂点・126 三角形は NVIDIA が推奨する上限。三角形の索引は 128 バイト単位で確保され、先頭 4 バイトを三角形の数に使うので、
/// 3 x 126 + 4 = 382 バイトがちょうど 3 ブロック (384 バイト) に収まる。127 個にすると次のブロックへはみ出す。
/// @see https://developer.nvidia.com/blog/introduction-turing-mesh-shaders/ Introduction to Turing Mesh Shaders
constexpr uint32_t kMaximumMeshletVertices = 64;
constexpr uint32_t kMaximumMeshletPrimitives = 126;
/// 1 つのジオメトリが持てる meshlet 数の上限。
constexpr uint32_t kMaximumMeshletCount = 65535;
/// 1 つのブロブ (記述子 + 頂点参照 + 三角形の表) の最大バイト数。メモリの使いすぎを防ぐ。
constexpr size_t kMaximumBlobBytes = 256u * 1024u * 1024u;
/// 「まだ meshlet 内の番号が決まっていない頂点」の印。局所番号は uint8 なので、その最大値 (255) を使う (上限は 64 頂点なので本物の番号とは重ならない)。
constexpr uint8_t kUnassignedLocalIndex = (std::numeric_limits<uint8_t>::max)();
static_assert(sizeof(std::array<uint32_t, 3>) == 12);

/// 組み立て中の meshlet。三角形を 1 つずつ足し、上限に達したら確定させて次の meshlet を始める。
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

/// 地形の meshlet の「法線の円錐」。軸と cutoff を 8 ビットずつ詰めた値 + 頂点までの距離。GPU 側で、裏向きの meshlet を捨てる判定 (cone culling) に使う。
struct TerrainNormalCone {
    uint32_t packedAxisCutoff;
    float apexDistance;
};

/// 掛け算が size_t であふれないか確かめてから計算する。あふれるなら false。サイズ計算の安全のため。
[[nodiscard]] inline bool CheckedMultiply(size_t left, size_t right, size_t& out)
{
    if (left != 0 && right > (std::numeric_limits<size_t>::max)() / left) {
        return false;
    }
    out = left * right;
    return true;
}

/// 足し算が size_t であふれないか確かめてから計算する。あふれるなら false。
[[nodiscard]] inline bool CheckedAdd(size_t left, size_t right, size_t& out)
{
    if (right > (std::numeric_limits<size_t>::max)() - left) {
        return false;
    }
    out = left + right;
    return true;
}

/// 頂点バッファから、頂点番号の位置 (先頭の float 3 つ) を読む。NaN や無限大が混じっていれば false (壊れた頂点を meshlet に入れないため)。
[[nodiscard]] inline bool ReadPosition(const uint8_t* vertexData, uint32_t vertexStride,
                                uint32_t vertexIndex, float position[3])
{
    const size_t offset = static_cast<size_t>(vertexIndex) * vertexStride;
    std::memcpy(position, vertexData + offset, sizeof(float) * 3);
    return std::isfinite(position[0]) && std::isfinite(position[1]) &&
           std::isfinite(position[2]);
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

/// @brief 地形の meshlet の法線の円錐を作る (MeshletTerrainCone.cpp)。安全に決められなければ false を返す。
/// @param[in] meshlet 確定前の meshlet。
/// @param[in] vertexData 頂点のバイト列。
/// @param[in] vertexStride 頂点 1 つぶんの間隔 [byte]。
/// @param[out] out 円錐 (軸と cutoff を詰めた値と、頂点までの距離)。
[[nodiscard]] bool BuildTerrainNormalCone(const WorkingMeshlet& meshlet, const uint8_t* vertexData,
                                         uint32_t vertexStride, TerrainNormalCone& out);

/// @brief 頂点・インデックスの配列から meshlet のブロブを作る (MeshletBuilder.cpp)。
/// @param[in] source 入力一式。
/// @param[out] outBlob 記述子・頂点参照表・三角形表を並べたブロブ。
/// @param[out] outMeshletCount meshlet の数。
[[nodiscard]] bool BuildMeshlets(const MeshletSource& source, std::vector<uint8_t>& outBlob, uint32_t& outMeshletCount);

} // namespace fbzz::renderer::meshlet_detail
