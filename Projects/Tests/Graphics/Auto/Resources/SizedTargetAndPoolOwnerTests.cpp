/// @file    SizedTargetAndPoolOwnerTests.cpp
/// @brief   SizedRenderTarget・DynamicBufferPool の使い手が持ち主として Reset 後に作り直され、古いハンドルの返却が別の実体を巻き添えにしないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Renderer/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/Textures/SizedRenderTarget.hpp>

namespace fbzz::tests {
namespace {
/// @brief SizedRenderTarget とプールを持ち、ReleaseResources から返す持ち主。
class TargetAndPoolOwner final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager&) override {}

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        m_target.Release(resources);
        m_pool.ReleaseAll(resources);
    }

    renderer::SizedRenderTarget m_target; ///< 寸法で作り直す描画ターゲット。
    renderer::DynamicStructuredBufferPool m_pool{ 4 }; ///< 貸し出し元のプール。
};

class SizedTargetAndPoolOwnerTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 持ち主が Release した描画ターゲットは、Reset 後の Ensure で作り直され、古いハンドルの返却は新しい実体を壊さない。
TEST_F(SizedTargetAndPoolOwnerTest, TargetIsRebuiltAfterResetAndStaleReleaseKeepsTheNewOne)
{
    renderer::ResourceManager resources(m_device);
    TargetAndPoolOwner owner;
    resources.Lifetime().RegisterResourceOwner(owner);
    ASSERT_TRUE(owner.m_target.Ensure(resources, 8, 8, 1));
    const auto oldHandle = owner.m_target.Handle();
    ASSERT_NE(resources.Get(oldHandle), nullptr);
    ASSERT_EQ(m_device.m_targetsAlive, 1u);

    resources.Lifetime().Reset();

    EXPECT_FALSE(owner.m_target.IsValid());
    EXPECT_EQ(resources.Get(oldHandle), nullptr);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_TRUE(owner.m_target.Ensure(resources, 8, 8, 1));
    const auto newHandle = owner.m_target.Handle();
    ASSERT_NE(resources.Get(newHandle), nullptr);

    resources.Release(oldHandle);

    EXPECT_NE(resources.Get(newHandle), nullptr);
    EXPECT_EQ(m_device.m_targetsAlive, 1u);
    EXPECT_FALSE(owner.m_target.Ensure(resources, 8, 8, 1));
    resources.Lifetime().UnregisterResourceOwner(owner);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
}

/// @brief 寸法が変わると前の描画ターゲットを返してから作り直し、数は増えない。
TEST_F(SizedTargetAndPoolOwnerTest, TargetIsReleasedBeforeResizing)
{
    renderer::ResourceManager resources(m_device);
    renderer::SizedRenderTarget target;
    ASSERT_TRUE(target.Ensure(resources, 8, 8, 1));
    ASSERT_TRUE(target.Ensure(resources, 16, 16, 1));

    EXPECT_EQ(m_device.m_targetsAlive, 1u);
    EXPECT_EQ(target.Width(), 16u);
    target.Release(resources);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_FALSE(target.IsValid());
}

/// @brief 別の Manager で作った描画ターゲットは、新しい Manager では作り直す。
TEST_F(SizedTargetAndPoolOwnerTest, TargetFromAnotherManagerIsRebuilt)
{
    renderer::ResourceManager first(m_device);
    renderer::ResourceManager second(m_device);
    renderer::SizedRenderTarget target;
    ASSERT_TRUE(target.Ensure(first, 8, 8, 1));

    EXPECT_TRUE(target.Ensure(second, 8, 8, 1));

    EXPECT_NE(second.Get(target.Handle()), nullptr);
    target.Release(second);
    first.Lifetime().Reset();
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
}

/// @brief 持ち主が返したプールの古いハンドルを返却しても、Reset 後に貸し出した新しいバッファは壊れない。
TEST_F(SizedTargetAndPoolOwnerTest, StalePoolHandleReleaseKeepsTheNewBuffer)
{
    renderer::ResourceManager resources(m_device);
    TargetAndPoolOwner owner;
    resources.Lifetime().RegisterResourceOwner(owner);
    const auto oldHandle = owner.m_pool.Acquire(resources, 4, 16);
    ASSERT_TRUE(oldHandle.IsValid());

    resources.Lifetime().Reset();
    const auto newHandle = owner.m_pool.Acquire(resources, 4, 16);
    ASSERT_NE(resources.Get(newHandle), nullptr);
    resources.Release(oldHandle);

    EXPECT_NE(resources.Get(newHandle), nullptr);
    EXPECT_EQ(m_device.m_structuredAlive, 1u);
    resources.Lifetime().UnregisterResourceOwner(owner);
}

/// @brief RenderResources は持ち主として登録され、登録を外すとビューと共有資源の描画ターゲット・プールを返す。
TEST_F(SizedTargetAndPoolOwnerTest, RenderResourcesReleasesViewAndSharedTargetsAsOwner)
{
    renderer::ResourceManager resources(m_device);
    renderer::RenderResources& rendering = resources.Rendering();
    renderer::RenderSharedResources& shared = rendering.Shared();
    ASSERT_TRUE(shared.shadowMapRT.Ensure(resources, 8, 8, 1));
    ASSERT_NE(shared.particleVertexPool.Acquire(resources, 4, 16), renderer::ResourceHandle<renderer::BufferTag>{});
    renderer::RenderViewResources& view = rendering.View(1);
    ASSERT_TRUE(view.occluderDepth.Ensure(resources, 8, 8, 1));
    ASSERT_EQ(m_device.m_targetsAlive, 2u);
    ASSERT_EQ(m_device.m_buffersAlive, 1u);

    resources.Lifetime().UnregisterResourceOwner(rendering);

    EXPECT_FALSE(shared.shadowMapRT.IsValid());
    EXPECT_EQ(rendering.FindView(1), nullptr);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(m_device.m_buffersAlive, 0u);
}

/// @brief Reset 後の Rendering は新しい世代の空の状態で、旧世代の描画ターゲットが残らない。
TEST_F(SizedTargetAndPoolOwnerTest, RenderResourcesStartsEmptyAfterReset)
{
    renderer::ResourceManager resources(m_device);
    ASSERT_TRUE(resources.Rendering().Shared().shadowMapRT.Ensure(resources, 8, 8, 1));
    ASSERT_TRUE(resources.Rendering().View(3).occluderDepth.Ensure(resources, 8, 8, 1));

    resources.Lifetime().Reset();

    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_FALSE(resources.Rendering().Shared().shadowMapRT.IsValid());
    EXPECT_EQ(resources.Rendering().FindView(3), nullptr);
}
} // namespace fbzz::tests
