/// @file    ResourceRegistryTests.cpp
/// @brief   ResourceRegistry が ResourceTraits 経由で Get / Release / Update / IsLive を解決し、失効したハンドルを拒否することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/ResourceRegistry.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {
/// @brief 型ごとの違いが ResourceTraits の特殊化だけに閉じ、Get の戻り値の型がタグから決まることを、コンパイル時に確かめる。
template<class Tag>
using GetResult = decltype(std::declval<renderer::ResourceRegistry&>().Get(std::declval<renderer::ResourceHandle<Tag>>()));

static_assert(std::is_same_v<GetResult<renderer::ShaderTag>, renderer::IShader*>);
static_assert(std::is_same_v<GetResult<renderer::TextureTag>, renderer::ITexture*>);
static_assert(std::is_same_v<GetResult<renderer::BufferTag>, renderer::IBuffer*>);
static_assert(std::is_same_v<GetResult<renderer::ConstantBufferTag>, renderer::IConstantBuffer*>);
static_assert(std::is_same_v<GetResult<renderer::PipelineStateTag>, renderer::IPipelineState*>);
static_assert(std::is_same_v<GetResult<renderer::RenderTargetTag>, renderer::IRenderTarget*>);
static_assert(std::is_same_v<GetResult<renderer::StructuredBufferTag>, renderer::IStructuredBuffer*>);
static_assert(std::is_same_v<GetResult<renderer::AccelerationStructureTag>, renderer::IAccelerationStructure*>);
/// @note ResourceManager は登録簿を public 継承する。`resources.Get(handle)` が転送ではなく継承であることを型で固定する。
static_assert(std::is_base_of_v<renderer::ResourceRegistry, renderer::ResourceManager>);
static_assert(std::is_convertible_v<renderer::ResourceManager&, renderer::ResourceRegistry&>);

class ResourceRegistryTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 登録簿の基底参照から、全種類の生存ハンドルを解決でき、IsLive も真になる。
TEST_F(ResourceRegistryTest, GetAndIsLiveResolveEveryKindOfLiveHandle)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceRegistry& registry = resources;
    const std::uint8_t rgba[4] = { 1, 2, 3, 4 };

    const auto texture = resources.Textures().Create(rgba, 1, 1);
    const auto vertexBuffer = resources.Buffers().CreateVertex(rgba, sizeof(rgba), 4);
    const auto constantBuffer = resources.Buffers().CreateConstant(16);
    const auto structuredBuffer = resources.Buffers().CreateStructured(nullptr, 4, 16);
    const auto pipelineState = resources.Pipelines().Create(renderer::PipelineStateDesc{});
    const auto renderTarget = resources.RenderTargets().Create(8, 8);

    EXPECT_NE(registry.Get(texture), nullptr);
    EXPECT_NE(registry.Get(vertexBuffer), nullptr);
    EXPECT_NE(registry.Get(constantBuffer), nullptr);
    EXPECT_NE(registry.Get(structuredBuffer), nullptr);
    EXPECT_NE(registry.Get(pipelineState), nullptr);
    EXPECT_NE(registry.Get(renderTarget), nullptr);

    EXPECT_TRUE(registry.IsLive(texture));
    EXPECT_TRUE(registry.IsLive(vertexBuffer));
    EXPECT_TRUE(registry.IsLive(constantBuffer));
    EXPECT_TRUE(registry.IsLive(structuredBuffer));
    EXPECT_TRUE(registry.IsLive(pipelineState));
    EXPECT_TRUE(registry.IsLive(renderTarget));
}

/// @brief Release の後は、同じハンドルが解決も生存も拒否され、実体が返却される。二度目の Release は何もしない。
TEST_F(ResourceRegistryTest, ReleaseMakesTheHandleStaleAndFreesTheObject)
{
    renderer::ResourceManager resources(m_device);
    const auto constantBuffer = resources.Buffers().CreateConstant(16);
    ASSERT_EQ(m_device.m_constantsAlive, 1u);

    resources.Release(constantBuffer);

    EXPECT_EQ(resources.Get(constantBuffer), nullptr);
    EXPECT_FALSE(resources.IsLive(constantBuffer));
    EXPECT_EQ(m_device.m_constantsAlive, 0u);

    resources.Release(constantBuffer);
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
}

/// @brief 解放したスロットを別の資源が再利用しても、古いハンドルは世代の違いで拒否され、新しいハンドルだけが通る。
TEST_F(ResourceRegistryTest, ReusedSlotDoesNotReviveTheStaleHandle)
{
    renderer::ResourceManager resources(m_device);
    const auto first = resources.Buffers().CreateConstant(16);
    resources.Release(first);
    const auto second = resources.Buffers().CreateConstant(16);

    ASSERT_EQ(first.id, second.id);
    EXPECT_NE(first.gen, second.gen);
    EXPECT_EQ(resources.Get(first), nullptr);
    EXPECT_FALSE(resources.IsLive(first));
    EXPECT_NE(resources.Get(second), nullptr);
    EXPECT_TRUE(resources.IsLive(second));
}

