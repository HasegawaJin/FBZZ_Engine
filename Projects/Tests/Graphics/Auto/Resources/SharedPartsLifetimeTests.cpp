/// @file    SharedPartsLifetimeTests.cpp
/// @brief   Graphics の共通部品 (結び付き・動的バッファのプール・手続き生成メッシュ・インスタンス束ね) が、リセット後に作り直されることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Pipeline/Geometry/InstanceBatch.hpp>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Geometry/PrimitiveMesh.hpp>
#include <Graphics/Renderer/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/ResourceOwnerBinding.hpp>

#include <memory>

namespace fbzz::tests {
namespace {
/// @brief ResourceOwnerBinding で登録する持ち主。呼び出し回数を数え、定数バッファを 1 つ持つ。
class BoundOwner final : public renderer::IGpuResourceOwner {
public:
    ~BoundOwner() override { m_binding.Unbind(); }

    void CreateResources(renderer::ResourceManager& resources) override
    {
        m_buffer = resources.Buffers().CreateConstant(16);
        ++m_createCount;
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        resources.Release(m_buffer);
        m_buffer = {};
        ++m_releaseCount;
    }

    renderer::ResourceOwnerBinding m_binding; ///< 登録先の Manager との結び付き。
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_buffer; ///< 持ち主が作った定数バッファ。
    int m_createCount = 0; ///< CreateResources が呼ばれた回数。
    int m_releaseCount = 0; ///< ReleaseResources が呼ばれた回数。
};

/// @brief 動的バッファのプールを持ち、ReleaseResources からプールを返す持ち主。
class PoolOwner final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager&) override {}

    void ReleaseResources(renderer::ResourceManager& resources) override { m_pool.ReleaseAll(resources); }

    renderer::DynamicStructuredBufferPool m_pool{ 4 }; ///< 貸し出し元のプール。
};

class SharedPartsLifetimeTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 結び付きで登録した持ち主は、Reset で解放 → 作成の通知を受け、旧ハンドルは無効になる。
TEST_F(SharedPartsLifetimeTest, BoundOwnerIsRecreatedOnReset)
{
    renderer::ResourceManager resources(m_device);
    BoundOwner owner;
    owner.m_binding.Bind(resources, owner);
    owner.m_binding.Bind(resources, owner);
    const auto oldHandle = owner.m_buffer;
    ASSERT_EQ(owner.m_createCount, 1);

    resources.Lifetime().Reset();

    EXPECT_EQ(owner.m_createCount, 2);
    EXPECT_EQ(owner.m_releaseCount, 1);
    EXPECT_EQ(resources.Get(oldHandle), nullptr);
    EXPECT_NE(resources.Get(owner.m_buffer), nullptr);
    EXPECT_EQ(m_device.m_constantsAlive, 1u);
}

/// @brief 別の Manager へ Bind し直すと旧い Manager から外れ、旧い Manager の Reset では通知されない。
TEST_F(SharedPartsLifetimeTest, RebindingToAnotherManagerLeavesTheOldOne)
{
    renderer::ResourceManager first(m_device);
    renderer::ResourceManager second(m_device);
    BoundOwner owner;
    owner.m_binding.Bind(first, owner);
    owner.m_binding.Bind(second, owner);
    ASSERT_EQ(owner.m_releaseCount, 1);
    ASSERT_EQ(owner.m_createCount, 2);

    first.Lifetime().Reset();

    EXPECT_EQ(owner.m_releaseCount, 1);
    EXPECT_TRUE(owner.m_binding.IsBoundTo(second.GetInstanceId()));
    EXPECT_FALSE(owner.m_binding.IsBoundTo(first.GetInstanceId()));
}

/// @brief Manager が先に破棄されても、結び付きの解除は安全に何もしない。
TEST_F(SharedPartsLifetimeTest, UnbindAfterManagerDestroyedIsSafe)
{
    BoundOwner owner;
    {
        renderer::ResourceManager resources(m_device);
        owner.m_binding.Bind(resources, owner);
    }
    owner.m_binding.Unbind();

    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}

/// @brief 持ち主の ReleaseResources からプールを返すと、Reset 後の Acquire は新しいバッファを貸し、数は増えない。
TEST_F(SharedPartsLifetimeTest, PoolReleasedByOwnerIsRebuiltAfterReset)
{
    renderer::ResourceManager resources(m_device);
    PoolOwner owner;
    resources.Lifetime().RegisterResourceOwner(owner);
    const auto oldHandle = owner.m_pool.Acquire(resources, 4, 16);
    ASSERT_TRUE(oldHandle.IsValid());
    ASSERT_EQ(m_device.m_structuredAlive, 1u);

    resources.Lifetime().Reset();

    EXPECT_EQ(resources.Get(oldHandle), nullptr);
    EXPECT_EQ(m_device.m_structuredAlive, 0u);
    const auto newHandle = owner.m_pool.Acquire(resources, 4, 16);
    EXPECT_TRUE(newHandle.IsValid());
    EXPECT_NE(resources.Get(newHandle), nullptr);
    EXPECT_EQ(m_device.m_structuredAlive, 1u);
    resources.Lifetime().UnregisterResourceOwner(owner);
    EXPECT_EQ(m_device.m_structuredAlive, 0u);
}

/// @brief 手続き生成メッシュは Reset をまたいで同じ Mesh を返し、GPU バッファだけが作り直される。
TEST_F(SharedPartsLifetimeTest, PrimitiveMeshKeepsAddressAndRebuildsBuffersAfterReset)
{
    renderer::ResourceManager resources(m_device);
    renderer::Mesh* const mesh = renderer::PrimitiveMesh::Cube(resources);
    ASSERT_NE(mesh, nullptr);
    const auto oldVertexBuffer = mesh->vertexBuffer;
    const auto oldIndexBuffer = mesh->indexBuffer;
    ASSERT_NE(resources.Get(oldVertexBuffer), nullptr);
    const size_t aliveBefore = m_device.m_buffersAlive;

    resources.Lifetime().Reset();

    EXPECT_EQ(renderer::PrimitiveMesh::Cube(resources), mesh);
    EXPECT_EQ(resources.Get(oldVertexBuffer), nullptr);
    EXPECT_EQ(resources.Get(oldIndexBuffer), nullptr);
    EXPECT_NE(resources.Get(mesh->vertexBuffer), nullptr);
    EXPECT_NE(resources.Get(mesh->indexBuffer), nullptr);
    EXPECT_EQ(m_device.m_buffersAlive, aliveBefore);
}

/// @brief ReleaseInstanceBatchCaches は持ち主が無くても安全で、持ち主を新しく作らない。
TEST_F(SharedPartsLifetimeTest, ReleaseInstanceBatchCachesWithoutOwnerIsSafe)
{
    renderer::ResourceManager resources(m_device);

    renderer::ReleaseInstanceBatchCaches(resources);
    resources.Lifetime().Reset();

    EXPECT_EQ(m_device.m_structuredAlive, 0u);
}
} // namespace fbzz::tests
