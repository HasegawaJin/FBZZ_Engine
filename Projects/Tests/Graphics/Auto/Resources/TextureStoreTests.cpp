/// @file    TextureStoreTests.cpp
/// @brief   TextureStore のパスキャッシュ (公開・引き当て・回収)、CPU データからの生成、概算バイト数、白テクスチャを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceTrackingRenderer はファイルからの読み込みに応えないので、キャッシュへは Publish で載せ、Load はキャッシュ命中だけを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <cstdint>
#include <memory>

namespace fbzz::tests {
namespace {
/// @brief 寸法だけを持つ外部生成のテクスチャ。Register へ渡して所有を移す。
class FakeTexture final : public renderer::ITexture {
public:
    FakeTexture(std::uint32_t width, std::uint32_t height) : m_width(width), m_height(height) {}
    std::uint32_t GetWidth() const override { return m_width; }
    std::uint32_t GetHeight() const override { return m_height; }

private:
    std::uint32_t m_width; ///< 横幅 [texel]。
    std::uint32_t m_height; ///< 縦幅 [texel]。
};

class TextureStoreTest : public testkit::Fixture {
protected:
    /// @brief 1x1 の白テクスチャを CPU データから作る。
    renderer::ResourceHandle<renderer::TextureTag> MakeTexture(renderer::ResourceManager& resources)
    {
        const std::uint8_t white[4] = { 255, 255, 255, 255 };
        return resources.Textures().Create(white, 1, 1);
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief Create はプールへ載せ、GetBytes は RGBA8 換算の概算を返す。無効なハンドルは 0。
TEST_F(TextureStoreTest, CreateRegistersTheTextureAndEstimatesItsBytes)
{
    renderer::ResourceManager resources(m_device);
    const std::uint8_t pixels[4 * 2 * 4] = {};

    const auto texture = resources.Textures().Create(pixels, 4, 2);

    ASSERT_TRUE(resources.IsLive(texture));
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
    EXPECT_EQ(resources.Textures().GetBytes(texture), 4u * 2u * 4u);
    EXPECT_EQ(resources.Textures().GetBytes(renderer::ResourceHandle<renderer::TextureTag>::Null()), 0u);
}

/// @brief Create3D は奥行きも数え、未対応のバックエンドでは無効ハンドルを返して何も残さない。
TEST_F(TextureStoreTest, Create3DCountsDepthAndFailsCleanlyWhenUnsupported)
{
    renderer::ResourceManager resources(m_device);
    const std::uint8_t voxels[2 * 3 * 4 * 4] = {};

    const auto volume = resources.Textures().Create3D(voxels, 2, 3, 4);
    ASSERT_TRUE(resources.IsLive(volume));
    EXPECT_EQ(resources.Textures().GetBytes(volume), 2u * 3u * 4u * 4u);

    m_device.m_supportTexture3D = false;
    const auto unsupported = resources.Textures().Create3D(voxels, 2, 3, 4);
    EXPECT_FALSE(unsupported.IsValid());
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
}

/// @brief Publish したテクスチャは FindCached と Load が同じ実体で返し、Load は新しく作らない。
TEST_F(TextureStoreTest, PublishedTextureIsReturnedByFindCachedAndLoad)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = MakeTexture(resources);
    ASSERT_EQ(m_device.m_texturesCreated, 1u);

    const auto published = resources.Textures().Publish("Textures/Props/a.png", texture);

    EXPECT_TRUE(published == texture);
    EXPECT_TRUE(resources.Textures().FindCached("Textures/Props/a.png") == texture);
    EXPECT_TRUE(resources.Textures().Load("Textures/Props/a.png") == texture);
    EXPECT_EQ(m_device.m_texturesCreated, 1u);
    EXPECT_FALSE(resources.Textures().FindCached("Textures/Props/missing.png").IsValid());
    EXPECT_FALSE(resources.Textures().FindCached("Textures/Props/a.png", true).IsValid());
}

/// @brief 同じパスが既に載っていれば Publish は既存を返し、渡された方は返却する。
TEST_F(TextureStoreTest, PublishKeepsTheExistingEntryAndReleasesTheDuplicate)
{
    renderer::ResourceManager resources(m_device);
    const auto first = MakeTexture(resources);
    const auto second = MakeTexture(resources);
    ASSERT_EQ(m_device.m_texturesAlive, 2u);
    ASSERT_TRUE(resources.Textures().Publish("Textures/b.png", first) == first);

    const auto result = resources.Textures().Publish("Textures/b.png", second);

    EXPECT_TRUE(result == first);
    EXPECT_TRUE(resources.IsLive(first));
    EXPECT_FALSE(resources.IsLive(second));
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
}

/// @brief 失効したハンドルは Publish できず、キャッシュも汚れない。
TEST_F(TextureStoreTest, PublishRejectsAHandleThatIsNotLive)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = MakeTexture(resources);
    resources.Release(texture);

