/// @file    ShaderLibraryTests.cpp
/// @brief   ShaderLibrary の読み込みキャッシュ (区切りの正規化・返却での掃除) と版・能力の照会を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 再読み込みとホットリロードの契約は ShaderReloadTests.cpp が検証する。ここは窓口の基本だけを扱う。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/ShaderLibrary.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <filesystem>

namespace fbzz::tests {
namespace {
class ShaderLibraryTest : public testkit::Fixture {
protected:
    void TearDown() override
    {
        renderer::SetShaderPathResolver(nullptr);
        testkit::Fixture::TearDown();
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};

/// @brief プロジェクトが Replaced.hlsl だけを置き換え、ほかは SDK のファイルを使う配置。
std::filesystem::path ResolveOneOverride(const std::filesystem::path& requested)
{
    const std::filesystem::path owner = requested.filename() == "Replaced.hlsl" ? "Project" : "SDK";
    return owner / requested;
}
} // namespace

/// @brief 機能を省いた版は、元のシェーダーがその隣にあるときだけ使う。置き換えられた元のシェーダーと、読めない版の代わりには、元のシェーダーを使う。
TEST_F(ShaderLibraryTest, ReducedVersionYieldsToAnOverriddenOriginal)
{
    renderer::ResourceManager resources(m_device);
    auto& library = resources.Shaders();
    renderer::SetShaderPathResolver(&ResolveOneOverride);

    const auto reduced = library.LoadReduced("Assets/Shaders/Reduced.hlsl", "Assets/Shaders/Original.hlsl");
    ASSERT_TRUE(resources.IsLive(reduced));
    EXPECT_TRUE(reduced == library.Load("Assets/Shaders/Reduced.hlsl"));

    const auto replaced = library.LoadReduced("Assets/Shaders/Other.hlsl", "Assets/Shaders/Replaced.hlsl");
    ASSERT_TRUE(resources.IsLive(replaced));
    EXPECT_TRUE(replaced == library.Load("Assets/Shaders/Replaced.hlsl"));
    EXPECT_FALSE(library.Find("Assets/Shaders/Other.hlsl").IsValid());

    m_device.m_failShader = "Assets/Shaders/Broken.hlsl";
    const auto original = library.LoadReduced("Assets/Shaders/Broken.hlsl", "Assets/Shaders/Original.hlsl");
    ASSERT_TRUE(resources.IsLive(original));
    EXPECT_TRUE(original == library.Load("Assets/Shaders/Original.hlsl"));
}

/// @brief 実行中の描画で追加したものだけを返す。通常の利用者に渡ったものと、編集側の既存シェーダーは維持する。
TEST_F(ShaderLibraryTest, TransientSceneKeepsSharedAndPromotedShaders)
{
    renderer::ResourceManager resources(m_device);
    auto& library = resources.Shaders();
    const auto edit = library.LoadForScene("Shaders/Test/edit.hlsl");
    for (int cycle = 0; cycle < 2; ++cycle) {
        const auto version = library.Version();
        library.BeginTransientScene();
        EXPECT_EQ(library.LoadForScene("Shaders/Test/edit.hlsl"), edit);
        const auto play = library.LoadForScene("Shaders/Test/play.hlsl");
        const auto shared = library.LoadForScene("Shaders/Test/shared.hlsl");
        EXPECT_EQ(library.Load("Shaders\\Test\\shared.hlsl"), shared);
        EXPECT_TRUE(resources.IsLive(play));
        library.EndTransientScene();
        EXPECT_FALSE(resources.IsLive(play));
        EXPECT_TRUE(resources.IsLive(edit));
        EXPECT_TRUE(resources.IsLive(shared));
        EXPECT_GT(library.Version(), version);
    }
}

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

/// @brief Find は読み込み済みのものだけを返す。無くても読み込まず、返した後のものも返さない。
TEST_F(ShaderLibraryTest, FindReturnsOnlyShadersThatAreLoadedNow)
{
    renderer::ResourceManager resources(m_device);
    EXPECT_FALSE(resources.Shaders().Find("Shaders/Test/find.hlsl").IsValid());
    EXPECT_EQ(m_device.m_shadersCreated, 0u);

    const auto loaded = resources.Shaders().Load("Shaders/Test/find.hlsl");
    ASSERT_TRUE(resources.IsLive(loaded));
    EXPECT_TRUE(resources.Shaders().Find("Shaders/Test/find.hlsl") == loaded);
    EXPECT_TRUE(resources.Shaders().Find("Shaders\\Test\\find.hlsl") == loaded);

    resources.Release(loaded);
    EXPECT_FALSE(resources.Shaders().Find("Shaders/Test/find.hlsl").IsValid());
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
