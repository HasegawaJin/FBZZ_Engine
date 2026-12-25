/// @file    SizedTargetAndPoolOwnerTests.cpp
/// @brief   SizedRenderTarget・DynamicBufferPool の使い手が持ち主として Reset 後に作り直され、古いハンドルの返却が別の実体を巻き添えにしないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/TransientDrawBuffers.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include "../../Fixtures/EmptyOwnerFixture.hpp"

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

/// @brief 使われたレーンが切り替わっても、実行前からあったバッファだけが同じハンドルで残る。
TEST_F(SizedTargetAndPoolOwnerTest, TransientDrawBuffersRestoreEachLaneAndCapacity)
{
    renderer::ResourceManager resources(m_device);
    auto& particles = resources.Lifetime().AcquireOwnedSystem<renderer::ParticleResources>();
    auto& pool = particles.particleCpuInstancePool;
    const auto edit = pool.Acquire(resources, 4, 16);
    ASSERT_NE(resources.Get(edit), nullptr);
    for (int cycle = 0; cycle < 2; ++cycle) {
        renderer::BeginTransientDrawBuffers(resources);
        const auto extra = pool.Acquire(resources, 4, 16);
        const auto large = pool.Acquire(resources, 5000, 16);
        resources.Lifetime().AdvanceFrame();
        const auto next = pool.Acquire(resources, 4, 16);
        ASSERT_EQ(pool.GetBufferCount(), 4u);

        renderer::EndTransientDrawBuffers(resources);
        EXPECT_EQ(pool.GetBufferCount(), 1u);
        EXPECT_EQ(resources.Get(extra), nullptr);
        EXPECT_EQ(resources.Get(large), nullptr);
        EXPECT_EQ(resources.Get(next), nullptr);
        resources.Lifetime().AdvanceFrame();
        resources.Lifetime().AdvanceFrame();
        EXPECT_EQ(pool.Acquire(resources, 4, 16), edit);
    }
}

/// @brief バッファー 1 つが占めるメモリーの単位より細かい大きさの違いでは、別の列へ分かれない。超えた要求だけが別の列になる。
TEST_F(SizedTargetAndPoolOwnerTest, RequestsBelowTheAllocationGranularityShareTheirBuffers)
{
    renderer::ResourceManager resources(m_device);
    constexpr uint32_t STRIDE = 16;
    constexpr size_t FRAMES_IN_FLIGHT = renderer::DynamicStructuredBufferPool::kFramesInFlight;
    renderer::DynamicStructuredBufferPool pool{1};

    // 画面に映る数が毎フレーム変わっても、GPU が読み終わるまでに要る数だけ作れば足りる。
    for (uint32_t frame = 0; frame < 24; ++frame) {
        const uint32_t count = 1u << (frame % 8);
        const auto buffer = pool.Acquire(resources, count, STRIDE);
        ASSERT_NE(resources.Get(buffer), nullptr);
        EXPECT_GE(resources.Get(buffer)->GetElementCount(), count);
        resources.Lifetime().AdvanceFrame();
    }
    EXPECT_EQ(pool.GetBufferCount(), FRAMES_IN_FLIGHT);

    constexpr uint32_t LARGE_COUNT = 5000;
    const auto large = pool.Acquire(resources, LARGE_COUNT, STRIDE);
    ASSERT_NE(resources.Get(large), nullptr);
    EXPECT_GE(resources.Get(large)->GetElementCount(), LARGE_COUNT);
    EXPECT_EQ(pool.GetBufferCount(), FRAMES_IN_FLIGHT + 1);
    pool.ReleaseAll(resources);
}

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

/// @brief RenderResources はビューの描画ターゲットだけを返し、共有の描画ターゲット・プールは機能ごとの持ち主が返す。
TEST_F(SizedTargetAndPoolOwnerTest, RenderResourcesReleasesViewTargetsAndFeatureOwnersReleaseSharedOnes)
{
    renderer::ResourceManager resources(m_device);
    renderer::RenderResources& rendering = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& shadow = fbzz::renderer_test::AcquireEmptyOwner<renderer::ShadowResources>(resources);
    auto& particles = fbzz::renderer_test::AcquireEmptyOwner<renderer::ParticleResources>(resources);
    const size_t targetsBase = m_device.m_targetsAlive;
    const size_t buffersBase = m_device.m_buffersAlive;
    ASSERT_TRUE(shadow.shadowMapRT.Ensure(resources, 8, 8, 1));
    ASSERT_NE(particles.particleVertexPool.Acquire(resources, 4, 16), renderer::ResourceHandle<renderer::BufferTag>{});
    renderer::RenderViewResources& view = rendering.View(1);
    ASSERT_TRUE(view.occluderDepth.Ensure(resources, 8, 8, 1));
    ASSERT_EQ(m_device.m_targetsAlive, targetsBase + 2u);
    ASSERT_EQ(m_device.m_buffersAlive, buffersBase + 1u);

    resources.Lifetime().UnregisterResourceOwner(rendering);

    // ビューの分だけが消え、機能ごとの持ち主の資源は残る。
    EXPECT_EQ(rendering.FindView(1), nullptr);
    EXPECT_TRUE(shadow.shadowMapRT.IsValid());
    EXPECT_EQ(m_device.m_targetsAlive, targetsBase + 1u);
    EXPECT_EQ(m_device.m_buffersAlive, buffersBase + 1u);

    shadow.ReleaseResources(resources);
    particles.ReleaseResources(resources);

    EXPECT_FALSE(shadow.shadowMapRT.IsValid());
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(m_device.m_buffersAlive, 0u);
}

/// @brief Reset 後の Rendering は新しい世代の空の状態で、機能ごとの持ち主は作り直した資源だけを持つ。
TEST_F(SizedTargetAndPoolOwnerTest, RenderResourcesStartsEmptyAfterReset)
{
    renderer::ResourceManager resources(m_device);
    auto& shadow = fbzz::renderer_test::AcquireEmptyOwner<renderer::ShadowResources>(resources);
    ASSERT_TRUE(shadow.shadowMapRT.Ensure(resources, 8, 8, 1));
    ASSERT_TRUE(resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(3).occluderDepth.Ensure(resources, 8, 8, 1));

    resources.Lifetime().Reset();

    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_FALSE(shadow.shadowMapRT.IsValid());
    EXPECT_EQ(resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>().FindView(3), nullptr);
}
} // namespace fbzz::tests
