/// @file    UIInteractionTests.cpp
/// @brief   GPU の有無によらない UI 入力・文字計測と次フレーム通知、フォントのページの寿命を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Components/UI/UIButton.hpp>
#include <Engine/Scene/Components/UI/UIImage.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Components/UI/UIControls.hpp>
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Engine/Scene/UI/UIPointer.hpp>
#include <Core/Util/FileIO.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../../../../../Engine/src/Scene/Systems/UI/UIRuntimeGeometry.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {
/// @brief BMFont 形式の .fnt。"A" だけを持ち、ページ画像は同じフォルダーの Glyphs.png。
constexpr const char* BMFONT_TEXT =
    "info face=\"Test\" size=20\ncommon lineHeight=20 base=15 scaleW=32 scaleH=32 pages=1\n"
    "page id=0 file=\"Glyphs.png\"\nchars count=1\n"
    "char id=65 x=0 y=0 width=8 height=10 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n";

/// @brief 旧独自形式の .fnt。"A" だけを持ち、ページ画像は .fnt と同じ名前の .png。
constexpr const char* LEGACY_FONT_TEXT = "line_height 20\nbase 15\ncell_w 8\nglyph 65 0 0 0.25 0.5 8\n";

/// @brief TrueType の 16 bit 値を、上位バイトを先にして末尾へ足す。
/// @param[in,out] bytes 追加先。
/// @param[in] values 追加する値。負の値は 2 の補数で書く。
void AppendBigEndian(std::vector<std::uint8_t>& bytes, const std::vector<int>& values)
{
    for (const int value : values) {
        const auto word = static_cast<std::uint16_t>(value);
        bytes.push_back(static_cast<std::uint8_t>(word >> 8));
        bytes.push_back(static_cast<std::uint8_t>(word & 0xFF));
    }
}

/// @brief "A" に長方形 1 つを割り当てた最小の TrueType フォントを組み立てる。1 em は 1000 フォント単位。
/// @see https://learn.microsoft.com/en-us/typography/opentype/spec/otff OpenType font file
std::vector<std::uint8_t> BuildRectangleFont()
{
    struct Table {
        std::string_view tag;  ///< 4 文字の表名。
        std::vector<int> data; ///< 表の内容。16 bit 値の並び。
    };
    // glyf は輪郭 1 つ・4 点。点は直前の点からの差分で書き、フラグ 1 は「曲線の制御点ではなく線上の点」を表す。
    // loca の 17 は、glyf 全体の長さ (16 bit 値 17 個)。グリフ 0 は長さ 0 なので図形を持たない。
    const Table tables[] = {
        { "cmap", { 0, 1, 3, 1, 0, 12, 6, 12, 0, 'A', 1, 1 } },
        { "glyf", { 1, 100, 0, 600, 700, 3, 0, 0x0101, 0x0101, 100, 0, 500, 0, 0, 700, 0, -700 } },
        { "head", { 1, 0, 1, 0, 0, 0, 0, 0, 0, 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
        { "hhea", { 1, 0, 800, -200, 0, 700, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2 } },
        { "hmtx", { 600, 0, 700, 100 } },
        { "loca", { 0, 0, 17 } },
        { "maxp", { 1, 0, 2 } },
    };
    constexpr int HEADER_BYTES = 12;
    constexpr int RECORD_BYTES = 16;
    const int tableCount = static_cast<int>(std::size(tables));

    std::vector<std::uint8_t> bytes;
    AppendBigEndian(bytes, { 1, 0, tableCount, 0, 0, 0 });
    int offset = HEADER_BYTES + RECORD_BYTES * tableCount;
    for (const Table& table : tables) {
        const int byteCount = static_cast<int>(table.data.size() * sizeof(std::uint16_t));
        bytes.insert(bytes.end(), table.tag.begin(), table.tag.end());
        AppendBigEndian(bytes, { 0, 0, 0, offset, 0, byteCount });
        offset += byteCount;
    }
    for (const Table& table : tables) {
        AppendBigEndian(bytes, table.data);
    }
    return bytes;
}
} // namespace

class UIInteractionTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        m_pointerActive = scene::UIPointer::IsActive();
        m_pointer = scene::UIPointer::Position();
        m_pressed = scene::UIPointer::Pressed();
        scene::UIPointer::Clear();
        auto& root = m_scene.CreateGameObject("Canvas");
        auto& canvas = root.AddComponent<scene::UICanvas>();
        canvas.canvasWidth = canvas.canvasHeight = 100.0f;
        canvas.navigationEnabled = false;
        m_buttonObject = &m_scene.CreateGameObject("Button");
        m_buttonObject->SetParent(root);
        m_buttonObject->transform.position = {10, 10, 0};
        m_buttonObject->transform.scale = {40, 30, 1};
        m_button = &m_buttonObject->AddComponent<scene::UIButton>();
        m_view.width = m_view.height = 100;
        m_view.pointer = {20, 20};
        m_view.gameplayInput = false;
    }
    void TearDown() override
    {
        scene::UIPointer::Clear();
        if (m_pointerActive) {
            scene::UIPointer::Set(m_pointer, m_pressed);
        }
        EngineFixture::TearDown();
    }
    void Step(bool pressed)
    {
        ++m_view.frameCount;
        scene::UpdateUIInteraction(m_scene, m_context, m_view, pressed);
    }
    scene::Scene m_scene;
    scene::UIInteractionContext m_context;
    scene::UIInputView m_view;
    scene::GameObject* m_buttonObject = nullptr;
    scene::UIButton* m_button = nullptr;
    math::Vector2 m_pointer;
    bool m_pointerActive = false, m_pressed = false;
};

