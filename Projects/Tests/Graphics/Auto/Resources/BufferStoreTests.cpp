/// @file    BufferStoreTests.cpp
/// @brief   BufferStore の生成・メタデータ・状態の読み取り・定数バッファの一括更新・Mesh のバッファの返却を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <TestKit/Engine/SharedMeshContent.hpp>
#include <Graphics/RHI/Resources/AccelerationStructure.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/Resources/BufferStore.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {
class BufferStoreTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 頂点バッファのメタデータは生成時の容量・間隔・世代を持ち、内容版は 1 から始まる。
TEST_F(BufferStoreTest, VertexBufferMetadataDescribesTheNewBuffer)
{
    renderer::ResourceManager resources(m_device);
    const std::array<std::uint8_t, 16> bytes = {};

    const auto vertex = resources.Buffers().CreateVertex(bytes.data(), bytes.size(), 8);
    renderer::BufferResourceMetadata metadata;

    ASSERT_TRUE(resources.Buffers().GetMetadata(vertex, metadata));
    EXPECT_EQ(metadata.generation, vertex.gen);
    EXPECT_EQ(metadata.sizeBytes, 16u);
    EXPECT_EQ(metadata.stride, 8u);
    EXPECT_EQ(metadata.contentVersion, 1u);
    EXPECT_TRUE(metadata.cpuReadable);
    EXPECT_FALSE(metadata.gpuWritable);
    EXPECT_FALSE(metadata.indexBuffer);
    EXPECT_TRUE(metadata.live);
}

/// @brief 初期データの無い頂点バッファは CPU から読めず、インデックスバッファは 4 バイト間隔で添字用の印を持つ。
TEST_F(BufferStoreTest, MetadataMarksEmptyVertexAndIndexBuffers)
{
    renderer::ResourceManager resources(m_device);
    const std::array<std::uint32_t, 6> indices = { 0, 1, 2, 2, 1, 3 };

    const auto empty = resources.Buffers().CreateVertex(nullptr, 32, 4);
    const auto index = resources.Buffers().CreateIndex(indices.data(), static_cast<std::uint32_t>(indices.size()));
    renderer::BufferResourceMetadata emptyMetadata;
    renderer::BufferResourceMetadata indexMetadata;

    ASSERT_TRUE(resources.Buffers().GetMetadata(empty, emptyMetadata));
    ASSERT_TRUE(resources.Buffers().GetMetadata(index, indexMetadata));
    EXPECT_FALSE(emptyMetadata.cpuReadable);
    EXPECT_EQ(indexMetadata.sizeBytes, indices.size() * sizeof(std::uint32_t));
    EXPECT_EQ(indexMetadata.stride, sizeof(std::uint32_t));
    EXPECT_TRUE(indexMetadata.indexBuffer);
    EXPECT_TRUE(indexMetadata.cpuReadable);
}

/// @brief Update は内容を書き換えて内容版を進める。容量を超える更新は内容版を進めない。
TEST_F(BufferStoreTest, UpdateAdvancesTheContentVersionWithinTheBufferSize)
{
    renderer::ResourceManager resources(m_device);
    const std::array<std::uint8_t, 16> initial = {};
    std::array<std::uint8_t, 16> updated = {};
    updated.fill(0x5A);
    const auto vertex = resources.Buffers().CreateVertex(initial.data(), initial.size(), 4);
    renderer::BufferResourceMetadata metadata;

    resources.Update(vertex, updated.data(), updated.size());

    ASSERT_TRUE(resources.Buffers().GetMetadata(vertex, metadata));
    EXPECT_EQ(metadata.contentVersion, 2u);
    std::array<std::uint8_t, 16> readBack = {};
    ASSERT_NE(resources.Get(vertex), nullptr);
    ASSERT_TRUE(resources.Get(vertex)->CopyData(0, readBack.size(), readBack.data()));
    EXPECT_EQ(readBack, updated);

    const std::array<std::uint8_t, 32> tooLarge = {};
    resources.Update(vertex, tooLarge.data(), tooLarge.size());

    ASSERT_TRUE(resources.Buffers().GetMetadata(vertex, metadata));
    EXPECT_EQ(metadata.contentVersion, 2u);
}

