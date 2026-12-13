/// @file    FeatureOwnerResourcesTests.cpp
/// @brief   機能ごとの GPU 資源の持ち主 (ShadowResources・SkinningComputeResources・ParticleResources・CommonRenderResources) の作成・解放・Reset を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/MaterialPipelineCache.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::tests {
namespace {
class FeatureOwnerResourcesTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 同じ設定で 2 つの管理器を交互に使っても、それぞれの PSO を再利用し、解放先も混ざらない。
TEST_F(FeatureOwnerResourcesTest, MaterialPipelinesBelongToTheirOwnManager)
{
    renderer::ResourceManager first(m_device);
    renderer::ResourceManager second(m_device);
    constexpr auto blend = renderer::BlendMode::OPAQUE_BLEND;
    const auto firstPipeline = renderer::GetOrCreateMaterialPSO(first, blend, false);
    const auto secondPipeline = renderer::GetOrCreateMaterialPSO(second, blend, false);
    EXPECT_EQ(firstPipeline, renderer::GetOrCreateMaterialPSO(first, blend, false));
    EXPECT_EQ(m_device.m_pipelinesAlive, 2u);

    first.Lifetime().ReleaseAllResourceOwners();
    EXPECT_FALSE(first.IsLive(firstPipeline));
    EXPECT_TRUE(second.IsLive(secondPipeline));
    EXPECT_EQ(m_device.m_pipelinesAlive, 1u);
}

/// @brief 一時利用の前からある設定は残し、期間中に追加した設定だけを返す。終了通知の重複にも耐える。
TEST_F(FeatureOwnerResourcesTest, TransientMaterialPipelinesReleaseOnlyNewDescriptors)
{
    renderer::ResourceManager resources(m_device);
    constexpr auto blend = renderer::BlendMode::OPAQUE_BLEND;
    const auto original = renderer::GetOrCreateMaterialPSO(resources, blend, false);
    renderer::BeginTransientMaterialPipelines(resources);
    EXPECT_EQ(original, renderer::GetOrCreateMaterialPSO(resources, blend, false));
    const auto temporary = renderer::GetOrCreateMaterialPSO(resources, blend, true);
    EXPECT_EQ(temporary, renderer::GetOrCreateMaterialPSO(resources, blend, true));
    ASSERT_EQ(m_device.m_pipelinesAlive, 2u);

    renderer::EndTransientMaterialPipelines(resources);
    EXPECT_FALSE(resources.IsLive(temporary));
    EXPECT_TRUE(resources.IsLive(original));
    EXPECT_EQ(m_device.m_pipelinesAlive, 1u);

    const auto recreated = renderer::GetOrCreateMaterialPSO(resources, blend, true);
    renderer::EndTransientMaterialPipelines(resources);
    EXPECT_NE(recreated, temporary);
    EXPECT_TRUE(resources.IsLive(recreated));
    EXPECT_EQ(m_device.m_pipelinesAlive, 2u);
}

/// @brief 一時利用中のデバイス再作成後も、作り直した一時 PSO を終了時に返す。
TEST_F(FeatureOwnerResourcesTest, TransientMaterialPipelinesSurviveDeviceReset)
{
    renderer::ResourceManager resources(m_device);
    renderer::BeginTransientMaterialPipelines(resources);
    constexpr auto blend = renderer::BlendMode::ALPHA_BLEND;
    const auto oldPipeline = renderer::GetOrCreateMaterialPSO(resources, blend, false);
    resources.Lifetime().Reset();
    EXPECT_FALSE(resources.IsLive(oldPipeline));
    const auto newPipeline = renderer::GetOrCreateMaterialPSO(resources, blend, false);
    ASSERT_TRUE(resources.IsLive(newPipeline));
    renderer::EndTransientMaterialPipelines(resources);
    EXPECT_EQ(m_device.m_pipelinesAlive, 0u);
}

/// @brief ShadowResources は Acquire で定数バッファを作り、ReleaseResources で描画ターゲットも含めて全部返す。何度返しても安全。
TEST_F(FeatureOwnerResourcesTest, ShadowResourcesCreatesOnAcquireAndReleasesEverything)
{
    renderer::ResourceManager resources(m_device);
    auto& shadow = resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>();
    EXPECT_TRUE(shadow.shadowCB.IsValid());
    EXPECT_TRUE(shadow.punctualShadowCB.IsValid());
    EXPECT_TRUE(shadow.cookieBlitCB.IsValid());
    EXPECT_EQ(m_device.m_constantsAlive, 3u);
    ASSERT_TRUE(shadow.shadowMapRT.Ensure(resources, 8, 8, 1));
    ASSERT_EQ(m_device.m_targetsAlive, 1u);

    shadow.ReleaseResources(resources);
    shadow.ReleaseResources(resources);

    EXPECT_FALSE(shadow.shadowCB.IsValid());
    EXPECT_FALSE(shadow.shadowMapRT.IsValid());
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
}

/// @brief Reset では持ち主の実体が残り、定数バッファは新しい世代で作り直され、古いハンドルは失効する。
TEST_F(FeatureOwnerResourcesTest, ShadowResourcesIsRecreatedByResetWithNewHandles)
{
    renderer::ResourceManager resources(m_device);
    auto& shadow = resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>();
    const auto staleCB = shadow.shadowCB;
    ASSERT_TRUE(shadow.shadowMapRT.Ensure(resources, 8, 8, 1));

    resources.Lifetime().Reset();

    EXPECT_EQ(&shadow, &resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>());
    EXPECT_EQ(resources.Get(staleCB), nullptr);
    EXPECT_NE(resources.Get(shadow.shadowCB), nullptr);
    EXPECT_FALSE(shadow.shadowMapRT.IsValid());
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(m_device.m_constantsAlive, 3u);
}

/// @brief SkinningComputeResources は 2 つの定数バッファを持ち、Release で返して Reset で作り直す。
TEST_F(FeatureOwnerResourcesTest, SkinningComputeResourcesReleasesAndRecreatesConstants)
{
    renderer::ResourceManager resources(m_device);
    auto& skinning = resources.Lifetime().AcquireOwnedSystem<renderer::SkinningComputeResources>();
    EXPECT_TRUE(skinning.skinningCB.IsValid());
    EXPECT_TRUE(skinning.bindPoseSkinningCB.IsValid());
    EXPECT_EQ(m_device.m_constantsAlive, 2u);

    skinning.ReleaseResources(resources);
    EXPECT_FALSE(skinning.skinningCB.IsValid());
    EXPECT_FALSE(skinning.bindPoseSkinningCB.IsValid());
    EXPECT_EQ(m_device.m_constantsAlive, 0u);

    resources.Lifetime().Reset();
    EXPECT_NE(resources.Get(skinning.skinningCB), nullptr);
    EXPECT_NE(resources.Get(skinning.bindPoseSkinningCB), nullptr);
    EXPECT_EQ(m_device.m_constantsAlive, 2u);
}

/// @brief ParticleResources はプールとパイプラインも返し、Reset 後は同じプールから新しい世代で貸し出せる。
TEST_F(FeatureOwnerResourcesTest, ParticleResourcesReturnsPoolsAndPipelinesAndSurvivesReset)
{
    renderer::ResourceManager resources(m_device);
    auto& particles = resources.Lifetime().AcquireOwnedSystem<renderer::ParticleResources>();
    const size_t pipelinesCreated = m_device.m_pipelinesAlive;
    EXPECT_GT(pipelinesCreated, 0u);
    const auto oldVertices = particles.particleVertexPool.Acquire(resources, 4, 16);
    ASSERT_NE(resources.Get(oldVertices), nullptr);

    particles.ReleaseResources(resources);
    EXPECT_EQ(m_device.m_pipelinesAlive, 0u);
    EXPECT_EQ(m_device.m_buffersAlive, 0u);
    EXPECT_FALSE(particles.particlePSO.IsValid());

    resources.Lifetime().Reset();
    EXPECT_EQ(m_device.m_pipelinesAlive, pipelinesCreated);
    const auto newVertices = particles.particleVertexPool.Acquire(resources, 4, 16);
    EXPECT_NE(resources.Get(newVertices), nullptr);
    EXPECT_EQ(resources.Get(oldVertices), nullptr);
}

/// @brief CommonRenderResources::PrepareFrame は作成直後と Reset 直後にだけ true を返す。
TEST_F(FeatureOwnerResourcesTest, CommonRenderResourcesReportsRecreationOncePerCreate)
{
    renderer::ResourceManager resources(m_device);
    auto& common = resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>();

    EXPECT_TRUE(common.PrepareFrame(resources));
    EXPECT_FALSE(common.PrepareFrame(resources));

    resources.Lifetime().Reset();

    EXPECT_TRUE(common.PrepareFrame(resources));
    EXPECT_FALSE(common.PrepareFrame(resources));
    EXPECT_TRUE(common.frameCB.IsValid());
}
} // namespace fbzz::tests
