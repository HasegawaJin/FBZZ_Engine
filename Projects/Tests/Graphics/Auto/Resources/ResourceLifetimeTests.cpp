/// @file    ResourceLifetimeTests.cpp
/// @brief   ResourceLifetime のフレーム番号・世代の印・生存台帳・描画先の切り離し・描画スレッドでの返却を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主の登録と Reset の通知順は ResourceOwnerLifetimeTests.cpp が検証する。ここはそれ以外の寿命の契約を扱う。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <cstdint>
#include <memory>

namespace fbzz::tests {
namespace {
/// @brief 定数バッファを 1 つ持ち、フックの呼び出し回数を数える持ち主。
class CountingOwner final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager& resources) override
    {
        m_buffer = resources.CreateConstantBuffer(16);
        ++m_createCount;
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        resources.Release(m_buffer);
        m_buffer = {};
        ++m_releaseCount;
    }

    renderer::ResourceHandle<renderer::ConstantBufferTag> m_buffer; ///< 持ち主が作った定数バッファ。
    int m_createCount = 0; ///< CreateResources が呼ばれた回数。
    int m_releaseCount = 0; ///< ReleaseResources が呼ばれた回数。
};

class ResourceLifetimeTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief フレーム番号は AdvanceFrame でだけ進み、Reset では巻き戻らない。
TEST_F(ResourceLifetimeTest, FrameStampAdvancesOnlyThroughAdvanceFrameAndSurvivesReset)
{
    renderer::ResourceManager resources(m_device);
    EXPECT_EQ(resources.Lifetime().FrameStamp(), 0u);

    resources.Lifetime().AdvanceFrame();
    resources.Lifetime().AdvanceFrame();
    EXPECT_EQ(resources.Lifetime().FrameStamp(), 2u);

    resources.Lifetime().Reset();
    EXPECT_EQ(resources.Lifetime().FrameStamp(), 2u);
}

/// @brief 世代の印は Manager の ID と Reset の世代の組で、const な Lifetime() からも同じ値が読める。
TEST_F(ResourceLifetimeTest, CurrentEpochCombinesManagerIdAndResetGeneration)
{
    renderer::ResourceManager resources(m_device);
    const renderer::ResourceManager& view = resources;
    const renderer::ResourceEpoch before = view.Lifetime().CurrentEpoch();

    EXPECT_EQ(before.GetInstanceId(), resources.GetInstanceId());
    EXPECT_TRUE(before.IsCurrent(resources));

    resources.Lifetime().Reset();

    const renderer::ResourceEpoch after = view.Lifetime().CurrentEpoch();
    EXPECT_EQ(after.GetInstanceId(), before.GetInstanceId());
    EXPECT_EQ(after.GetGeneration(), before.GetGeneration() + 1);
}

/// @brief FindOwner は生存中の Manager だけを返す。破棄済みの ID と 0 は nullptr になる。
TEST_F(ResourceLifetimeTest, FindOwnerReturnsOnlyLiveManagers)
{
    uint64_t destroyedId = 0;
    {
        renderer::ResourceManager resources(m_device);
        destroyedId = resources.GetInstanceId();
        EXPECT_EQ(renderer::ResourceLifetime::FindOwner(destroyedId), &resources);
    }

    EXPECT_EQ(renderer::ResourceLifetime::FindOwner(destroyedId), nullptr);
    EXPECT_EQ(renderer::ResourceLifetime::FindOwner(0), nullptr);
}

/// @brief TryGetOwnedSystem は作らずに引き、AcquireOwnedSystem は 1 つだけ作って同じ実体を返す。
TEST_F(ResourceLifetimeTest, TryGetOwnedSystemNeverCreatesAndAcquireReusesOneInstance)
{
    renderer::ResourceManager resources(m_device);
    EXPECT_EQ(resources.Lifetime().TryGetOwnedSystem<CountingOwner>(), nullptr);

    CountingOwner& acquired = resources.Lifetime().AcquireOwnedSystem<CountingOwner>();
    CountingOwner& again = resources.Lifetime().AcquireOwnedSystem<CountingOwner>();

    EXPECT_EQ(&acquired, &again);
    EXPECT_EQ(acquired.m_createCount, 1);
    EXPECT_EQ(resources.Lifetime().TryGetOwnedSystem<CountingOwner>(), &acquired);
}

/// @brief PrepareRendererShutdown は持ち主へ解放を通知して描画先を切り離し、二度目の呼び出しは何もしない。
TEST_F(ResourceLifetimeTest, PrepareRendererShutdownReleasesOwnersOnceAndDetaches)
{
    CountingOwner owner; // Manager より先に宣言し、Manager の破棄時にまだ生存させる。
    renderer::ResourceManager resources(m_device);
    resources.Lifetime().RegisterResourceOwner(owner);
    ASSERT_FALSE(resources.Lifetime().IsRendererDetached());

    resources.Lifetime().PrepareRendererShutdown();
    resources.Lifetime().PrepareRendererShutdown();

    EXPECT_TRUE(resources.Lifetime().IsRendererDetached());
    EXPECT_EQ(owner.m_releaseCount, 1);
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}

/// @brief 切り離しで全資源が返り、その後の Release は何もしない。終了後の所有者のデストラクタが、切り離し済みの描画先へ触れないための契約。
TEST_F(ResourceLifetimeTest, ReleaseIsIgnoredAfterTheRendererIsDetached)
{
    renderer::ResourceManager resources(m_device);
    const auto buffer = resources.CreateConstantBuffer(16);
    ASSERT_EQ(m_device.m_constantsAlive, 1u);
    resources.Lifetime().PrepareRendererShutdown();
    ASSERT_EQ(m_device.m_constantsAlive, 0u);

    resources.Release(buffer);

    EXPECT_EQ(m_device.m_constantsAlive, 0u);
    EXPECT_FALSE(resources.IsLive(buffer));
}

/// @brief ReleaseOnRenderThread は自分のハンドルでだけ返却処理を呼び、別の Manager のハンドルでは呼ばない。
TEST_F(ResourceLifetimeTest, ReleaseOnRenderThreadRunsOnlyForOwnHandles)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager other(m_device);
    const auto own = resources.CreateConstantBuffer(16);
    const auto foreign = other.CreateConstantBuffer(16);
    int ownCalls = 0;
    int foreignCalls = 0;

    resources.Lifetime().ReleaseOnRenderThread(own, [&] { ++ownCalls; });
    resources.Lifetime().ReleaseOnRenderThread(foreign, [&] { ++foreignCalls; });

    EXPECT_EQ(ownCalls, 1);
    EXPECT_EQ(foreignCalls, 0);
}

/// @brief Manager を破棄すると、登録済みの持ち主へ ReleaseResources が 1 回だけ通知され、資源が返る。
TEST_F(ResourceLifetimeTest, DestroyingTheManagerReleasesRegisteredOwnersOnce)
{
    CountingOwner owner;
    {
        renderer::ResourceManager resources(m_device);
        resources.Lifetime().RegisterResourceOwner(owner);
        ASSERT_EQ(owner.m_createCount, 1);
    }

    EXPECT_EQ(owner.m_releaseCount, 1);
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}
} // namespace fbzz::tests