/// @brief 返却済み・別の Manager・空のハンドルはメタデータを引けず、出力を変えない。
TEST_F(BufferStoreTest, MetadataRejectsReleasedForeignAndNullHandles)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager stranger(m_device);
    const auto released = resources.Buffers().CreateVertex(nullptr, 16, 4);
    const auto foreign = stranger.Buffers().CreateVertex(nullptr, 16, 4);
    resources.Release(released);
    renderer::BufferResourceMetadata metadata;
    metadata.sizeBytes = 777;

    EXPECT_FALSE(resources.Buffers().GetMetadata(released, metadata));
    EXPECT_FALSE(resources.Buffers().GetMetadata(foreign, metadata));
    EXPECT_FALSE(resources.Buffers().GetMetadata(renderer::ResourceHandle<renderer::BufferTag>::Null(), metadata));
    EXPECT_EQ(metadata.sizeBytes, 777u);
}

/// @brief GetStates は生存バッファの容量と間隔を返し、返却済み・空のハンドルは live を偽にする。
TEST_F(BufferStoreTest, GetStatesReportsLiveBuffersAndEmptiesTheRest)
{
    renderer::ResourceManager resources(m_device);
    const auto live = resources.Buffers().CreateVertex(nullptr, 64, 16);
    const auto stale = resources.Buffers().CreateVertex(nullptr, 64, 16);
    resources.Release(stale);
    const std::array<renderer::ResourceHandle<renderer::BufferTag>, 3> handles = {
        live, stale, renderer::ResourceHandle<renderer::BufferTag>::Null() };
    std::array<renderer::BufferResourceState, 3> states;

    resources.Buffers().GetStates(handles, states);

    EXPECT_TRUE(states[0].live);
    EXPECT_EQ(states[0].sizeBytes, 64u);
    EXPECT_EQ(states[0].stride, 16u);
    EXPECT_FALSE(states[1].live);
    EXPECT_FALSE(states[2].live);
}

/// @brief 内容版は記録した更新のたびに進み、失効・空・別の Manager のハンドルは 0 になる。
TEST_F(BufferStoreTest, ContentVersionsCountRecordedUpdatesAndRejectUnusableHandles)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager stranger(m_device);
    const std::array<std::uint8_t, 16> bytes = {};
    const std::array<std::uint32_t, 3> indices = { 0, 1, 2 };
    const auto vertex = resources.Buffers().CreateVertex(bytes.data(), bytes.size(), 4);
    const auto index = resources.Buffers().CreateIndex(indices.data(), 3);
    const auto released = resources.Buffers().CreateVertex(bytes.data(), bytes.size(), 4);
    const auto foreign = stranger.Buffers().CreateVertex(bytes.data(), bytes.size(), 4);
    resources.Release(released);
    const std::array<renderer::ResourceHandle<renderer::BufferTag>, 5> handles = {
        vertex, released, renderer::ResourceHandle<renderer::BufferTag>::Null(), foreign, index };
    std::array<std::uint64_t, 5> versions = { 9, 9, 9, 9, 9 };

    resources.Buffers().GetContentVersions(handles, versions);
    EXPECT_EQ(versions, (std::array<std::uint64_t, 5>{ 1, 0, 0, 0, 1 }));

    resources.Update(vertex, bytes.data(), bytes.size());
    resources.Buffers().GetContentVersions(handles, versions);
    EXPECT_EQ(versions, (std::array<std::uint64_t, 5>{ 2, 0, 0, 0, 1 }));
}

/// @brief UpdateConstantBuffers は各エントリの区間を対応する定数バッファへ書き、範囲外のバッチは丸ごと無視する。
TEST_F(BufferStoreTest, UpdateConstantBuffersWritesEachEntryAndRejectsABadBatch)
{
    renderer::ResourceManager resources(m_device);
    const auto first = resources.Buffers().CreateConstant(16);
    const auto second = resources.Buffers().CreateConstant(16);
    renderer::ConstantBufferUpdateBatch batch;
    batch.bytes = { 1, 2, 3, 4, 5, 6, 7, 8 };
    batch.entries = { { first, 0, 4 }, { second, 4, 4 } };

    resources.Buffers().UpdateConstantBuffers(std::make_shared<const renderer::ConstantBufferUpdateBatch>(batch));

    const auto& firstBytes = m_device.m_constantBytes.at(resources.Get(first));
    const auto& secondBytes = m_device.m_constantBytes.at(resources.Get(second));
    EXPECT_EQ(firstBytes[0], 1);
    EXPECT_EQ(firstBytes[3], 4);
    EXPECT_EQ(secondBytes[0], 5);
    EXPECT_EQ(secondBytes[3], 8);

    renderer::ConstantBufferUpdateBatch bad = batch;
    bad.bytes = { 9, 9, 9, 9, 9, 9, 9, 9 };
    bad.entries = { { first, 0, 4 }, { second, 100, 4 } };
    resources.Buffers().UpdateConstantBuffers(std::make_shared<const renderer::ConstantBufferUpdateBatch>(bad));

    EXPECT_EQ(m_device.m_constantBytes.at(resources.Get(first))[0], 1);
}