/// @brief 別の Manager が発行したハンドルは、解決・生存・返却のどれでも拒否され、元の Manager の資源に触れない。
TEST_F(ResourceRegistryTest, HandleFromAnotherManagerIsRejectedAndLeftAlone)
{
    renderer::ResourceManager owner(m_device);
    renderer::ResourceManager stranger(m_device);
    const auto handle = owner.Buffers().CreateConstant(16);
    ASSERT_NE(owner.GetInstanceId(), stranger.GetInstanceId());

    EXPECT_TRUE(owner.OwnsHandle(handle));
    EXPECT_FALSE(stranger.OwnsHandle(handle));
    EXPECT_EQ(stranger.Get(handle), nullptr);
    EXPECT_FALSE(stranger.IsLive(handle));

    stranger.Release(handle);

    EXPECT_NE(owner.Get(handle), nullptr);
    EXPECT_EQ(m_device.m_constantsAlive, 1u);
}

/// @brief 空のハンドルは、どの種類でも解決されず、返却しても何も起きない。
TEST_F(ResourceRegistryTest, NullHandleIsNeverLive)
{
    renderer::ResourceManager resources(m_device);

    EXPECT_EQ(resources.Get(renderer::ResourceHandle<renderer::TextureTag>::Null()), nullptr);
    EXPECT_EQ(resources.Get(renderer::ResourceHandle<renderer::BufferTag>::Null()), nullptr);
    EXPECT_EQ(resources.Get(renderer::ResourceHandle<renderer::RenderTargetTag>::Null()), nullptr);
    EXPECT_FALSE(resources.IsLive(renderer::ResourceHandle<renderer::ConstantBufferTag>::Null()));
    EXPECT_FALSE(resources.IsLive(renderer::ResourceHandle<renderer::BufferTag>::Null()));

    resources.Release(renderer::ResourceHandle<renderer::StructuredBufferTag>::Null());
    resources.Release(renderer::ResourceHandle<renderer::PipelineStateTag>::Null());
}

/// @brief Reset で世代が進むと、Reset 前のハンドルは登録簿が全種類で拒否し、世代の印も現在と一致しなくなる。
TEST_F(ResourceRegistryTest, ResetInvalidatesHandlesAndTheEarlierEpoch)
{
    renderer::ResourceManager resources(m_device);
    const auto constantBuffer = resources.Buffers().CreateConstant(16);
    const auto renderTarget = resources.RenderTargets().Create(8, 8);
    const renderer::ResourceEpoch before = resources.Lifetime().CurrentEpoch();

    resources.Lifetime().Reset();

    EXPECT_EQ(resources.Get(constantBuffer), nullptr);
    EXPECT_FALSE(resources.IsLive(renderTarget));
    EXPECT_FALSE(before.IsCurrent(resources));
    EXPECT_EQ(m_device.m_constantsAlive, 0u);
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    // 同じ Manager のままなので、所有元の照合 (OwnsHandle) は世代が進んでも真のまま。生死は IsLive が答える。
    EXPECT_TRUE(resources.OwnsHandle(constantBuffer));
}

/// @brief 定数バッファの Update は、トレイトを通って実体へ内容を書く。
TEST_F(ResourceRegistryTest, UpdateWritesThroughTheConstantBufferTraits)
{
    renderer::ResourceManager resources(m_device);
    const auto constantBuffer = resources.Buffers().CreateConstant(8);
    const std::uint32_t value = 0xA5A5A5A5u;

    resources.Update(constantBuffer, &value, sizeof(value));

    const renderer::IConstantBuffer* native = resources.Get(constantBuffer);
    ASSERT_NE(native, nullptr);
    const std::vector<std::uint8_t>& bytes = m_device.m_constantBytes.at(native);
    std::uint32_t written = 0;
    std::memcpy(&written, bytes.data(), sizeof(written));
    EXPECT_EQ(written, value);
}