/// @brief Headless click survives repeated views and is read on the next update.
TEST_F(UIInteractionTest, HeadlessClickSurvivesRepeatedViewsAndIsReadOnTheNextUpdate)
{
    Step(true);
    EXPECT_EQ(m_button->state, scene::UIButtonState::PRESSED);
    Step(false);
    EXPECT_TRUE(m_button->onClick);
    scene::UpdateUIInteraction(m_scene, m_context, m_view, false);
    EXPECT_TRUE(m_button->onClick);
    ++m_view.frameCount;
    EXPECT_TRUE(m_button->onClick);
    scene::UpdateUIInteraction(m_scene, m_context, m_view, false);
    EXPECT_FALSE(m_button->onClick);
}

/// @brief Text metrics resolve without page textures and define the interactive rect.
TEST_F(UIInteractionTest, TextMetricsResolveWithoutPageTexturesAndDefineTheInteractiveRect)
{
    testkit::TempDir temp("ui-cpu-font");
    ASSERT_TRUE(temp.IsValid());
    const auto base = temp.File("Metrics").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(base + ".fnt",
        "info face=\"Test\" size=20\ncommon lineHeight=20 base=15 scaleW=32 scaleH=32 pages=1\n"
        "page id=0 file=\"Missing.png\"\nchars count=2\n"
        "char id=65 x=0 y=0 width=8 height=10 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n"
        "char id=32 x=0 y=0 width=0 height=0 xoffset=0 yoffset=0 xadvance=4 page=0 chnl=15\n"));
    auto& text = m_buttonObject->AddComponent<scene::UIText>();
    text.fontPath = base;
    text.fontSize = 20.0f;
    text.letterSpacing = 0.0f;
    text.text = "A A";
    Step(true);
    EXPECT_VEC2_NEAR(text.resolvedSize, (math::Vector2{20, 20}), testkit::kTolerance);
    Step(false);
    EXPECT_TRUE(m_button->onClick);
    ASSERT_EQ(m_context.fontMetricsCache.size(), 1u);
    for (const auto& [key, font] : m_context.fontMetricsCache) EXPECT_FALSE(font.GetTexture().IsValid());
}

/// @brief Failed GPU initialization still processes input and scene view does not erase notification.
TEST_F(UIInteractionTest, FailedGpuInitializationStillProcessesInputAndSceneViewDoesNotEraseNotification)
{
    testkit::ResourceTrackingRenderer device;
    device.m_failConstantAfter = 0;
    renderer::ResourceManager resources(device);
    scene::UISystemContext context;
    context.gameplayInput = false;
    const auto draw = [&](bool pressed, scene::UIRenderTargetView view) {
        scene::UISystem(m_scene, device, resources, context,
            { 100, 100, math::Vector3::ZERO, math::Quaternion::Identity(), math::Matrix4::Identity(), view },
            { {20, 20}, pressed, m_view.frameCount });
    };
    ++m_view.frameCount;
    draw(true, scene::UIRenderTargetView::GameViewport);
    EXPECT_EQ(m_button->state, scene::UIButtonState::PRESSED);
    ++m_view.frameCount;
    draw(false, scene::UIRenderTargetView::GameViewport);
    EXPECT_TRUE(m_button->onClick);
    draw(false, scene::UIRenderTargetView::SceneViewport);
    EXPECT_TRUE(m_button->onClick);
    scene::UISystemReleaseGpuResources(context);
}