    const auto result = resources.Textures().Publish("Textures/c.png", texture);

    EXPECT_FALSE(result.IsValid());
    EXPECT_FALSE(resources.Textures().FindCached("Textures/c.png").IsValid());
}

/// @brief 公開した実体が返却された後の FindCached は、失効したハンドルではなく無効ハンドルを返す。
TEST_F(TextureStoreTest, FindCachedDoesNotReturnAReleasedTexture)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = MakeTexture(resources);
    ASSERT_TRUE(resources.Textures().Publish("Textures/released.png", texture) == texture);

    resources.Release(texture);

    EXPECT_FALSE(resources.Textures().FindCached("Textures/released.png").IsValid());
}

/// @brief 公開した実体が返却された後の Load は、キャッシュ命中とせずに読み直し、載せ直した実体は以後のキャッシュ命中で返す。
TEST_F(TextureStoreTest, LoadReadsAgainAfterTheCachedTextureWasReleased)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = MakeTexture(resources);
    ASSERT_TRUE(resources.Textures().Publish("Textures/released.png", texture) == texture);
    resources.Release(texture);

    // 代役の描画器はファイルを読めないので、読み直しは失敗して無効ハンドルになる。読み直した事実は同期読み込みの計測値で分かる。
    const auto reloaded = resources.Textures().Load("Textures/released.png");

    EXPECT_FALSE(reloaded.IsValid());
    EXPECT_EQ(resources.Textures().GetSynchronousLoadStats().attempts, 1u);

    const auto replacement = MakeTexture(resources);
    ASSERT_TRUE(resources.Textures().Publish("Textures/released.png", replacement) == replacement);
    EXPECT_TRUE(resources.Textures().Load("Textures/released.png") == replacement);
    EXPECT_EQ(resources.Textures().GetSynchronousLoadStats().attempts, 1u);
}

/// @brief 公開した実体が返却された後の Reload は、差し替え先が無いので未読み込みと同じ扱いで読み直し、失効したハンドルを返さない。
TEST_F(TextureStoreTest, ReloadReadsAgainAfterTheCachedTextureWasReleased)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = MakeTexture(resources);
    ASSERT_TRUE(resources.Textures().Publish("Textures/released.png", texture) == texture);
    resources.Release(texture);

    // 代役の描画器はファイルを読めないので、読み直しは失敗して無効ハンドルになる。
    const auto reloaded = resources.Textures().Reload("Textures/released.png");

    EXPECT_FALSE(reloaded.IsValid());
    EXPECT_EQ(resources.Textures().GetSynchronousLoadStats().attempts, 1u);
}

/// @brief Evict は単独のパスとフォルダ配下をまとめて外して実体を返し、名前が似た隣のフォルダは残す。
TEST_F(TextureStoreTest, EvictRemovesAPathOrAFolderAndKeepsNeighbours)
{
    renderer::ResourceManager resources(m_device);
    const auto inFolderA = MakeTexture(resources);
    const auto inFolderB = MakeTexture(resources);
    const auto neighbour = MakeTexture(resources);
    static_cast<void>(resources.Textures().Publish("Textures/Dir/a.png", inFolderA));
    static_cast<void>(resources.Textures().Publish("Textures/Dir/b.png", inFolderB));
    static_cast<void>(resources.Textures().Publish("Textures/Dir2/c.png", neighbour));
    ASSERT_EQ(m_device.m_texturesAlive, 3u);

    EXPECT_EQ(resources.Textures().Evict("Textures/Dir"), 2u);

    EXPECT_FALSE(resources.IsLive(inFolderA));
    EXPECT_FALSE(resources.IsLive(inFolderB));
    EXPECT_TRUE(resources.IsLive(neighbour));
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
    EXPECT_EQ(resources.Textures().Evict("Textures/Dir"), 0u);
    EXPECT_EQ(resources.Textures().Evict("Textures/Dir2/c.png"), 1u);
    EXPECT_EQ(m_device.m_texturesAlive, 0u);
}

/// @brief EvictStreamed は Load で配ったことのあるパスを外さず、配っていないパスだけを外す。
TEST_F(TextureStoreTest, EvictStreamedSkipsPathsThatWereHandedOut)
{
    renderer::ResourceManager resources(m_device);
    const auto streamed = MakeTexture(resources);
    const auto handedOut = MakeTexture(resources);
    static_cast<void>(resources.Textures().Publish("Textures/streamed.png", streamed));
    static_cast<void>(resources.Textures().Publish("Textures/handed.png", handedOut));
    // Load は配った印 (ピン) を付ける。キャッシュ命中でも付く。
    ASSERT_TRUE(resources.Textures().Load("Textures/handed.png") == handedOut);

    EXPECT_TRUE(resources.Textures().EvictStreamed("Textures/streamed.png"));
    EXPECT_FALSE(resources.Textures().EvictStreamed("Textures/handed.png"));

    EXPECT_FALSE(resources.IsLive(streamed));
    EXPECT_TRUE(resources.IsLive(handedOut));
    EXPECT_TRUE(resources.Textures().EvictStreamed("Textures/never-published.png"));
}

