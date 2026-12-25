/// @file    ClusterLodResultTests.cpp
/// @brief   クラスター LOD の結果が、作り方やスレッドの数によらず同じで、三角形を失わないことを確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <TestKit/TestKit.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <Graphics/RHI/Geometry/WaterSurfaceCluster.hpp>
#include "RHI/Geometry/StaticClusterLod.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace fbzz::tests {
namespace {

class ClusterLodResultTest : public testkit::Fixture {};

/// 位置と三角形だけの形状。
struct Surface {
    std::vector<math::Vector3> positions;  ///< 頂点の位置。
    std::vector<uint32_t> indices;  ///< 三角形の頂点番号。
};

/// 細かい凹凸のある 48 x 48 マスの面を作る。左右の半分は別々の頂点を持つので、中央の列には同じ位置の頂点が 2 つずつある。
/// 座標は 2 進数でちょうど表せる値だけを使い、どの環境でも同じになるようにする。
Surface MakeBumpySurface()
{
    constexpr uint32_t CELLS = 48;
    constexpr uint32_t HALF = CELLS / 2;
    Surface surface;
    for (uint32_t side = 0; side < 2; ++side) {
        const auto base = static_cast<uint32_t>(surface.positions.size());
        for (uint32_t y = 0; y <= CELLS; ++y) {
            for (uint32_t x = 0; x <= HALF; ++x) {
                const uint32_t column = side * HALF + x;
                const uint32_t noise = ((column * 73856093u) ^ (y * 19349663u)) >> 7u;
                surface.positions.push_back({
                    static_cast<float>(column) + static_cast<float>(noise % 13u) * 0.03125f,
                    static_cast<float>((noise / 13u) % 17u) * 0.0625f,
                    static_cast<float>(y) + static_cast<float>((noise / 221u) % 11u) * 0.03125f});
            }
        }
        for (uint32_t y = 0; y < CELLS; ++y) {
            for (uint32_t x = 0; x < HALF; ++x) {
                const uint32_t a = base + y * (HALF + 1) + x;
                const uint32_t c = a + HALF + 1;
                surface.indices.insert(surface.indices.end(), {a, c, a + 1, a + 1, c, c + 1});
            }
        }
    }
    return surface;
}

/// 面の中央から triangleCount 枚だけを取り出し、使う頂点だけに番号を振り直す。
Surface TakeTriangles(const Surface& surface, size_t triangleCount)
{
    Surface part;
    std::vector<uint32_t> numbers(surface.positions.size(), UINT32_MAX);
    const size_t begin = (surface.indices.size() / 3 - triangleCount) / 2 * 3;
    for (size_t i = begin; i < begin + triangleCount * 3; ++i) {
        const uint32_t vertex = surface.indices[i];
        if (numbers[vertex] == UINT32_MAX) {
            numbers[vertex] = static_cast<uint32_t>(part.positions.size());
            part.positions.push_back(surface.positions[vertex]);
        }
        part.indices.push_back(numbers[vertex]);
    }
    return part;
}

template<typename VertexType>
std::vector<VertexType> MakeVertices(const Surface& surface)
{
    std::vector<VertexType> vertices(surface.positions.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        vertices[i].position = surface.positions[i];
    }
    return vertices;
}

/// 9 m ごとに骨が変わるスキン付きの頂点を作る。
std::vector<renderer::SkinnedVertex> MakeSkinnedVertices(const Surface& surface)
{
    auto vertices = MakeVertices<renderer::SkinnedVertex>(surface);
    for (auto& vertex : vertices) {
        const uint32_t bone = static_cast<uint32_t>(vertex.position.x) / 9u;
        vertex.boneIndices[0] = bone;
        vertex.boneIndices[1] = bone + 1u;
        vertex.boneWeights[0] = 0.75f;
        vertex.boneWeights[1] = 0.25f;
    }
    return vertices;
}

/// FNV-1a。結果の全部のバイトを 1 つの値にまとめる。
class Fingerprint {
public:
    template<typename T>
    void Add(const std::vector<T>& values)
    {
        AddBytes(values.data(), values.size() * sizeof(T));
    }

    void AddBytes(const void* data, size_t size)
    {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) {
            m_value = (m_value ^ bytes[i]) * 1099511628211ull;
        }
    }

    [[nodiscard]] uint64_t Value() const { return m_value; }

private:
    uint64_t m_value = 14695981039346656037ull;  ///< ここまでの値。
};

uint64_t FingerprintOf(const renderer::MeshletClusterData& data)
{
    Fingerprint print;
    print.Add(data.bytes);
    print.Add(data.streamMetadata);
    print.Add(data.streamTable);
    for (size_t page = 0; page < data.streamPages.size(); ++page) {
        print.AddBytes(&data.streamPages[page].depth, sizeof(uint32_t));
        print.Add(data.PackStreamPage(page));
    }
    return print.Value();
}

template<typename VertexType>
uint64_t BuildFingerprint(const std::vector<VertexType>& vertices, const std::vector<uint32_t>& indices)
{
    renderer::MeshletClusterData data;
    if (!renderer::MeshletGeometryBuilder::BuildClusters(std::span<const VertexType>(vertices), indices, data)) {
        return 0;
    }
    return FingerprintOf(data);
}

