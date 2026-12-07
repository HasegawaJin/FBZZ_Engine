/// @file    ShaderLibraryTests.cpp
/// @brief   ShaderLibrary の読み込みキャッシュ (区切りの正規化・返却での掃除) と版・能力の照会を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 再読み込みとホットリロードの契約は ShaderReloadTests.cpp が検証する。ここは窓口の基本だけを扱う。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/ShaderLibrary.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>

namespace fbzz::tests {
namespace {
class ShaderLibraryTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 同じパスは区切りが違っても 1 つのシェーダーを返し、二重に作らない。
TEST_F(ShaderLibraryTest, LoadCachesByNormalizedPath)
{
    renderer::ResourceManager resources(m_device);

    const auto first = resources.Shaders().Load("Shaders/Test/unit.hlsl");
    const auto second = resources.Shaders().Load("Shaders\\Test\\unit.hlsl");

    ASSERT_TRUE(resources.IsLive(first));
    EXPECT_TRUE(first == second);
    EXPECT_EQ(m_device.m_shadersCreated, 1u);
}

/// @brief シェーダーを返すとパスキャッシュからも外れ、次の Load は新しいシェーダーを作る。
TEST_F(ShaderLibraryTest, ReleasingAShaderDropsItFromTheCache)
{
    renderer::ResourceManager resources(m_device);
    const auto first = resources.Shaders().Load("Shaders/Test/release.hlsl");

    resources.Release(first);
    const auto second = resources.Shaders().Load("Shaders/Test/release.hlsl");

    EXPECT_FALSE(resources.IsLive(first));
    EXPECT_TRUE(resources.IsLive(second));
    EXPECT_EQ(m_device.m_shadersCreated, 2u);
}

/// @brief 版は 1 から始まり、読み込みだけでは進まない。別の Manager のハンドルの能力は既定値になる。
TEST_F(ShaderLibraryTest, VersionStartsAtOneAndCapabilitiesAreScopedToTheManager)
{
    renderer::ResourceManager resources(m_device);
    renderer::ResourceManager stranger(m_device);
    const auto shader = resources.Shaders().Load("Shaders/Test/version.hlsl");

    EXPECT_EQ(resources.Shaders().Version(), 1u);
    EXPECT_FALSE(stranger.Shaders().GetCapabilities(shader).IsStandardPbr());
}

} // namespace fbzz::tests
