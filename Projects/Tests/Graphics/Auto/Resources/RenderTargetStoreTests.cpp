/// @file    RenderTargetStoreTests.cpp
/// @brief   RenderTargetStore の描画先の生成と返却、色・深度のテクスチャの引き当て、計算・動的テクスチャの未対応時の振る舞いを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 色・深度の SRV ラッパーは ResourceTrackingRenderer の m_supportRenderTargetTextures を立てたときだけ作られる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/Resources/RenderTargetStore.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <cstdint>

namespace fbzz::tests {
namespace {
class RenderTargetStoreTest : public testkit::Fixture {
protected:
    RenderTargetStoreTest() { m_device.m_supportRenderTargetTextures = true; }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。色・深度の SRV ラッパーも作る。
};
} // namespace

/// @brief 色 2 枚と深度を持つ描画先は、色の添字ごとに別のテクスチャを返し、範囲外の添字は無効にする。
TEST_F(RenderTargetStoreTest, ColorAndDepthTexturesFollowTheTargetDescription)
{
    renderer::ResourceManager resources(m_device);

    const auto target = resources.RenderTargets().Create(8, 8, renderer::RenderTargetDesc{ 2, renderer::Format::RGBA16F, true });

    ASSERT_TRUE(resources.IsLive(target));
    const auto color0 = resources.RenderTargets().GetColorTexture(target, 0);
    const auto color1 = resources.RenderTargets().GetColorTexture(target, 1);
    const auto depth = resources.RenderTargets().GetDepthTexture(target);
    EXPECT_TRUE(resources.IsLive(color0));
    EXPECT_TRUE(resources.IsLive(color1));
    EXPECT_TRUE(resources.IsLive(depth));
    EXPECT_FALSE(color0 == color1);
    EXPECT_FALSE(resources.RenderTargets().GetColorTexture(target, 2).IsValid());
    EXPECT_EQ(m_device.m_targetsAlive, 1u);
    EXPECT_EQ(m_device.m_texturesAlive, 3u);
}

/// @brief 深度を持たない描画先は深度のテクスチャを引けず、色だけが登録される。
TEST_F(RenderTargetStoreTest, TargetWithoutDepthHasNoDepthTexture)
{
    renderer::ResourceManager resources(m_device);

    const auto target = resources.RenderTargets().Create(4, 4, renderer::RenderTargetDesc{ 1, renderer::Format::RGBA16F, false });

    ASSERT_TRUE(resources.IsLive(target));
    EXPECT_TRUE(resources.IsLive(resources.RenderTargets().GetColorTexture(target)));
    EXPECT_FALSE(resources.RenderTargets().GetDepthTexture(target).IsValid());
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
}

/// @brief 短縮形は RGBA16F の色 1 枚と深度を持ち、GetCubemapTexture は色の 0 番と同じテクスチャを返す。
TEST_F(RenderTargetStoreTest, ShortFormHasOneColorAndDepth)
{
    renderer::ResourceManager resources(m_device);

    const auto target = resources.RenderTargets().Create(4, 4);

    ASSERT_TRUE(resources.IsLive(target));
    const auto color = resources.RenderTargets().GetColorTexture(target);
    EXPECT_TRUE(resources.IsLive(color));
    EXPECT_TRUE(resources.IsLive(resources.RenderTargets().GetDepthTexture(target)));
    EXPECT_TRUE(resources.RenderTargets().GetCubemapTexture(target) == color);
    EXPECT_EQ(m_device.m_texturesAlive, 2u);
}

/// @brief 描画先を返すと、色・深度のテクスチャも一緒に返り、ハンドルは引けなくなる。
TEST_F(RenderTargetStoreTest, ReleasingTheTargetReleasesItsColorAndDepthTextures)
{
    renderer::ResourceManager resources(m_device);
    const auto target = resources.RenderTargets().Create(8, 8, 2);
    const auto color = resources.RenderTargets().GetColorTexture(target, 0);
    const auto depth = resources.RenderTargets().GetDepthTexture(target);
    ASSERT_EQ(m_device.m_texturesAlive, 3u);

    resources.Release(target);

    EXPECT_FALSE(resources.IsLive(target));
    EXPECT_FALSE(resources.IsLive(color));
    EXPECT_FALSE(resources.IsLive(depth));
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(m_device.m_texturesAlive, 0u);
    EXPECT_FALSE(resources.RenderTargets().GetColorTexture(target).IsValid());
    EXPECT_FALSE(resources.RenderTargets().GetDepthTexture(target).IsValid());
}

/// @brief バックエンドが描画先を作れなければ無効ハンドルを返し、何も残さない。
TEST_F(RenderTargetStoreTest, CreateFailureLeavesNothingBehind)
{
    renderer::ResourceManager resources(m_device);
    m_device.m_failTargetAfter = 0;

    const auto target = resources.RenderTargets().Create(8, 8);

    EXPECT_FALSE(target.IsValid());
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(m_device.m_texturesAlive, 0u);
}

/// @brief 3D の計算テクスチャは対応するときだけ作れ、未対応なら無効ハンドルを返す。
TEST_F(RenderTargetStoreTest, ComputeTexture3DDependsOnBackendSupport)
{
    renderer::ResourceManager resources(m_device);

    const auto volume = resources.RenderTargets().CreateComputeTexture3D(2, 3, 4);
    EXPECT_TRUE(resources.IsLive(volume));
    EXPECT_EQ(m_device.m_texturesAlive, 1u);

    m_device.m_supportTexture3D = false;
    EXPECT_FALSE(resources.RenderTargets().CreateComputeTexture3D(2, 3, 4).IsValid());
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
}

/// @brief キューブマップ・2D の計算・動的テクスチャを作れないバックエンドでは、どれも無効ハンドルを返す。
TEST_F(RenderTargetStoreTest, UnsupportedKindsReturnNullHandles)
{
    renderer::ResourceManager resources(m_device);

    EXPECT_FALSE(resources.RenderTargets().CreateCubemap(16).IsValid());
    EXPECT_FALSE(resources.RenderTargets().CreateComputeTexture(4, 4).IsValid());
    EXPECT_FALSE(resources.RenderTargets().CreateDynamicTexture(4, 4, renderer::DynamicTextureFormat::R8).IsValid());
    EXPECT_EQ(m_device.m_targetsAlive, 0u);
    EXPECT_EQ(m_device.m_texturesAlive, 0u);
}

} // namespace fbzz::tests
