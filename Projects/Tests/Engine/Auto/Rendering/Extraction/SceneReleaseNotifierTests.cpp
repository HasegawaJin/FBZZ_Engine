/// @file    SceneReleaseNotifierTests.cpp
/// @brief   Scene 解放の通知が、ResourceManager ごとの持ち主の該当世代だけを消すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Engine/Scene/Rendering/SceneReleaseNotifier.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../../../../../Engine/src/Rendering/Extraction/SceneScopedGpuOwner.hpp"
#include "../../../../../Engine/src/Rendering/Extraction/ScenePassResources.hpp"
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief テスト用の世代別キャッシュ。ReleaseGpu の呼び出しと Entity 通知を記録する。
struct RecordingEntry {
    void ReleaseGpu(renderer::ResourceManager&) { ++releaseCount; }
    void OnEntityReleased(uint64_t, scene::EntityID entity, scene::SceneGpuEntityKind kind, renderer::ResourceManager&)
    {
        entities.push_back(entity);
        kinds.push_back(kind);
    }

    int releaseCount = 0; ///< ReleaseGpu が呼ばれた回数
    std::vector<scene::EntityID> entities; ///< 通知された Entity
    std::vector<scene::SceneGpuEntityKind> kinds; ///< 通知された種類
};

/// @brief 破棄時に ReleaseGpu の回数を外へ積むための記録。Entry は破棄後に見えないので、外で数える。
int g_totalReleases = 0; ///< 全 Entry の ReleaseGpu 呼び出しの合計

struct CountingEntry {
    void ReleaseGpu(renderer::ResourceManager&) { ++g_totalReleases; }
};

class RecordingOwner final : public scene::SceneScopedGpuOwner<RecordingEntry> {};
class CountingOwner final : public scene::SceneScopedGpuOwner<CountingEntry> {};

class SceneReleaseNotifierTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        g_totalReleases = 0;
    }
};

class FakeListener final : public scene::ISceneReleaseListener {
public:
    void OnSceneReleased(uint64_t sceneGeneration) override { scenes.push_back(sceneGeneration); }
    void OnEntityReleased(uint64_t sceneGeneration, scene::EntityID entity, scene::SceneGpuEntityKind kind) override
    {
        entityScenes.push_back(sceneGeneration);
        entities.push_back(entity);
        kinds.push_back(kind);
    }

    std::vector<uint64_t> scenes; ///< 通知された Scene 世代
    std::vector<uint64_t> entityScenes; ///< Entity 通知の Scene 世代
    std::vector<scene::EntityID> entities; ///< 通知された Entity
    std::vector<scene::SceneGpuEntityKind> kinds; ///< 通知された種類
};

} // namespace

/// @brief Play の屈折で新設した退避先だけを返す。編集側の既存分・リサイズ後の別世代・ビュー本体を巻き込まない。
TEST_F(SceneReleaseNotifierTest, SceneReleaseReturnsOnlyNewRefractionTargetsOfThatGeneration)
{
    testkit::ResourceTrackingRenderer device;
    device.m_supportRenderTargetTextures = true;
    renderer::ResourceManager resources(device);
    auto& views = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    auto& owner = resources.Lifetime().AcquireOwnedSystem<scene::ScenePassResourceOwner>();
    constexpr uint64_t PLAY_GENERATION = 27;
    auto& existing = views.View(1).particleSceneColorRT;
    auto& created = views.View(2).particleSceneColorRT;
    auto& replaced = views.View(3).particleSceneColorRT;
    ASSERT_TRUE(existing.Ensure(resources, 8, 8));
    owner.RecordView(PLAY_GENERATION, 1, existing.Handle(), existing.Handle());
    ASSERT_TRUE(created.Ensure(resources, 8, 8));
    owner.RecordView(PLAY_GENERATION, 2, {}, created.Handle());
    owner.RecordView(PLAY_GENERATION, 2, created.Handle(), created.Handle());
    const auto color = resources.RenderTargets().GetColorTexture(created.Handle(), 0);
    const auto depth = resources.RenderTargets().GetDepthTexture(created.Handle());
    ASSERT_TRUE(resources.IsLive(color));
    ASSERT_TRUE(resources.IsLive(depth));
    ASSERT_TRUE(replaced.Ensure(resources, 8, 8));
    owner.RecordView(PLAY_GENERATION, 3, {}, replaced.Handle());
    ASSERT_TRUE(replaced.Ensure(resources, 16, 16));

    scene::SceneReleaseNotifier::NotifySceneReleased(PLAY_GENERATION);
    ASSERT_NE(views.FindView(2), nullptr);
    EXPECT_FALSE(views.FindView(2)->particleSceneColorRT.IsValid());
    EXPECT_FALSE(resources.IsLive(color));
    EXPECT_FALSE(resources.IsLive(depth));
    EXPECT_TRUE(resources.IsLive(existing.Handle()));
    EXPECT_TRUE(resources.IsLive(replaced.Handle()));
    EXPECT_EQ(device.m_targetsAlive, 2u);
}

