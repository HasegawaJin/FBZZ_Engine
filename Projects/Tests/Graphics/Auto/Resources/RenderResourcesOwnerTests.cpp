/// @file    RenderResourcesOwnerTests.cpp
/// @brief   ビューごとの描画状態 (RenderResources) が Manager の持ち主として、ビュー・出力先・Reset・終了で資源を返すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note ResourceManager は RenderResources の型を知らない。持ち主の契約 (IGpuResourceOwner) だけで寿命が揃うことを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::tests {
namespace {
class RenderResourcesOwnerTest : public testkit::Fixture {
protected:
    /// @brief ビューの遮蔽深度を 1 枚作り、生存するレンダーターゲットを 1 つ増やす。
    /// @param[in] resources 資源の作成先。
    /// @param[in,out] view 描画ターゲットを持たせるビュー。
    static void GiveViewOneTarget(renderer::ResourceManager& resources, renderer::RenderViewResources& view)
    {
        ASSERT_TRUE(view.occluderDepth.Ensure(resources, 8, 8, 1));
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief Manager ごとに持ち主は 1 つで、Reset をまたいでも同じ実体を返す。
TEST_F(RenderResourcesOwnerTest, OwnerIsUniquePerManagerAndSurvivesReset)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager otherResources(m_device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();

    EXPECT_EQ(&owner, &resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>());
    EXPECT_NE(&owner, &otherResources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>());
    EXPECT_EQ(resources.Lifetime().TryGetOwnedSystem<renderer::RenderResources>(), &owner);

    resources.Lifetime().Reset();

    EXPECT_EQ(&owner, &resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>());
}

/// @brief ビューの解放はそのビューの資源だけを返し、ほかのビューは残る。
TEST_F(RenderResourcesOwnerTest, ReleaseViewReturnsOnlyThatViewsResources)
{
    renderer::ResourceManager resources(m_device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    GiveViewOneTarget(resources, owner.View(1));
    GiveViewOneTarget(resources, owner.View(2));
    ASSERT_EQ(m_device.m_targetsAlive, 2u);

    owner.ReleaseView(1);

    EXPECT_EQ(owner.FindView(1), nullptr);
    EXPECT_NE(owner.FindView(2), nullptr);
    EXPECT_EQ(m_device.m_targetsAlive, 1u);

    // 未登録のキーの解放は何も起こさない。
    owner.ReleaseView(99);
    EXPECT_EQ(m_device.m_targetsAlive, 1u);
}

/// @brief 出力先のレンダーターゲットを返すと、それを出力先とするビューだけが解放される。
TEST_F(RenderResourcesOwnerTest, ReleasingAnOutputTargetReleasesOnlyViewsBoundToIt)
{
    renderer::ResourceManager resources(m_device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    const auto outputA = resources.RenderTargets().Create(8, 8);
    const auto outputB = resources.RenderTargets().Create(8, 8);
    owner.View(1).output = outputA;
    owner.View(2).output = outputA;
    owner.View(3).output = outputB;
    owner.View(4);
    GiveViewOneTarget(resources, owner.View(1));
    GiveViewOneTarget(resources, owner.View(2));
    GiveViewOneTarget(resources, owner.View(3));
    ASSERT_EQ(m_device.m_targetsAlive, 5u);

    resources.Release(outputA);

    EXPECT_EQ(owner.FindView(1), nullptr);
    EXPECT_EQ(owner.FindView(2), nullptr);
    EXPECT_NE(owner.FindView(3), nullptr);
    // 出力先を持たないビューは、どのレンダーターゲットの返却にも巻き込まれない。
    EXPECT_NE(owner.FindView(4), nullptr);
    // 残るのは outputB とビュー 3 の遮蔽深度。
    EXPECT_EQ(m_device.m_targetsAlive, 2u);
}

/// @brief Reset は全ビューの資源を返して表を空にし、その後も同じ持ち主でビューを作れる。
TEST_F(RenderResourcesOwnerTest, ResetReleasesEveryViewAndTheOwnerKeepsWorking)
{
    renderer::ResourceManager resources(m_device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    GiveViewOneTarget(resources, owner.View(1));
    GiveViewOneTarget(resources, owner.View(2));
    owner.View(2).taa.valid = true;
    ASSERT_EQ(m_device.m_targetsAlive, 2u);

    resources.Lifetime().Reset();

    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(owner.FindView(1), nullptr);
    EXPECT_EQ(owner.FindView(2), nullptr);
    EXPECT_FALSE(owner.View(2).taa.valid);

    GiveViewOneTarget(resources, owner.View(2));
    EXPECT_EQ(m_device.m_targetsAlive, 1u);
    // Reset の後に作ったビューも、出力先の返却で解放される。
    const auto output = resources.RenderTargets().Create(8, 8);
    owner.View(2).output = output;
    resources.Release(output);
    EXPECT_EQ(owner.FindView(2), nullptr);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
}

/// @brief Manager の破棄 (終了) で、残っている全ビューの資源が返る。
TEST_F(RenderResourcesOwnerTest, ManagerDestructionReleasesEveryView)
{
    {
        renderer::ResourceManager resources(m_device);
        auto& owner = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
        GiveViewOneTarget(resources, owner.View(1));
        GiveViewOneTarget(resources, owner.View(7));
        ASSERT_EQ(m_device.m_targetsAlive, 2u);
    }

    EXPECT_EQ(m_device.m_targetsAlive, 0u);
}

/// @brief 描画先の切り離し (PrepareRendererShutdown) でも全ビューの資源が返り、その後の破棄で二重に返さない。
TEST_F(RenderResourcesOwnerTest, RendererShutdownReleasesEveryViewOnce)
{
    renderer::ResourceManager resources(m_device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    GiveViewOneTarget(resources, owner.View(1));
    ASSERT_EQ(m_device.m_targetsAlive, 1u);

    resources.Lifetime().PrepareRendererShutdown();

    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(owner.FindView(1), nullptr);
}
} // namespace fbzz::tests