/// @brief 画像の塗り潰しとテキストの描画順を、GPU リソースの再作成前後で検証する。
TEST_F(UIInteractionTest, DrawsFilledImageThenTextBeforeAndAfterResourceReset)
{
    testkit::TempDir temp("ui-render-font");
    ASSERT_TRUE(temp.IsValid());
    const auto fontBasePath = temp.File("Font").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(fontBasePath + ".fnt",
        "info face=\"Test\" size=20\ncommon lineHeight=20 base=15 scaleW=32 scaleH=32 pages=1\n"
        "page id=0 file=\"Glyphs.png\"\nchars count=1\n"
        "char id=65 x=0 y=0 width=8 height=10 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n"));

    auto& image = m_buttonObject->AddComponent<scene::UIImage>();
    image.fillAmount = 0.5f;
    auto& labelObject = m_scene.CreateGameObject("Label");
    labelObject.SetParent(*m_buttonObject->GetParent());
    auto& text = labelObject.AddComponent<scene::UIText>();
    text.text = "AA";
    text.fontPath = fontBasePath;
    text.fontSize = 20.0f;
    text.sortOrder = 1;

    std::vector<renderer::DrawCall> drawCalls;
    testkit::ResourceTrackingRenderer device;
    device.m_drawCalls = &drawCalls;
    renderer::ResourceManager resources(device);
    scene::UISystemContext context;
    context.gameplayInput = false;

    const auto verifyDraws = [&] {
        const std::array<uint8_t, 4> glyphPixel{ 255, 255, 255, 255 };
        const auto glyphTexture = resources.Textures().Publish(temp.File("Glyphs.png").generic_string(),
            resources.Textures().Create(glyphPixel.data(), 1, 1));
        ASSERT_TRUE(glyphTexture.IsValid());

        drawCalls.clear();
        ++m_view.frameCount;
        scene::UISystem(m_scene, device, resources, context,
            { 100, 100, math::Vector3::ZERO, math::Quaternion::Identity(), math::Matrix4::Identity(),
              scene::UIRenderTargetView::GameViewport },
            { {}, false, m_view.frameCount });
        ASSERT_EQ(drawCalls.size(), 2u);
        const auto& imageDraw = drawCalls[0];
        const auto& textDraw = drawCalls[1];
        EXPECT_EQ(imageDraw.shader, context.shader);
        EXPECT_EQ(imageDraw.textures[0], resources.Textures().GetWhite());
        EXPECT_EQ(imageDraw.vertexCount, 6u);
        EXPECT_EQ(textDraw.shader, context.textShader);
        EXPECT_EQ(textDraw.textures[0], glyphTexture);
        EXPECT_EQ(textDraw.vertexCount, 12u);
        EXPECT_NE(imageDraw.vertexBuffer, textDraw.vertexBuffer);
        // HUD の短いラベルは画像と同じ容量のプールを利用し、同時に使う実体は分ける。大きさは確保の単位 1 つに収める。
        renderer::BufferResourceMetadata imageInfo{};
        renderer::BufferResourceMetadata textInfo{};
        ASSERT_TRUE(resources.Buffers().GetMetadata(imageDraw.vertexBuffer, imageInfo));
        ASSERT_TRUE(resources.Buffers().GetMetadata(textDraw.vertexBuffer, textInfo));
        EXPECT_EQ(textInfo.sizeBytes, imageInfo.sizeBytes);
        EXPECT_GE(textInfo.sizeBytes, textDraw.vertexCount * sizeof(scene::UIVertex2D));
        EXPECT_LE(textInfo.sizeBytes, renderer::DynamicVertexBufferPool::ALLOCATION_BYTES);

        std::array<scene::UIVertex2D, 6> imageVertices{};
        const auto* imageBuffer = resources.Get(imageDraw.vertexBuffer);
        ASSERT_NE(imageBuffer, nullptr);
        ASSERT_TRUE(imageBuffer->CopyData(0, sizeof(imageVertices), imageVertices.data()));
        const auto [left, right] = std::minmax_element(imageVertices.begin(), imageVertices.end(),
            [](const auto& first, const auto& second) { return first.pos.x < second.pos.x; });
        EXPECT_NEAR(right->pos.x - left->pos.x, 20.0f, testkit::kTolerance);
    };

    ASSERT_NO_FATAL_FAILURE(verifyDraws());
    const auto previousImageShader = drawCalls[0].shader;
    const auto previousFontPage = drawCalls[1].textures[0];
    resources.Lifetime().Reset();
    ASSERT_NO_FATAL_FAILURE(verifyDraws());
    EXPECT_NE(drawCalls[0].shader, previousImageShader);
    EXPECT_NE(drawCalls[1].textures[0], previousFontPage);
    scene::UISystemReleaseGpuResources(context);
}

