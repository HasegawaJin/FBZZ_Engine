/// @file    ProjectSettingsRoundTripTests.cpp
/// @brief   ProjectSettings の Reflect による読み書きが、値・キー名・ファイル上の構造を保つことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <toml++/toml.hpp>
#include <string>

namespace fbzz::tests {
namespace {

using ProjectSettingsRoundTripTest = testkit::EngineFixture;

/// @brief 既定値以外を全セクションへ入れた設定を作る。
ProjectSettings MakeDistinctSettings()
{
    ProjectSettings settings = ProjectSettings::Default();
    settings.game.project.name = "RoundTrip";
    settings.game.project.defaultScene = "Assets/Scenes/A.scene";
    settings.game.runtime.startScene = "Assets/Scenes/B.scene";
    settings.game.tags = { "Untagged", "Enemy", "Boss" };
    settings.game.layerNames[7] = "Hazard";
    settings.physics.hz = 120;
    settings.physics.substeps = 4;
    settings.physics.gravity = { 1.0f, -3.5f, 0.25f };
    settings.physics.collisionMatrix.Set(3, 5, false);
    settings.physics.collisionMatrix.Set(9, 9, false);
    settings.render.plan.pipeline = renderer::RenderingPipeline::DeferredPlus;
    settings.render.modeRequest = { renderer::RenderMode::PATH_TRACING, renderer::PathTracingProfile::GAME, true, false, true };
    settings.render.plan.viewMode = renderer::ViewMode::Unlit;
    settings.render.shadow.enabled = false;
    settings.render.shadow.mapResolution = 4096;
    settings.render.shadow.pcfRadius = 3;
    settings.render.shadow.cascadeCount = 3;
    settings.render.shadow.autoFitDistance = 77.5f;
    settings.render.shadow.pcssEnabled = true;
    settings.render.geometry.drawMode = renderer::GeometryDrawMode::MESH_SHADER;
    settings.render.clustered.manyLightSamples = 16;
    settings.render.graph.schedulePolicy = renderer::RenderGraphSchedulePolicy::MinimizeLifetimes;
    settings.render.graph.passOverrides = { { "DeferredLighting", false, true, { "SceneDepth" } },
                                      { "Bloom", true, false, {} } };
    settings.render.particles.budget = 1234;
    settings.render.selection.outlineWidth = 3.5f;
    settings.render.selection.outlineColor[1] = 0.5f;
    settings.debugView.showColliders = true;
    settings.audio.masterVolume = 0.75f;
    settings.audio.voiceLimit = 32;
    settings.audio.buses = { { "Master", "", 1.0f, 1.0f, false }, { "Music", "Master", 0.5f, 0.25f, true } };
    settings.screen.width = 1280;
    settings.screen.height = 720;
    settings.app.targetFps = 144;
    settings.window.title = "Round Trip";
    settings.window.fullscreen = true;
    settings.cursor.hardwareCursor = false;
    settings.cursor.shapes[1].path = "Assets/Cursors/Hand.png";
    settings.cursor.shapes[1].hotspotX = 4.0f;
    settings.cursor.shapes[1].hotspotY = 6.0f;
    settings.ui.defaultFontPath = "Assets/Fonts/Other";
    return settings;
}

} // namespace

/// @brief 読み戻した値で再び書き出した本文が元の本文と一致し、主要な値も同じになる。
TEST_F(ProjectSettingsRoundTripTest, WriteReadWriteKeepsEveryValue)
{
    const ProjectSettings source = MakeDistinctSettings();
    const std::string first = source.ToToml();

    ProjectSettings restored;
    ASSERT_TRUE(restored.LoadFromToml(first));
    EXPECT_EQ(restored.ToToml(), first);

    EXPECT_EQ(restored.game.tags, source.game.tags);
    EXPECT_EQ(restored.game.layerNames[7], "Hazard");
    EXPECT_EQ(restored.physics.hz, 120);
    EXPECT_FLOAT_EQ(restored.physics.gravity.y, -3.5f);
    EXPECT_FALSE(restored.physics.collisionMatrix.CanCollide(3, 5));
    EXPECT_FALSE(restored.physics.collisionMatrix.CanCollide(5, 3));
    EXPECT_FALSE(restored.physics.collisionMatrix.CanCollide(9, 9));
    EXPECT_TRUE(restored.physics.collisionMatrix.CanCollide(1, 2));
    EXPECT_EQ(restored.render.plan.pipeline, renderer::RenderingPipeline::DeferredPlus);
    EXPECT_EQ(restored.render.modeRequest.mode, renderer::RenderMode::PATH_TRACING);
    EXPECT_EQ(restored.render.modeRequest.pathProfile, renderer::PathTracingProfile::GAME);
    EXPECT_TRUE(restored.render.modeRequest.rayShadow);
    EXPECT_FALSE(restored.render.modeRequest.rayReflection);
    EXPECT_TRUE(restored.render.modeRequest.rayDiffuseGi);
    EXPECT_EQ(restored.render.plan.viewMode, renderer::ViewMode::Unlit);
    EXPECT_EQ(restored.render.shadow.mapResolution, 4096u);
    EXPECT_EQ(restored.render.geometry.drawMode, renderer::GeometryDrawMode::MESH_SHADER);
    EXPECT_EQ(restored.render.graph.schedulePolicy, renderer::RenderGraphSchedulePolicy::MinimizeLifetimes);
    ASSERT_EQ(restored.render.graph.passOverrides.size(), 2u);
    EXPECT_EQ(restored.render.graph.passOverrides[0].name, "DeferredLighting");
    EXPECT_FALSE(restored.render.graph.passOverrides[0].enabled);
    EXPECT_EQ(restored.render.graph.passOverrides[0].extraReads, std::vector<std::string>{ "SceneDepth" });
    EXPECT_FALSE(restored.render.graph.passOverrides[1].allowCulling);
    EXPECT_TRUE(restored.debugView.showColliders);
    EXPECT_FLOAT_EQ(restored.render.selection.outlineColor[1], 0.5f);
    ASSERT_EQ(restored.audio.buses.size(), 2u);
    EXPECT_EQ(restored.audio.buses[1].name, "Music");
    EXPECT_EQ(restored.audio.buses[1].parent, "Master");
    EXPECT_FLOAT_EQ(restored.audio.buses[1].volume, 0.5f);
    EXPECT_FLOAT_EQ(restored.audio.buses[1].lowPassCutoff, 0.25f);
    EXPECT_TRUE(restored.audio.buses[1].reverb);
    EXPECT_EQ(restored.window.title, "Round Trip");
    EXPECT_TRUE(restored.window.fullscreen);
    EXPECT_FALSE(restored.cursor.hardwareCursor);
    EXPECT_EQ(restored.cursor.shapes[1].path, "Assets/Cursors/Hand.png");
    EXPECT_FLOAT_EQ(restored.cursor.shapes[1].hotspotX, 4.0f);
    EXPECT_FLOAT_EQ(restored.cursor.shapes[1].hotspotY, 6.0f);
    EXPECT_EQ(restored.ui.defaultFontPath, "Assets/Fonts/Other");
}

/// @brief 起動時にアセット索引なしで使う画像パスと表示設定が同じキーで往復する。
TEST_F(ProjectSettingsRoundTripTest, SplashSettingsSurviveRoundTrip)
{
    ProjectSettings settings;
    ASSERT_TRUE(settings.LoadFromToml(
        "[splash]\nenabled = false\nbackground_color = '#1234af'\n"
        "background_image = 'Assets/Art/Backdrop.jpg'\nlogo = 'Assets/Art/Logo.png'\n"
        "show_engine_logo = true\nindicator = 'bar'\nminimum_duration = 1.5\nfade_duration = 0.125\n"));
    ProjectSettings restored;
    ASSERT_TRUE(restored.LoadFromToml(settings.ToToml()));
    EXPECT_FALSE(restored.splash.enabled);
    EXPECT_EQ(restored.splash.backgroundColor, "#1234af");
    EXPECT_EQ(restored.splash.BackgroundRgb(), 0x1234afu);
    EXPECT_EQ(restored.splash.backgroundImage, "Assets/Art/Backdrop.jpg");
    EXPECT_EQ(restored.splash.logo, "Assets/Art/Logo.png");
    EXPECT_TRUE(restored.splash.showEngineLogo);
    EXPECT_EQ(restored.splash.indicator, core::SplashIndicator::BAR);
    EXPECT_FLOAT_EQ(restored.splash.minimumDuration, 1.5f);
    EXPECT_FLOAT_EQ(restored.splash.fadeDuration, 0.125f);
    ASSERT_TRUE(restored.LoadFromToml("[splash]\nindicator = 'none'\n"));
    EXPECT_EQ(restored.splash.indicator, core::SplashIndicator::NONE);
    EXPECT_TRUE(restored.splash.logo.empty());
    EXPECT_TRUE(restored.splash.enabled);
}

/// @brief 旧形式でも待ち時間を増やさず、不正な画像パスや数値を起動処理に渡さない。
TEST_F(ProjectSettingsRoundTripTest, SplashSettingsRejectInvalidValues)
{
    ProjectSettings settings;
    ASSERT_TRUE(settings.LoadFromToml("[window]\ntitle = 'Game'\n"));
    EXPECT_TRUE(settings.splash.enabled);
    EXPECT_FLOAT_EQ(settings.splash.minimumDuration, 0.0f);
    EXPECT_EQ(settings.splash.indicator, core::SplashIndicator::SPINNER);
    ASSERT_TRUE(settings.LoadFromToml(
        "[splash]\nbackground_color = '#00000g'\nbackground_image = 'Assets/../outside.png'\n"
        "logo = 'C:/outside.png'\nindicator = 'unknown'\nminimum_duration = -1.0\nfade_duration = nan\n"));
    EXPECT_EQ(settings.splash.backgroundColor, "#0B0E13");
    EXPECT_TRUE(settings.splash.backgroundImage.empty());
    EXPECT_TRUE(settings.splash.logo.empty());
    EXPECT_EQ(settings.splash.indicator, core::SplashIndicator::SPINNER);
    EXPECT_FLOAT_EQ(settings.splash.minimumDuration, 0.0f);
    EXPECT_FLOAT_EQ(settings.splash.fadeDuration, 0.25f);
}

/// @brief エディターで指定した値も保存時に検査し、Windows のパスを正しく判定する。
TEST_F(ProjectSettingsRoundTripTest, SplashSettingsSanitizeBeforeWriting)
{
    ProjectSettings settings;
    settings.splash.minimumDuration = 1000.0f;
    settings.splash.fadeDuration = 1000.0f;
    settings.splash.backgroundImage = R"(Assets\..\Hidden.png)";
    settings.splash.logo = R"(Assets\Textures\ロゴ.PNG)";
    settings.splash.backgroundColor = "#fff";
    EXPECT_EQ(settings.splash.BackgroundRgb(), 0x0B0E13u);
    EXPECT_FALSE(core::SplashSettings::IsValidImagePath("Assets/Textures/Logo.png.meta"));
    EXPECT_FALSE(core::SplashSettings::IsValidImagePath("Temp/Logo.png"));

    auto parsed = toml::parse(settings.ToToml());
    ASSERT_TRUE(parsed);
    const auto section = parsed.table()["splash"];
    EXPECT_EQ(section["background_color"].value_or(std::string{}), "#0B0E13");
    EXPECT_EQ(section["logo"].value_or(std::string{}), settings.splash.logo);
    EXPECT_EQ(section["background_image"].value_or(std::string("missing")), "");
    EXPECT_FLOAT_EQ(section["minimum_duration"].value_or(0.0f), core::SplashSettings::MAX_MINIMUM_DURATION);
    EXPECT_FLOAT_EQ(section["fade_duration"].value_or(0.0f), core::SplashSettings::MAX_FADE_DURATION);
}

/// @brief 既定値の設定も往復で変わらない。
TEST_F(ProjectSettingsRoundTripTest, DefaultSettingsAreStable)
{
    const std::string first = ProjectSettings::Default().ToToml();
    ProjectSettings restored;
    ASSERT_TRUE(restored.LoadFromToml(first));
    EXPECT_EQ(restored.ToToml(), first);
}

/// @brief 既存のプロジェクトファイルが読める: キー名・テーブルの入れ子・値の型が従来のままである。
TEST_F(ProjectSettingsRoundTripTest, FileStructureMatchesExistingProjectFiles)
{
    auto parsed = toml::parse(MakeDistinctSettings().ToToml());
    ASSERT_TRUE(parsed);
    const toml::table& root = parsed.table();

    EXPECT_EQ(root["project"]["default_scene"].value_or(std::string{}), "Assets/Scenes/A.scene");
    EXPECT_EQ(root["runtime"]["start_scene"].value_or(std::string{}), "Assets/Scenes/B.scene");
    ASSERT_NE(root["tags"]["list"].as_array(), nullptr);
    ASSERT_NE(root["layers"]["names"].as_array(), nullptr);
    EXPECT_EQ(root["layers"]["names"].as_array()->size(), 32u);

    EXPECT_NE(root["physics"]["hz"].as_integer(), nullptr);
    ASSERT_NE(root["physics"]["gravity"].as_array(), nullptr);
    EXPECT_EQ(root["physics"]["gravity"].as_array()->size(), 3u);
    const toml::array* ignore = root["physics"]["ignoreCollisions"].as_array();
    ASSERT_NE(ignore, nullptr);
    ASSERT_GE(ignore->size(), 1u);
    const toml::array* firstPair = ignore->front().as_array();
    ASSERT_NE(firstPair, nullptr);
    EXPECT_EQ(firstPair->size(), 2u);
    EXPECT_NE(firstPair->front().as_integer(), nullptr);

    EXPECT_EQ(root["render"]["pipeline"].value_or(std::string{}), "Deferred+");
    EXPECT_EQ(root["render"]["mode"].value_or(std::string{}), "PathTracing");
    EXPECT_EQ(root["render"]["pathProfile"].value_or(std::string{}), "Game");
    EXPECT_EQ(root["render"]["geometryMode"].value_or(std::string{}), "mesh");
    EXPECT_EQ(root["render"]["schedulePolicy"].value_or(std::string{}), "MinimizeLifetimes");
    EXPECT_NE(root["render"]["rayShadow"].as_boolean(), nullptr);
    EXPECT_NE(root["render"]["viewMode"].as_integer(), nullptr);
    EXPECT_NE(root["render"]["shadowResolution"].as_integer(), nullptr);
    EXPECT_NE(root["render"]["shadowAutoFitDistance"].as_floating_point(), nullptr);
    EXPECT_NE(root["render"]["hybrid"].as_table(), nullptr);
    EXPECT_NE(root["render"]["showColliders"].as_boolean(), nullptr);
    EXPECT_EQ(root["render"]["outlineColor"].as_array()->size(), 4u);
    const toml::array* overrides = root["render"]["passOverride"].as_array();
    ASSERT_NE(overrides, nullptr);
    ASSERT_EQ(overrides->size(), 2u);
    EXPECT_NE(overrides->front().as_table(), nullptr);
    EXPECT_NE(root["render"]["pipelineAsset"].as_string(), nullptr);

    EXPECT_NE(root["audio"]["masterVolume"].as_floating_point(), nullptr);
    const toml::array* buses = root["audio"]["bus"].as_array();
    ASSERT_NE(buses, nullptr);
    ASSERT_EQ(buses->size(), 2u);
    EXPECT_EQ((*buses)[1].as_table()->get("name")->value_or(std::string{}), "Music");

    EXPECT_NE(root["screen"]["width"].as_integer(), nullptr);
    EXPECT_NE(root["app"]["targetFps"].as_integer(), nullptr);
    EXPECT_EQ(root["app"]["renderer"].value_or(std::string{}), "dx12");
    EXPECT_NE(root["window"]["fullscreen"].as_boolean(), nullptr);
    EXPECT_NE(root["cursor"]["hardware"].as_boolean(), nullptr);
    const toml::table* shapes = root["cursor"]["shapes"].as_table();
    ASSERT_NE(shapes, nullptr);
    const toml::table* hand = (*shapes)[core::ToString(static_cast<core::CursorShape>(1))].as_table();
    ASSERT_NE(hand, nullptr);
    EXPECT_EQ((*hand)["image"].value_or(std::string{}), "Assets/Cursors/Hand.png");
    ASSERT_NE((*hand)["hotspot"].as_array(), nullptr);
    EXPECT_EQ((*hand)["hotspot"].as_array()->size(), 2u);
    EXPECT_EQ(root["ui"]["default_font"].value_or(std::string{}), "Assets/Fonts/Other");
}

/// @brief 範囲外の値は読み込みで丸められ、往復後は丸めた値で安定する。
TEST_F(ProjectSettingsRoundTripTest, OutOfRangeValuesAreClampedOnLoad)
{
    ProjectSettings settings;
    ASSERT_TRUE(settings.LoadFromToml(
        "[physics]\nhz = 5000\nsubsteps = 0\n"
        "[render]\nmanyLightSamples = 99\n"
        "[audio]\nmasterVolume = 3.0\nvoiceLimit = 1\n"
        "[[audio.bus]]\nname = 'Master'\nvolume = 7.0\n"
        "[[audio.bus]]\nname = ''\n"
        "[screen]\nwidth = 0\nheight = -4\n"
        "[app]\ntargetFps = -1\n"
        "[window]\nwidth = 0\nheight = 0\n"));
    EXPECT_EQ(settings.physics.hz, 1000);
    EXPECT_EQ(settings.physics.substeps, 1);
    EXPECT_EQ(settings.render.clustered.manyLightSamples, 32);
    EXPECT_FLOAT_EQ(settings.audio.masterVolume, 1.0f);
    EXPECT_EQ(settings.audio.voiceLimit, 4);
    ASSERT_EQ(settings.audio.buses.size(), 1u);
    EXPECT_FLOAT_EQ(settings.audio.buses[0].volume, 1.0f);
    EXPECT_EQ(settings.screen.width, 1);
    EXPECT_EQ(settings.screen.height, 1);
    EXPECT_EQ(settings.app.targetFps, 0);
    EXPECT_EQ(settings.window.width, 1);
    EXPECT_EQ(settings.window.height, 1);

    const std::string first = settings.ToToml();
    ProjectSettings again;
    ASSERT_TRUE(again.LoadFromToml(first));
    EXPECT_EQ(again.ToToml(), first);
}

/// @brief 欠けたセクション・キーは既定値のまま、バスが空なら既定のバス構成になる。
TEST_F(ProjectSettingsRoundTripTest, MissingKeysKeepDefaults)
{
    ProjectSettings settings;
    ASSERT_TRUE(settings.LoadFromToml("[audio]\nmasterVolume = 0.5\n"));
    EXPECT_FLOAT_EQ(settings.audio.masterVolume, 0.5f);
    EXPECT_EQ(settings.audio.buses.size(), audio::DefaultBusLayout().size());
    EXPECT_EQ(settings.physics.hz, 60);
    EXPECT_EQ(settings.window.title, "FBZZ Game");

    ProjectSettings custom;
    custom.audio.buses = { { "Master", "", 1.0f, 1.0f, false }, { "Only", "Master", 1.0f, 1.0f, false } };
    ASSERT_TRUE(custom.LoadFromToml("[screen]\nwidth = 800\n"));
    EXPECT_EQ(custom.audio.buses.size(), 2u);
}

/// @brief 旧キー (bgmVolume / seVolume・cursor の lock_mode / visible) は読まれない。移行は SettingsMigrate が行う。
TEST_F(ProjectSettingsRoundTripTest, LegacyKeysAreNoLongerRead)
{
    ProjectSettings settings;
    ASSERT_TRUE(settings.LoadFromToml("[audio]\nbgmVolume = 0.1\nseVolume = 0.2\n[cursor]\nlock_mode = 'Locked'\nvisible = false\n"));
    for (const audio::BusDesc& desc : settings.audio.buses) {
        EXPECT_FLOAT_EQ(desc.volume, 1.0f) << desc.name;
    }
    const std::string text = settings.ToToml();
    EXPECT_EQ(text.find("bgmVolume"), std::string::npos);
    EXPECT_EQ(text.find("lock_mode"), std::string::npos);
}

/// @brief [render] の pipeline は旧来の綴り (小文字・記号) も読み込める。未知の名前は読み込み前の Forward のまま残る。
TEST_F(ProjectSettingsRoundTripTest, PipelineAcceptsLegacySpellings)
{
    struct Case {
        const char* text;
        renderer::RenderingPipeline expected;
    };
    const Case cases[] = {
        {"forward_plus", renderer::RenderingPipeline::ForwardPlus},
        {"deferred+", renderer::RenderingPipeline::DeferredPlus},
        {"Deferred", renderer::RenderingPipeline::Deferred},
        {"unknown", renderer::RenderingPipeline::Forward},
    };
    for (const Case& entry : cases) {
        ProjectSettings loaded;
        ASSERT_TRUE(loaded.LoadFromToml(std::string("[render]\npipeline = \"") + entry.text + "\"\n")) << entry.text;
        EXPECT_EQ(loaded.render.plan.pipeline, entry.expected) << entry.text;
    }
}

} // namespace fbzz::tests