/// @brief Subscribed listeners receive scene and entity notices until they unsubscribe.
TEST_F(SceneReleaseNotifierTest, SubscribedListenersReceiveNoticesUntilTheyUnsubscribe)
{
    FakeListener first, second;
    const auto baseline = scene::SceneReleaseNotifier::SubscriberCount();
    const auto firstToken = scene::SceneReleaseNotifier::Subscribe(first);
    const auto secondToken = scene::SceneReleaseNotifier::Subscribe(second);
    EXPECT_NE(firstToken, 0u);
    EXPECT_NE(firstToken, secondToken);
    EXPECT_EQ(scene::SceneReleaseNotifier::SubscriberCount(), baseline + 2);
    scene::SceneReleaseNotifier::NotifySceneReleased(7);
    scene::SceneReleaseNotifier::NotifyEntityReleased(7, scene::EntityID{3, 2}, scene::SceneGpuEntityKind::WATER);
    EXPECT_EQ(first.scenes, std::vector<uint64_t>{7});
    EXPECT_EQ(second.scenes, std::vector<uint64_t>{7});
    ASSERT_EQ(first.entities.size(), 1u);
    EXPECT_EQ(first.entities[0], (scene::EntityID{3, 2}));
    EXPECT_EQ(first.kinds[0], scene::SceneGpuEntityKind::WATER);
    scene::SceneReleaseNotifier::Unsubscribe(firstToken);
    scene::SceneReleaseNotifier::NotifySceneReleased(8);
    EXPECT_EQ(first.scenes, std::vector<uint64_t>{7});
    EXPECT_EQ(second.scenes, (std::vector<uint64_t>{7, 8}));
    scene::SceneReleaseNotifier::Unsubscribe(secondToken);
    EXPECT_EQ(scene::SceneReleaseNotifier::SubscriberCount(), baseline);
}

/// @brief A scene notice removes only that scene generation from every manager's owner.
TEST_F(SceneReleaseNotifierTest, SceneNoticeRemovesOnlyThatGenerationFromEveryManagersOwner)
{
    testkit::ResourceTrackingRenderer device, otherDevice;
    renderer::ResourceManager first(device), second(otherDevice);
    auto& firstOwner = first.Lifetime().AcquireOwnedSystem<RecordingOwner>();
    auto& secondOwner = second.Lifetime().AcquireOwnedSystem<RecordingOwner>();
    (void)firstOwner.Acquire(1);
    (void)firstOwner.Acquire(2);
    (void)secondOwner.Acquire(1);
    (void)secondOwner.Acquire(2);
    ASSERT_EQ(firstOwner.EntryCount(), 2u);
    scene::SceneReleaseNotifier::NotifySceneReleased(1);
    EXPECT_EQ(firstOwner.Find(1), nullptr);
    EXPECT_EQ(secondOwner.Find(1), nullptr);
    ASSERT_NE(firstOwner.Find(2), nullptr);
    ASSERT_NE(secondOwner.Find(2), nullptr);
    EXPECT_EQ(firstOwner.Find(2)->releaseCount, 0);
    EXPECT_EQ(firstOwner.EntryCount(), 1u);
    EXPECT_EQ(secondOwner.EntryCount(), 1u);
}

/// @brief Released scene generations return their GPU resources exactly once.
TEST_F(SceneReleaseNotifierTest, ReleasedSceneGenerationsReturnTheirGpuResourcesExactlyOnce)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<CountingOwner>();
    (void)owner.Acquire(5);
    (void)owner.Acquire(6);
    scene::SceneReleaseNotifier::NotifySceneReleased(5);
    EXPECT_EQ(g_totalReleases, 1);
    scene::SceneReleaseNotifier::NotifySceneReleased(5);
    EXPECT_EQ(g_totalReleases, 1);
    EXPECT_EQ(owner.EntryCount(), 1u);
}

/// @brief Entity notices reach only the generation that owns the entity.
TEST_F(SceneReleaseNotifierTest, EntityNoticesReachOnlyTheGenerationThatOwnsTheEntity)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<RecordingOwner>();
    auto& target = owner.Acquire(1);
    auto& other = owner.Acquire(2);
    scene::SceneReleaseNotifier::NotifyEntityReleased(1, scene::EntityID{4, 1}, scene::SceneGpuEntityKind::TERRAIN);
    ASSERT_EQ(target.entities.size(), 1u);
    EXPECT_EQ(target.entities[0], (scene::EntityID{4, 1}));
    EXPECT_EQ(target.kinds[0], scene::SceneGpuEntityKind::TERRAIN);
    EXPECT_TRUE(other.entities.empty());
    EXPECT_EQ(owner.EntryCount(), 2u);
}

/// @brief Reset returns every entry and the owner builds fresh entries afterwards.
TEST_F(SceneReleaseNotifierTest, ResetReturnsEveryEntryAndTheOwnerBuildsFreshEntriesAfterwards)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    auto& owner = resources.Lifetime().AcquireOwnedSystem<CountingOwner>();
    (void)owner.Acquire(1);
    (void)owner.Acquire(2);
    resources.Lifetime().Reset();
    EXPECT_EQ(g_totalReleases, 2);
    EXPECT_EQ(owner.EntryCount(), 0u);
    (void)owner.Acquire(1);
    EXPECT_EQ(owner.EntryCount(), 1u);
    scene::SceneReleaseNotifier::NotifySceneReleased(1);
    EXPECT_EQ(g_totalReleases, 3);
    EXPECT_EQ(owner.EntryCount(), 0u);
}

/// @brief Destroying a manager unsubscribes its owners and returns their entries.
TEST_F(SceneReleaseNotifierTest, DestroyingAManagerUnsubscribesItsOwnersAndReturnsTheirEntries)
{
    testkit::ResourceTrackingRenderer device;
    const auto baseline = scene::SceneReleaseNotifier::SubscriberCount();
    {
        renderer::ResourceManager resources(device);
        auto& owner = resources.Lifetime().AcquireOwnedSystem<CountingOwner>();
        (void)owner.Acquire(1);
        EXPECT_EQ(scene::SceneReleaseNotifier::SubscriberCount(), baseline + 1);
    }
    EXPECT_EQ(scene::SceneReleaseNotifier::SubscriberCount(), baseline);
    EXPECT_EQ(g_totalReleases, 1);
    scene::SceneReleaseNotifier::NotifySceneReleased(1);
    EXPECT_EQ(g_totalReleases, 1);
}

} /// @note namespace fbzz::tests