/// @brief 文字だけの Canvas を描き、文字の DrawCall が使うページの寿命を調べる土台。
class UIFontPageLifetimeTest : public UIInteractionTest {
protected:
    void SetUp() override
    {
        UIInteractionTest::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        m_device.m_drawCalls = &m_drawCalls;
        m_device.m_supportDynamicTextures = true;
        auto& labelObject = m_scene.CreateGameObject("Label");
        labelObject.SetParent(*m_buttonObject->GetParent());
        m_text = &labelObject.AddComponent<scene::UIText>();
        m_text->text = "A";
        m_text->fontSize = 20.0f;
    }

    /// @brief .fnt を一時フォルダーへ書き、ページ画像の代わりのテクスチャをパスキャッシュへ載せて、描く文字に割り当てる。
    /// @param[in] fntText .fnt の内容。
    /// @param[in] pageFile .fnt が参照するページ画像のファイル名。
    /// @return パスキャッシュが配るページ。準備に失敗したら無効ハンドル。
    renderer::ResourceHandle<renderer::TextureTag> UseStaticFont(const char* fntText, const char* pageFile)
    {
        m_text->fontPath = m_temp.File("Font").generic_string();
        if (!util::file_io::WriteText(m_text->fontPath + ".fnt", fntText)) {
            return {};
        }
        const std::array<std::uint8_t, 4> glyphPixel{ 255, 255, 255, 255 };
        return m_resources.Textures().Publish(m_temp.File(pageFile).generic_string(),
            m_resources.Textures().Create(glyphPixel.data(), 1, 1));
    }

    /// @brief 組み立てた .ttf を一時フォルダーへ書き、描く文字に割り当てる。
    /// @return 書き込めたら true。
    bool UseDynamicFont()
    {
        const auto path = m_temp.File("Font.ttf");
        m_text->fontPath = path.generic_string();
        const auto bytes = BuildRectangleFont();
        return util::file_io::WriteBinary(path, bytes.data(), bytes.size());
    }

    /// @brief 1 フレーム描き、文字の DrawCall に束縛されたページを返す。
    /// @return 文字が描かれなければ無効ハンドル。
    renderer::ResourceHandle<renderer::TextureTag> DrawTextPage(scene::UISystemContext& context)
    {
        m_drawCalls.clear();
        ++m_view.frameCount;
        scene::UISystem(m_scene, m_device, m_resources, context,
            { 100, 100, math::Vector3::ZERO, math::Quaternion::Identity(), math::Matrix4::Identity(),
              scene::UIRenderTargetView::GameViewport },
            { {}, false, m_view.frameCount });
        for (const auto& drawCall : m_drawCalls) {
            if (drawCall.shader == context.textShader) {
                return drawCall.textures[0];
            }
        }
        return {};
    }

