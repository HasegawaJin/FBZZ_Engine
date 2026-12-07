/// @file    ResourceOwnerLifetimeTests.cpp
/// @brief   ResourceManager のリセット通知で持ち主のフックが呼ばれ、資源が作り直されることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {
/// @brief フックの呼び出し順と、そのときの世代を記録する持ち主。定数バッファを 1 つ持つ。
class RecordingOwner final : public renderer::IGpuResourceOwner {
public:
    RecordingOwner(std::string name, std::vector<std::string>& log) : m_name(std::move(name)), m_log(log) {}

    void CreateResources(renderer::ResourceManager& resources) override
    {
        m_log.push_back("create:" + m_name + ":" + std::to_string(resources.Lifetime().CurrentEpoch().GetGeneration()));
        m_buffer = resources.Buffers().CreateConstant(16);
        ++m_createCount;
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        m_log.push_back("release:" + m_name + ":" + std::to_string(resources.Lifetime().CurrentEpoch().GetGeneration()));
        resources.Release(m_buffer);
        m_buffer = {};
        ++m_releaseCount;
    }

    renderer::ResourceHandle<renderer::ConstantBufferTag> m_buffer; ///< 持ち主が作った定数バッファ。
    int m_createCount = 0; ///< CreateResources が呼ばれた回数。
    int m_releaseCount = 0; ///< ReleaseResources が呼ばれた回数。

private:
    std::string m_name; ///< ログに出す識別名。
    std::vector<std::string>& m_log; ///< 呼び出し順の記録先。
};

/// @brief AcquireOwnedSystem で得る持ち主。ResourceManager ごとに 1 つ。
class CountingSystem final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager& resources) override
    {
        m_buffer = resources.Buffers().CreateConstant(16);
        ++m_createCount;
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        resources.Release(m_buffer);
        m_buffer = {};
    }

    renderer::ResourceHandle<renderer::ConstantBufferTag> m_buffer; ///< 持ち主が作った定数バッファ。
    int m_createCount = 0; ///< CreateResources が呼ばれた回数。
};

class ResourceOwnerLifetimeTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
    std::vector<std::string> m_log; ///< フックの呼び出し順。
};
} // namespace

/// @brief 登録した時点で CreateResources が 1 回だけ呼ばれ、二重登録では呼ばれない。
TEST_F(ResourceOwnerLifetimeTest, RegisterCreatesOnceAndIgnoresDuplicateRegistration)
{
    renderer::ResourceManager resources(m_device);
    RecordingOwner owner("a", m_log);
    resources.Lifetime().RegisterResourceOwner(owner);
    resources.Lifetime().RegisterResourceOwner(owner);

    EXPECT_EQ(owner.m_createCount, 1);
    EXPECT_NE(resources.Get(owner.m_buffer), nullptr);
    EXPECT_EQ(m_device.m_constantsAlive, 1u);
    resources.Lifetime().UnregisterResourceOwner(owner);
}

/// @brief Reset は解放 (登録の逆順、旧世代) → 作成 (登録順、新世代) の順で通知する。
TEST_F(ResourceOwnerLifetimeTest, ResetReleasesInReverseOrderThenCreatesInRegistrationOrder)
{
    renderer::ResourceManager resources(m_device);
    RecordingOwner first("a", m_log);
    RecordingOwner second("b", m_log);
    resources.Lifetime().RegisterResourceOwner(first);
    resources.Lifetime().RegisterResourceOwner(second);
    const uint64_t before = resources.Lifetime().CurrentEpoch().GetGeneration();
    m_log.clear();

    resources.Lifetime().Reset();

    const uint64_t after = resources.Lifetime().CurrentEpoch().GetGeneration();
    ASSERT_EQ(after, before + 1);
    const std::vector<std::string> expected{
        "release:b:" + std::to_string(before), "release:a:" + std::to_string(before),
        "create:a:" + std::to_string(after), "create:b:" + std::to_string(after)};
    EXPECT_EQ(m_log, expected);
    resources.Lifetime().UnregisterResourceOwner(second);
    resources.Lifetime().UnregisterResourceOwner(first);
}

/// @brief Reset の後に持ち主の資源が作り直され、旧ハンドルは無効で、生存数は増えない。
TEST_F(ResourceOwnerLifetimeTest, ResetRecreatesOwnerResourcesAndInvalidatesOldHandles)
{
    renderer::ResourceManager resources(m_device);
    RecordingOwner owner("a", m_log);
    resources.Lifetime().RegisterResourceOwner(owner);
    const auto oldHandle = owner.m_buffer;

    resources.Lifetime().Reset();

    EXPECT_EQ(owner.m_createCount, 2);
    EXPECT_EQ(owner.m_releaseCount, 1);
    EXPECT_EQ(resources.Get(oldHandle), nullptr);
    EXPECT_NE(resources.Get(owner.m_buffer), nullptr);
    EXPECT_EQ(m_device.m_constantsAlive, 1u);
    resources.Lifetime().UnregisterResourceOwner(owner);
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}

/// @brief 登録を外した持ち主は解放され、以後の Reset では呼ばれない。
TEST_F(ResourceOwnerLifetimeTest, UnregisteredOwnerIsReleasedAndNoLongerNotified)
{
    renderer::ResourceManager resources(m_device);
    RecordingOwner owner("a", m_log);
    resources.Lifetime().RegisterResourceOwner(owner);
    resources.Lifetime().UnregisterResourceOwner(owner);
    resources.Lifetime().UnregisterResourceOwner(owner);

    resources.Lifetime().Reset();

    EXPECT_EQ(owner.m_createCount, 1);
    EXPECT_EQ(owner.m_releaseCount, 1);
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}

/// @brief AcquireOwnedSystem は同じ実体を返し、Reset で作り直し、Manager の破棄で解放する。
TEST_F(ResourceOwnerLifetimeTest, AcquireOwnedSystemReusesInstanceRebuildsOnResetAndReleasesOnDestruction)
{
    {
        renderer::ResourceManager resources(m_device);
        auto& system = resources.Lifetime().AcquireOwnedSystem<CountingSystem>();
        EXPECT_EQ(&resources.Lifetime().AcquireOwnedSystem<CountingSystem>(), &system);
        EXPECT_EQ(system.m_createCount, 1);

        resources.Lifetime().Reset();

        EXPECT_EQ(&resources.Lifetime().AcquireOwnedSystem<CountingSystem>(), &system);
        EXPECT_EQ(system.m_createCount, 2);
        EXPECT_NE(resources.Get(system.m_buffer), nullptr);
        EXPECT_EQ(m_device.m_constantsAlive, 1u);
    }
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}

/// @brief 別の Manager は別の持ち主を持ち、片方の Reset はもう片方へ影響しない。
TEST_F(ResourceOwnerLifetimeTest, OwnedSystemsAreSeparatePerManager)
{
    testkit::ResourceTrackingRenderer otherDevice;
    renderer::ResourceManager first(m_device);
    renderer::ResourceManager second(otherDevice);
    auto& firstSystem = first.Lifetime().AcquireOwnedSystem<CountingSystem>();
    auto& secondSystem = second.Lifetime().AcquireOwnedSystem<CountingSystem>();
    ASSERT_NE(&firstSystem, &secondSystem);

    first.Lifetime().Reset();

    EXPECT_EQ(firstSystem.m_createCount, 2);
    EXPECT_EQ(secondSystem.m_createCount, 1);
}

} // namespace fbzz::tests