/// @brief ReleaseMeshBuffers は頂点・インデックスの両方を返し、Mesh のハンドルを空にする。
TEST_F(BufferStoreTest, ReleaseMeshBuffersReturnsBothBuffersAndClearsTheMesh)
{
    renderer::ResourceManager resources(m_device);
    renderer::Mesh mesh;
    const std::array<std::uint32_t, 3> indices = { 0, 1, 2 };
    mesh.vertexBuffer = resources.Buffers().CreateVertex(nullptr, 48, 16);
    mesh.indexBuffer = resources.Buffers().CreateIndex(indices.data(), 3);
    ASSERT_EQ(m_device.m_buffersAlive, 2u);

    EXPECT_EQ(resources.Buffers().ReleaseMeshBuffers(mesh), 2u);

    EXPECT_FALSE(mesh.vertexBuffer.IsValid());
    EXPECT_FALSE(mesh.indexBuffer.IsValid());
    EXPECT_EQ(m_device.m_buffersAlive, 0u);
    EXPECT_EQ(resources.Buffers().ReleaseMeshBuffers(mesh), 0u);
}

/// @brief ShareMeshContent の後のバッファは、自分のコピーの代わりに Mesh の配列を読む。描画に使う頂点の形式はスキンの有無で選ぶ。
TEST_F(BufferStoreTest, ShareMeshContentLetsTheBuffersReadTheArraysOfTheMesh)
{
    renderer::ResourceManager resources(m_device);
    std::vector<renderer::Vertex> vertices(3);
    std::vector<renderer::SkinnedVertex> skinnedVertices(3);
    vertices[1].position = { 1.0f, 2.0f, 3.0f };
    skinnedVertices[1].position = { 4.0f, 5.0f, 6.0f };
    for (const bool skinned : { false, true }) {
        SCOPED_TRACE(skinned);
        renderer::Mesh mesh;
        mesh.isSkinned = skinned;
        mesh.cpuVertices = vertices;
        mesh.cpuSkinnedVertices = skinnedVertices;
        mesh.cpuIndices = { 0, 2, 1 };
        mesh.vertexBuffer = skinned
            ? resources.Buffers().CreateVertex(skinnedVertices.data(), 3 * sizeof(renderer::SkinnedVertex), sizeof(renderer::SkinnedVertex))
            : resources.Buffers().CreateVertex(vertices.data(), 3 * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
        mesh.indexBuffer = resources.Buffers().CreateIndex(mesh.cpuIndices.data(), 3);

        resources.Buffers().ShareMeshContent(mesh);

        const renderer::IBuffer* const vertexBuffer = resources.Get(mesh.vertexBuffer);
        if (skinned) {
            testkit::ExpectBufferSharesTheArray(vertexBuffer, mesh.cpuSkinnedVertices);
        } else {
            testkit::ExpectBufferSharesTheArray(vertexBuffer, mesh.cpuVertices);
        }
        testkit::ExpectBufferSharesTheArray(resources.Get(mesh.indexBuffer), mesh.cpuIndices);
    }
}

/// @brief 配列の一部からしか作っていないバッファや、まだ作っていないバッファでは、共有しない。
TEST_F(BufferStoreTest, ShareMeshContentSkipsBuffersThatDoNotHoldTheWholeArray)
{
    renderer::ResourceManager resources(m_device);
    renderer::Mesh mesh;
    mesh.cpuVertices = std::vector<renderer::Vertex>(3);
    mesh.cpuIndices = { 0, 2, 1, 1, 2, 0 };
    mesh.indexBuffer = resources.Buffers().CreateIndex(mesh.cpuIndices.data(), 3);
    const auto* const vertices = mesh.cpuVertices.data();
    const auto* const indices = mesh.cpuIndices.data();

    resources.Buffers().ShareMeshContent(mesh);

    // 誰とも共有していない配列は、書き換えても同じ場所に残る。
    mesh.cpuVertices.Edit()[0].position.x = 1.0f;
    mesh.cpuIndices.Edit()[0] = 2;
    EXPECT_EQ(mesh.cpuVertices.data(), vertices);
    EXPECT_EQ(mesh.cpuIndices.data(), indices);
    std::uint32_t first = 9;
    ASSERT_TRUE(resources.Get(mesh.indexBuffer)->CopyData(0, sizeof(first), &first));
    EXPECT_EQ(first, 0u);
}

/// @brief 構造化・定数バッファの生成は生存数に反映され、バックエンドの失敗は無効ハンドルになる。
TEST_F(BufferStoreTest, CreateTracksLiveBuffersAndSurfacesBackendFailure)
{
    renderer::ResourceManager resources(m_device);

    const auto structured = resources.Buffers().CreateStructured(nullptr, 4, 16);
    const auto constant = resources.Buffers().CreateConstant(16);
    EXPECT_EQ(m_device.m_structuredAlive, 1u);
    EXPECT_EQ(m_device.m_constantsAlive, 1u);

    resources.Release(structured);
    resources.Release(constant);
    EXPECT_EQ(m_device.m_structuredAlive, 0u);
    EXPECT_EQ(m_device.m_constantsAlive, 0u);

    m_device.m_failConstantAfter = 0;
    EXPECT_FALSE(resources.Buffers().CreateConstant(16).IsValid());
}

/// @brief メッシュレットのキャッシュは Manager ごとに 1 つで、呼ぶたびに同じものを返す。
TEST_F(BufferStoreTest, MeshletCacheIsOnePerManager)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager other(m_device);

    EXPECT_EQ(&resources.Buffers().Meshlets(), &resources.Buffers().Meshlets());
    EXPECT_NE(&resources.Buffers().Meshlets(), &other.Buffers().Meshlets());
}