    /// @brief 2 つの Context が同じ静的フォントを使い、片方が資源を返しても、残る側と新しい側が生きたページで描けることを確かめる。
    /// @param[in] page UseStaticFont が返した共有のページ。
    void ExpectSharedPageSurvivesContextRelease(renderer::ResourceHandle<renderer::TextureTag> page)
    {
        scene::UISystemContext editContext;
        scene::UISystemContext playContext;
        ASSERT_EQ(DrawTextPage(editContext), page);
        ASSERT_EQ(DrawTextPage(playContext), page);

        scene::UISystemReleaseGpuResources(playContext);

        EXPECT_TRUE(m_resources.IsLive(DrawTextPage(editContext)));
        scene::UISystemContext nextPlayContext;
        EXPECT_TRUE(m_resources.IsLive(DrawTextPage(nextPlayContext)));
    }

    testkit::TempDir m_temp{ "ui-font-page" }; ///< フォントの書き出し先。
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない描画器。
    renderer::ResourceManager m_resources{ m_device }; ///< すべての Context が共有する資源の管理。
    std::vector<renderer::DrawCall> m_drawCalls; ///< 直近の 1 フレームで送られた描画。
    scene::UIText* m_text = nullptr; ///< 描く文字。m_scene が所有する。
};

/// @brief 静的フォントのページはパスキャッシュからの借り物なので、片方の Context の解放で失効しない。
TEST_F(UIFontPageLifetimeTest, StaticFontPageSurvivesReleaseOfAnotherContext)
{
    const auto page = UseStaticFont(BMFONT_TEXT, "Glyphs.png");
    ASSERT_TRUE(m_resources.IsLive(page));

    ExpectSharedPageSurvivesContextRelease(page);
}

/// @brief 旧形式の .fnt でも、ページは借り物として同じ契約を守る。
TEST_F(UIFontPageLifetimeTest, LegacyFontPageSurvivesReleaseOfAnotherContext)
{
    const auto page = UseStaticFont(LEGACY_FONT_TEXT, "Font.png");
    ASSERT_TRUE(m_resources.IsLive(page));

    ExpectSharedPageSurvivesContextRelease(page);
}

/// @brief 動的フォントのページは Context ごとに自前で作るので、解放した側のページだけが返る。
TEST_F(UIFontPageLifetimeTest, DynamicFontPageIsReleasedWithItsContext)
{
    ASSERT_TRUE(UseDynamicFont());
    scene::UISystemContext editContext;
    scene::UISystemContext playContext;
    const auto editPage = DrawTextPage(editContext);
    const auto playPage = DrawTextPage(playContext);
    ASSERT_TRUE(m_resources.IsLive(editPage));
    ASSERT_TRUE(m_resources.IsLive(playPage));
    ASSERT_NE(editPage, playPage);

    scene::UISystemReleaseGpuResources(playContext);

    EXPECT_FALSE(m_resources.IsLive(playPage));
    EXPECT_TRUE(m_resources.IsLive(editPage));
    EXPECT_EQ(DrawTextPage(editContext), editPage);
}