/// @brief 頂点バッファの Update は実体を書き換え、内容版を進める。失効したハンドルの Update は何も変えない。
TEST_F(ResourceRegistryTest, BufferUpdateWritesAndAdvancesTheContentVersion)
{
    renderer::ResourceManager resources(m_device);
    const std::uint32_t initial = 1;
    const auto buffer = resources.Buffers().CreateVertex(&initial, sizeof(initial), sizeof(initial));
    renderer::BufferResourceMetadata metadata;
    ASSERT_TRUE(resources.Buffers().GetMetadata(buffer, metadata));
    const std::uint64_t versionBefore = metadata.contentVersion;

    const std::uint32_t updated = 2;
    resources.Update(buffer, &updated, sizeof(updated));

    std::uint32_t readBack = 0;
    ASSERT_NE(resources.Get(buffer), nullptr);
    ASSERT_TRUE(resources.Get(buffer)->CopyData(0, sizeof(readBack), &readBack));
    EXPECT_EQ(readBack, updated);
    ASSERT_TRUE(resources.Buffers().GetMetadata(buffer, metadata));
    EXPECT_GT(metadata.contentVersion, versionBefore);

    resources.Release(buffer);
    resources.Update(buffer, &initial, sizeof(initial));
    EXPECT_FALSE(resources.Buffers().GetMetadata(buffer, metadata));
}

/// @brief バッファのメタデータは、バッファの Release と同時に失効する (付随表の掃除が返却の一部である)。
TEST_F(ResourceRegistryTest, ReleasingABufferAlsoDropsItsMetadata)
{
    renderer::ResourceManager resources(m_device);
    const std::uint32_t bufferInit[4] = { 1, 2, 3, 4 };
    const auto buffer = resources.Buffers().CreateVertex(bufferInit, sizeof(bufferInit), 4);
    renderer::BufferResourceMetadata metadata;
    ASSERT_TRUE(resources.Buffers().GetMetadata(buffer, metadata));
    EXPECT_EQ(metadata.sizeBytes, sizeof(bufferInit));
    EXPECT_EQ(metadata.generation, buffer.gen);

    resources.Release(buffer);

    EXPECT_FALSE(resources.Buffers().GetMetadata(buffer, metadata));
    EXPECT_FALSE(resources.IsLive(buffer));
}

/// @brief 構造化バッファの Update と UpdateRegion は実体へ書き、範囲が収まらない UpdateRegion は false を返して何も書かない。
TEST_F(ResourceRegistryTest, StructuredBufferUpdateAndUpdateRegion)
{
    m_device.m_captureStructuredBytes = true;
    m_device.m_supportStructuredRegions = true;
    renderer::ResourceManager resources(m_device);
    const auto buffer = resources.Buffers().CreateStructured(nullptr, 4, 4);
    const renderer::IStructuredBuffer* native = resources.Get(buffer);
    ASSERT_NE(native, nullptr);

    const std::uint32_t whole[4] = { 1, 2, 3, 4 };
    resources.Update(buffer, whole, sizeof(whole));
    const std::uint32_t patch = 9;
    EXPECT_TRUE(resources.UpdateRegion(buffer, &patch, sizeof(patch), 8));
    EXPECT_FALSE(resources.UpdateRegion(buffer, &patch, sizeof(patch), 16));
    EXPECT_FALSE(resources.UpdateRegion(buffer, nullptr, sizeof(patch), 0));

    const std::vector<std::uint8_t>& bytes = m_device.m_structuredBytes.at(native);
    std::uint32_t elements[4] = {};
    std::memcpy(elements, bytes.data(), sizeof(elements));
    EXPECT_EQ(elements[0], 1u);
    EXPECT_EQ(elements[1], 2u);
    EXPECT_EQ(elements[2], 9u);
    EXPECT_EQ(elements[3], 4u);
}

/// @brief レンダーターゲットの Release は、プールの実体を返し、ハンドルを失効させる。
TEST_F(ResourceRegistryTest, ReleasingARenderTargetFreesItsObject)
{
    renderer::ResourceManager resources(m_device);
    const auto renderTarget = resources.RenderTargets().Create(8, 8);
    ASSERT_EQ(m_device.m_targetsAlive, 1u);

    resources.Release(renderTarget);

    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_FALSE(resources.IsLive(renderTarget));
    EXPECT_EQ(resources.Get(renderTarget), nullptr);
}

/// @brief ResourceRegistry::ReleaseOnRenderThread は自分のハンドルでだけ返却処理を呼び、別の Manager のハンドルでは呼ばない。
TEST_F(ResourceRegistryTest, ReleaseOnRenderThreadRunsOnlyForOwnHandles)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager other(m_device);
    const auto own = resources.Buffers().CreateConstant(16);
    const auto foreign = other.Buffers().CreateConstant(16);
    int ownCalls = 0;
    int foreignCalls = 0;

    resources.ReleaseOnRenderThread(own, [&] { ++ownCalls; });
    resources.ReleaseOnRenderThread(foreign, [&] { ++foreignCalls; });

    EXPECT_EQ(ownCalls, 1);
    EXPECT_EQ(foreignCalls, 0);
}
} // namespace fbzz::tests
