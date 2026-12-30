/// @file    ResourceDebugNameTests.cpp
/// @brief   GPU 資源のデバッグ名が、種類と作った場所・テクスチャのパス・描画グラフの論理名から付くことを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/RHI/Resources/BufferStore.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/RenderTargetStore.hpp>
#include <Graphics/RHI/Resources/ResourceDebugName.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include <array>
#include <cstdint>
#include <source_location>
#include <string>

namespace fbzz::tests {
namespace {
using Tracking = testkit::ResourceTrackingRenderer;

class ResourceDebugNameTest : public testkit::Fixture {
protected:
    /// @brief 1x1 の白テクスチャを CPU データから作る。
    static renderer::ResourceHandle<renderer::TextureTag> MakeTexture(renderer::ResourceManager& resources)
    {
        const std::array<std::uint8_t, 4> white{ 255, 255, 255, 255 };
        return resources.Textures().Create(white.data(), 1, 1);
    }

    /// @brief 今の行で作った資源に付くはずの名前。
    static std::string NameHere(const char* kind, const std::source_location& where)
    {
        return std::string(kind) + " (ResourceDebugNameTests.cpp:" + std::to_string(where.line()) + ")";
    }

    Tracking m_device; ///< GPU を持たない資源の数え役。付けられた名前も覚える。
};
} // namespace

/// @brief 既定の名前は種類とファイル名と行だけで、フォルダーは含まない。どちらの区切り文字でも同じ。
TEST_F(ResourceDebugNameTest, DefaultNameKeepsOnlyTheFileName)
{
    EXPECT_EQ(renderer::MakeResourceDebugName("VertexBuffer", "K:\\Engine\\src\\MeshFactory.cpp", 120), "VertexBuffer (MeshFactory.cpp:120)");
    EXPECT_EQ(renderer::MakeResourceDebugName("VertexBuffer", "Engine/src/MeshFactory.cpp", 7), "VertexBuffer (MeshFactory.cpp:7)");
    EXPECT_EQ(renderer::MakeResourceDebugName("Texture", "Plain.cpp", 1), "Texture (Plain.cpp:1)");
}

/// @brief 名前を指定しない資源にも、作った場所の名前が付く。
TEST_F(ResourceDebugNameTest, EveryResourceIsNamedAfterWhereItWasCreated)
{
    renderer::ResourceManager resources(m_device);

    const auto where = std::source_location::current();
    const auto vertices = resources.Buffers().CreateVertex(nullptr, 64, 16, where);
    const auto structured = resources.Buffers().CreateStructured(nullptr, 4, 16, where);
    const auto target = resources.RenderTargets().Create(8, 8, renderer::RenderTargetDesc{ 1, renderer::Format::RGBA16F, true }, where);

    ASSERT_TRUE(resources.IsLive(vertices));
    ASSERT_TRUE(resources.IsLive(structured));
    ASSERT_TRUE(resources.IsLive(target));
    EXPECT_EQ(Tracking::DebugName(*resources.Get(vertices)), NameHere("VertexBuffer", where));
    EXPECT_EQ(Tracking::DebugName(*resources.Get(structured)), NameHere("StructuredBuffer", where));
    EXPECT_EQ(Tracking::DebugName(*resources.Get(target)), NameHere("RenderTarget", where));
}

/// @brief パスで公開したテクスチャは、作った場所ではなくパスの名前になる。
TEST_F(ResourceDebugNameTest, PublishedTextureIsNamedAfterItsPath)
{
    renderer::ResourceManager resources(m_device);

    const auto texture = resources.Textures().Publish("Textures/Props/Barrel.png", MakeTexture(resources));

    ASSERT_TRUE(resources.IsLive(texture));
    EXPECT_EQ(Tracking::DebugName(*resources.Get(texture)), "Textures/Props/Barrel.png");
}

/// @brief 品質変更で中身を差し替えても、同じパスの名前が新しい実体へ引き継がれる。
TEST_F(ResourceDebugNameTest, ReplacedContentsKeepThePathName)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = resources.Textures().Publish("Textures/Props/Barrel.png", MakeTexture(resources));
    const renderer::ITexture* const before = resources.Get(texture);

    ASSERT_TRUE(resources.Textures().ReplaceContents(texture, MakeTexture(resources)));

    ASSERT_NE(resources.Get(texture), before) << "中身が差し替わっていない";
    // 差し替えではパスの元の表記が残っていないので、検索キー (小文字) の名前になる。
    EXPECT_EQ(Tracking::DebugName(*resources.Get(texture)), "textures/props/barrel.png");
}

} // namespace fbzz::tests