/// @brief ReplaceContents は target のハンドルを保ったまま中身を差し替え、uploaded 側のハンドルは使えなくなる。
TEST_F(TextureStoreTest, ReplaceContentsKeepsTheTargetHandleAndConsumesTheUpload)
{
    renderer::ResourceManager resources(m_device);
    const std::uint8_t small[4] = {};
    const std::uint8_t large[8 * 8 * 4] = {};
    const auto target = resources.Textures().Create(small, 1, 1);
    const auto uploaded = resources.Textures().Create(large, 8, 8);
    ASSERT_EQ(m_device.m_texturesAlive, 2u);

    EXPECT_TRUE(resources.Textures().ReplaceContents(target, uploaded));

    EXPECT_TRUE(resources.IsLive(target));
    EXPECT_FALSE(resources.IsLive(uploaded));
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
    EXPECT_EQ(resources.Textures().GetBytes(target), 8u * 8u * 4u);
    EXPECT_FALSE(resources.Textures().ReplaceContents(target, target));
}

/// @brief GetWhite は 1 枚を共有し、Reset 後は生きた新しい 1 枚を作り直す。
TEST_F(TextureStoreTest, WhiteTextureIsSharedAndRebuiltAfterReset)
{
    renderer::ResourceManager resources(m_device);

    const auto white = resources.Textures().GetWhite();
    ASSERT_TRUE(resources.IsLive(white));
    EXPECT_TRUE(resources.Textures().GetWhite() == white);
    EXPECT_EQ(m_device.m_texturesCreated, 1u);

    resources.Lifetime().Reset();

    EXPECT_FALSE(resources.IsLive(white));
    const auto rebuilt = resources.Textures().GetWhite();
    EXPECT_TRUE(resources.IsLive(rebuilt));
    EXPECT_EQ(m_device.m_texturesAlive, 1u);
}

/// @brief Reset はパスキャッシュも畳む。古いハンドルを返し続けない。
TEST_F(TextureStoreTest, ResetClearsThePathCache)
{
    renderer::ResourceManager resources(m_device);
    const auto texture = MakeTexture(resources);
    static_cast<void>(resources.Textures().Publish("Textures/d.png", texture));
    ASSERT_TRUE(resources.Textures().FindCached("Textures/d.png") == texture);

    resources.Lifetime().Reset();

    EXPECT_FALSE(resources.Textures().FindCached("Textures/d.png").IsValid());
    EXPECT_EQ(m_device.m_texturesAlive, 0u);
}

/// @brief トークン 0 は完了済みで、待たずに COMPLETE を返す。
TEST_F(TextureStoreTest, UploadTokenZeroIsAlwaysComplete)
{
    renderer::ResourceManager resources(m_device);

    EXPECT_TRUE(resources.Textures().IsUploadComplete(0));
    EXPECT_EQ(resources.Textures().GetUploadStatus(0), renderer::UploadStatus::COMPLETE);
}

/// @brief Register は外部生成のテクスチャを引き取り、空の入力は無効ハンドルにする。
TEST_F(TextureStoreTest, RegisterAdoptsAnExternalTexture)
{
    renderer::ResourceManager resources(m_device);

    const auto adopted = resources.Textures().Register(std::make_unique<FakeTexture>(8, 8));

    ASSERT_TRUE(resources.IsLive(adopted));
    EXPECT_EQ(resources.Textures().GetBytes(adopted), 8u * 8u * 4u);
    EXPECT_FALSE(resources.Textures().Register(nullptr).IsValid());
}

/// @brief SkyLighting のテクスチャは通常のテクスチャ表と別に登録され、同じ GetBytes で 6 面ぶんを数える。
TEST_F(TextureStoreTest, SkyLightingTextureIsRegisteredSeparatelyAndCountsSixFaces)
{
    renderer::ResourceManager resources(m_device);

    const auto sky = resources.Textures().RegisterSkyLighting(std::make_unique<FakeTexture>(4, 4));

    ASSERT_TRUE(resources.IsLive(sky));
    EXPECT_EQ(resources.Textures().GetBytes(sky), 4u * 4u * 4u * 6u);
    resources.Release(sky);
    EXPECT_FALSE(resources.IsLive(sky));
}

} // namespace fbzz::tests