/// @brief ムーブ構築とムーブ代入の後も、静的フォントのページは返さず、動的フォントのページは最後の持ち主が 1 度だけ返す。
TEST_F(UIFontPageLifetimeTest, MovedAtlasKeepsWhetherItOwnsItsPages)
{
    constexpr float RASTER_PIXEL_HEIGHT = 24.0f;
    const auto staticPage = UseStaticFont(BMFONT_TEXT, "Glyphs.png");
    ASSERT_TRUE(m_resources.IsLive(staticPage));
    const std::string staticPath = m_text->fontPath;
    ASSERT_TRUE(UseDynamicFont());
    const std::string dynamicPath = m_text->fontPath;
    renderer::ResourceHandle<renderer::TextureTag> firstDynamicPage;
    renderer::ResourceHandle<renderer::TextureTag> secondDynamicPage;

    {
        renderer::FontAtlas staticSource;
        ASSERT_TRUE(staticSource.Load(staticPath, m_resources, RASTER_PIXEL_HEIGHT));
        renderer::FontAtlas dynamicSource;
        ASSERT_TRUE(dynamicSource.Load(dynamicPath, m_resources, RASTER_PIXEL_HEIGHT));
        dynamicSource.PrepareText("A", m_resources);
        firstDynamicPage = dynamicSource.GetTexture();
        renderer::FontAtlas overwritten;
        ASSERT_TRUE(overwritten.Load(dynamicPath, m_resources, RASTER_PIXEL_HEIGHT));
        overwritten.PrepareText("A", m_resources);
        secondDynamicPage = overwritten.GetTexture();
        ASSERT_TRUE(m_resources.IsLive(firstDynamicPage));
        ASSERT_TRUE(m_resources.IsLive(secondDynamicPage));

        renderer::FontAtlas staticAtlas(std::move(staticSource));
        renderer::FontAtlas dynamicAtlas(std::move(dynamicSource));
        EXPECT_EQ(staticAtlas.GetTexture(), staticPage);
        EXPECT_EQ(dynamicAtlas.GetTexture(), firstDynamicPage);

        // 動的を静的で上書きすると、上書きされた側が作ったページだけが返る。
        overwritten = std::move(staticAtlas);
        EXPECT_FALSE(m_resources.IsLive(secondDynamicPage));
        EXPECT_TRUE(m_resources.IsLive(staticPage));

        // 静的を動的で上書きしても借り物のページは返さず、動的のページは新しい持ち主へ移る。
        overwritten = std::move(dynamicAtlas);
        EXPECT_TRUE(m_resources.IsLive(staticPage));
        EXPECT_EQ(overwritten.GetTexture(), firstDynamicPage);
        EXPECT_TRUE(m_resources.IsLive(firstDynamicPage));
    }

    EXPECT_FALSE(m_resources.IsLive(firstDynamicPage));
    EXPECT_TRUE(m_resources.IsLive(staticPage));
}

/// @brief ResourceManager のリセットでは、持ち主のフックが Context の GPU 資源を返し、次の描画で作り直す。
TEST_F(UIInteractionTest, ResourceResetReleasesContextThroughOwnerHookAndRecreatesOnNextDraw)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    scene::UISystemContext context;
    context.gameplayInput = false;
    const auto draw = [&] {
        ++m_view.frameCount;
        scene::UISystem(m_scene, device, resources, context,
            { 100, 100, math::Vector3::ZERO, math::Quaternion::Identity(), math::Matrix4::Identity(),
              scene::UIRenderTargetView::GameViewport },
            { {}, false, m_view.frameCount });
    };
    draw();
    ASSERT_TRUE(context.initialized);
    ASSERT_TRUE(context.shader.IsValid());
    EXPECT_TRUE(context.gpuBinding.IsBoundTo(resources.GetInstanceId()));

    resources.Lifetime().Reset();
    EXPECT_FALSE(context.initialized);
    EXPECT_FALSE(context.shader.IsValid());

    draw();
    EXPECT_TRUE(context.initialized);
    EXPECT_TRUE(context.shader.IsValid());
}

/// @brief 別の ResourceManager へ付け替えると、前の Manager 側の資源を返してから作り直す。
TEST_F(UIInteractionTest, SwitchingResourceManagerReleasesPreviousResourcesAndRebinds)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager first(device);
    renderer::ResourceManager second(device);
    scene::UISystemContext context;
    context.gameplayInput = false;
    const auto draw = [&](renderer::ResourceManager& resources) {
        ++m_view.frameCount;
        scene::UISystem(m_scene, device, resources, context,
            { 100, 100, math::Vector3::ZERO, math::Quaternion::Identity(), math::Matrix4::Identity(),
              scene::UIRenderTargetView::GameViewport },
            { {}, false, m_view.frameCount });
    };
    draw(first);
    ASSERT_TRUE(context.gpuBinding.IsBoundTo(first.GetInstanceId()));
    draw(second);
    EXPECT_TRUE(context.gpuBinding.IsBoundTo(second.GetInstanceId()));
    EXPECT_FALSE(context.gpuBinding.IsBoundTo(first.GetInstanceId()));
    EXPECT_TRUE(context.initialized);
    EXPECT_TRUE(context.shader.IsValid());
}