/// 29 個に 1 つの頂点を動かせないことにした水面の結果。
uint64_t BuildWaterFingerprint(const Surface& surface)
{
    std::vector<uint8_t> fixedVertices(surface.positions.size());
    for (size_t i = 0; i < fixedVertices.size(); i += 29) {
        fixedVertices[i] = 1;
    }
    std::vector<renderer::WaterSurfaceCluster> clusters;
    std::vector<uint32_t> indices;
    if (!renderer::BuildWaterSurfaceClusters(MakeVertices<renderer::WaterVertex>(surface), surface.indices, fixedVertices,
        clusters, indices)) {
        return 0;
    }
    Fingerprint print;
    print.Add(clusters);
    print.Add(indices);
    return print.Value();
}

} // namespace

/// @brief The result stays bit-identical to the one recorded from the original sequential builder.
/// @note 期待値は、1 本のスレッドで再帰的に作っていた最初の実装 (2026-11-11) の結果を記録したもの。簡略化の規則を変えたときだけ取り直す。
TEST_F(ClusterLodResultTest, ResultMatchesTheRecordedOne)
{
    struct Expected {
        size_t triangles;  ///< 三角形の数。
        uint64_t still;  ///< 静的な形状の結果。
        uint64_t skinned;  ///< スキン付きの形状の結果。
        uint64_t water;  ///< 水面の結果。
    };
    constexpr std::array EXPECTED{
        Expected{193, 0x237de604e2d13533ull, 0xbc1728d9d1582df9ull, 0x417bc6609136ef51ull},
        Expected{385, 0x75a48fe51fdd6038ull, 0xa4fc3c2d01d8934bull, 0x807d5f6baf84d03aull},
        Expected{770, 0x17f9340382440ca0ull, 0xbc295f9420049befull, 0x098f2c7975649794ull},
        Expected{1540, 0x30560f9518c380c1ull, 0x141a34e2e62e7bd8ull, 0xb35eb8f04d05fe44ull},
        Expected{4608, 0xa6c9a9baa4365586ull, 0x05d18e9998129e18ull, 0xc35eea07ae8e7624ull},
    };
    const Surface whole = MakeBumpySurface();
    for (const Expected& expected : EXPECTED) {
        SCOPED_TRACE(expected.triangles);
        const Surface surface = TakeTriangles(whole, expected.triangles);
        EXPECT_EQ(BuildFingerprint(MakeVertices<renderer::Vertex>(surface), surface.indices), expected.still);
        EXPECT_EQ(BuildFingerprint(MakeSkinnedVertices(surface), surface.indices), expected.skinned);
        EXPECT_EQ(BuildWaterFingerprint(surface), expected.water);
    }
}

/// @brief The finest clusters hold every source triangle, whatever the triangle count is.
/// @note 半分に分け続けると、同じ深さの枝でも三角形の数が 1 つ違う。片方だけが葉になる大きさでは、枝を取りこぼしやすい。
TEST_F(ClusterLodResultTest, FinestClustersHoldEveryTriangle)
{
    const Surface whole = MakeBumpySurface();
    for (const size_t leafMultiple : {size_t{2}, size_t{4}, size_t{8}, size_t{16}}) {
        for (size_t extra = 0; extra <= leafMultiple; ++extra) {
            const size_t triangleCount = 192 * leafMultiple + extra;
            SCOPED_TRACE(triangleCount);
            const Surface surface = TakeTriangles(whole, triangleCount);
            renderer::MeshletClusterData data;
            ASSERT_TRUE(renderer::MeshletGeometryBuilder::BuildClusters(
                std::span<const renderer::Vertex>(MakeVertices<renderer::Vertex>(surface)), surface.indices, data));
            std::vector<renderer::StaticClusterNode> nodes((data.bytes.size() - data.nodeOffsetBytes) / sizeof(renderer::StaticClusterNode));
            std::memcpy(nodes.data(), data.bytes.data() + data.nodeOffsetBytes, nodes.size() * sizeof(renderer::StaticClusterNode));
            size_t finest = 0;
            for (uint32_t i = 0; i < data.meshletCount; ++i) {
                renderer::MeshletDescriptor meshlet;
                std::memcpy(&meshlet, data.bytes.data() + i * sizeof(meshlet), sizeof(meshlet));
                const auto node = std::bit_cast<uint32_t>(meshlet.boundsMin[3]);
                ASSERT_LT(node, nodes.size());
                finest += nodes[node].error == 0.0f ? meshlet.primitiveCount : 0u;
            }
            EXPECT_EQ(finest, triangleCount);
        }
    }
}

/// @brief The data that stays in memory for every loaded mesh has no unused capacity.
/// @note std::vector は大きさを変えると余分に確保する。メッシュの数だけ残るデータなので、余りはそのままメモリの無駄になる。
TEST_F(ClusterLodResultTest, KeptDataHasNoUnusedCapacity)
{
    const Surface surface = MakeBumpySurface();
    renderer::MeshletClusterData data;
    ASSERT_TRUE(renderer::MeshletGeometryBuilder::BuildClusters(
        std::span<const renderer::Vertex>(MakeVertices<renderer::Vertex>(surface)), surface.indices, data));
    EXPECT_EQ(data.bytes.capacity(), data.bytes.size());
    EXPECT_EQ(data.streamMetadata.capacity(), data.streamMetadata.size());
}

/// @brief Building the same mesh again gives the same result, although its branches are shared between threads.
TEST_F(ClusterLodResultTest, RepeatedBuildsAreIdentical)
{
    const Surface surface = MakeBumpySurface();
    const auto vertices = MakeVertices<renderer::Vertex>(surface);
    const uint64_t first = BuildFingerprint(vertices, surface.indices);
    ASSERT_NE(first, 0u);
    for (int repeat = 0; repeat < 50; ++repeat) {
        ASSERT_EQ(BuildFingerprint(vertices, surface.indices), first);
    }
}

} // namespace fbzz::tests