/// @brief メッシュレットのブロブを読むのはシェーダーだけなので、CPU 側のコピーを残さない。元の頂点とインデックスのコピーは残す。
TEST_F(BufferStoreTest, MeshletBlobsKeepNoCpuCopy)
{
    m_device.m_supportMeshShaders = true;
    renderer::ResourceManager resources(m_device);
    std::array<renderer::Vertex, 3> vertices;
    vertices[1].position = { 1, 0, 0 };
    vertices[2].position = { 0, 1, 0 };
    const std::array<std::uint32_t, 3> indices = { 0, 1, 2 };
    renderer::MeshletPrepareRequest request;
    request.vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(renderer::Vertex));
    request.indexBuffer = resources.Buffers().CreateIndex(indices.data(), 3);
    request.vertexCount = 3;
    request.vertexStride = sizeof(renderer::Vertex);
    request.indexCount = 3;
    renderer::MeshletGeometry geometry;

    ASSERT_TRUE(resources.Buffers().Meshlets().Prepare(resources, request, geometry));

    EXPECT_EQ(geometry.meshletCount, 1u);
    std::uint32_t value = 0;
    ASSERT_NE(resources.Get(geometry.blob), nullptr);
    EXPECT_FALSE(resources.Get(geometry.blob)->CopyData(0, sizeof(value), &value));
    EXPECT_TRUE(resources.Get(request.vertexBuffer)->CopyData(0, sizeof(value), &value));
    EXPECT_TRUE(resources.Get(request.indexBuffer)->CopyData(0, sizeof(value), &value));
}

/// @brief DefersResourceUpdates は描画スレッド外で真になる。
TEST_F(BufferStoreTest, DefersResourceUpdatesFollowsTheRenderThread)
{
    renderer::ResourceManager resources(m_device);

    EXPECT_EQ(resources.Buffers().DefersResourceUpdates(), !m_device.IsRenderThread());
}

/// @brief 加速構造は未対応のバックエンドでは作れず、無効ハンドルを返す。
TEST_F(BufferStoreTest, AccelerationStructureIsNullWhenTheBackendHasNoRayTracing)
{
    renderer::ResourceManager resources(m_device);
    const renderer::AccelerationStructureDesc desc{};

    const auto structure = resources.Buffers().CreateAccelerationStructure(desc);

    EXPECT_FALSE(structure.IsValid());
}

} // namespace fbzz::tests