/// @brief Losing depth after input cancels that canvas even within the same frame.
TEST_F(UIInteractionTest, LosingDepthAfterInputCancelsThatCanvasEvenWithinTheSameFrame)
{
    auto* canvasObject = m_buttonObject->GetParent();
    ASSERT_NE(canvasObject, nullptr);
    canvasObject->GetComponent<scene::UICanvas>()->renderMode = scene::UIRenderMode::ScreenSpaceCamera;
    Step(true);
    EXPECT_EQ(m_button->state, scene::UIButtonState::PRESSED);

    m_view.sceneDepthAvailable = false;
    scene::UpdateUIInteraction(m_scene, m_context, m_view, false);

    EXPECT_EQ(m_button->state, scene::UIButtonState::NORMAL);
    EXPECT_FALSE(m_button->wasPressedOnThis);
    m_view.sceneDepthAvailable = true;
    Step(false);
    EXPECT_FALSE(m_button->onClick);
}

/// @brief Headless navigation focus uses the resolved button rectangle.
TEST_F(UIInteractionTest, HeadlessNavigationFocusUsesTheResolvedButtonRectangle)
{
    auto* canvasObject = m_buttonObject->GetParent();
    ASSERT_NE(canvasObject, nullptr);
    auto& canvas = *canvasObject->GetComponent<scene::UICanvas>();
    canvas.navigationEnabled = true;
    auto& navigation = m_buttonObject->AddComponent<scene::UINavigation>();
    navigation.selectOnStart = true;
    m_view.pointer = {90, 90};

    Step(false);

    EXPECT_TRUE(navigation.focused);
    EXPECT_EQ(canvas.focusedObject.Resolve(m_scene), m_buttonObject);
    EXPECT_EQ(m_button->state, scene::UIButtonState::HOVERED);
    EXPECT_FALSE(scene::UIPointer::IsActive());
}

/// @brief Checks reusing context for another scene in the same frame processes the new scene.
TEST_F(UIInteractionTest, ReusingContextForAnotherSceneInTheSameFrameProcessesTheNewScene)
{
    Step(true);
    scene::Scene other;
    auto& root = other.CreateGameObject("Canvas");
    auto& canvas = root.AddComponent<scene::UICanvas>();
    canvas.canvasWidth = canvas.canvasHeight = 100;
    canvas.navigationEnabled = false;
    auto& object = other.CreateGameObject("Button");
    object.SetParent(root);
    object.transform.position = {10, 10, 0};
    object.transform.scale = {40, 30, 1};
    auto& button = object.AddComponent<scene::UIButton>();
    scene::UpdateUIInteraction(other, m_context, m_view, true);
    EXPECT_EQ(button.state, scene::UIButtonState::PRESSED);
    ++m_view.frameCount;
    scene::UpdateUIInteraction(other, m_context, m_view, false);
    EXPECT_TRUE(button.onClick);
}

/// @brief 子は sortOrder の小さい順に並び、同じ値どうしは Hierarchy の順を保つ。画像と文字の両方を持つ子は、大きい方の値で並べる。
TEST_F(UIInteractionTest, ChildrenFollowTheSortOrderAndKeepTheHierarchyOrderOnTies)
{
    auto& parent = m_scene.CreateGameObject("Sorted parent");
    const auto addChild = [&](const char* name, std::optional<int> image, std::optional<int> text) {
        auto& child = m_scene.CreateGameObject(name);
        child.SetParent(parent);
        if (image) {
            child.AddComponent<scene::UIImage>().sortOrder = *image;
        }
        if (text) {
            child.AddComponent<scene::UIText>().sortOrder = *text;
        }
    };
    using Names = std::vector<std::string>;
    const auto sortedNames = [&] {
        std::vector<scene::GameObject*> children;
        scene::ui_runtime_detail::SortUIChildren(parent, children);
        Names names;
        for (const auto* child : children) {
            names.push_back(child->name);
        }
        return names;
    };

    EXPECT_EQ(sortedNames(), Names{});
    addChild("Plain", {}, {});
    EXPECT_EQ(sortedNames(), Names{"Plain"});
    // すでに並んでいる子は、Hierarchy の順のまま返す。
    addChild("Tie", 0, {});
    addChild("Front", 5, {});
    EXPECT_EQ(sortedNames(), (Names{"Plain", "Tie", "Front"}));

    addChild("TextOverImage", 1, 3);
    addChild("Behind", -2, {});
    addChild("LateTie", {}, 3);
    EXPECT_EQ(sortedNames(), (Names{"Behind", "Plain", "Tie", "TextOverImage", "LateTie", "Front"}));
}
} /// @note namespace fbzz::tests
