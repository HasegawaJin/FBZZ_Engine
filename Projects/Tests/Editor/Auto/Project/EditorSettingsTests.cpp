/// @file    EditorSettingsTests.cpp
/// @brief   エディター設定の往復と、共有設定 / 個人状態の分離。
/// @author  Hasegawa Jin
/// @date    2026-09-10
///
/// 設定は 2 か所に分かれている。チームで揃えたい値は git 追跡下の
/// Assets/EditorConfig/editor_settings.toml、カメラ位置のように人ごとに違う値は
/// Library/EditorLocalState.toml (追跡外)。混ざると «開くたびに他人のカメラへ飛ぶ»
/// あるいは «全員の手元が常に差分» になる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Editor/Project/EditorSettings.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fbzz::tests {
namespace {

using editor::EditorSettings;

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void WriteFile(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
}

} // namespace

class EditorSettingsTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        testkit::EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        std::filesystem::create_directories(ConfigPath().parent_path());
    }

    std::filesystem::path ProjectRoot() const { return m_temp.Path(); }
    std::string ProjectRootUtf8() const { return ProjectRoot().generic_string(); }

    std::filesystem::path ConfigPath() const
    {
        return ProjectRoot() / "Assets" / "EditorConfig" / "editor_settings.toml";
    }
    std::string ConfigPathUtf8() const { return ConfigPath().generic_string(); }

    std::filesystem::path LocalStatePath() const
    {
        return ProjectRoot() / "Library" / "EditorLocalState.toml";
    }

private:
    testkit::TempDir m_temp{"editorsettings"};
};

/// @brief Loading a missing file keeps defaults.
TEST_F(EditorSettingsTest, LoadingAMissingFileKeepsDefaults)
{
    // 新規プロジェクトには設定が無い。既定値のまま素通りできること。
    EditorSettings settings;
    const bool showGridDefault = settings.sceneView.showGrid;

    settings.Load(ConfigPathUtf8(), ProjectRootUtf8());

    EXPECT_EQ(settings.sceneView.showGrid, showGridDefault);
}

/// @brief Rejects a corrupt file.
TEST_F(EditorSettingsTest, RejectsACorruptFile)
{
    WriteFile(ConfigPath(), "this is not = = toml [[[");

    EditorSettings settings;
    EXPECT_FALSE(settings.Load(ConfigPathUtf8(), ProjectRootUtf8()));
}

/// @brief Round-trips shared view settings.
TEST_F(EditorSettingsTest, RoundTripsSharedViewSettings)
{
    EditorSettings saved;
    saved.sceneView.showGrid       = false;
    saved.sceneView.showSkeleton   = true;
    saved.sceneView.showStats      = false;
    saved.sceneView.gridSize       = 2.5f;

    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    EditorSettings loaded;
    ASSERT_TRUE(loaded.Load(ConfigPathUtf8(), ProjectRootUtf8()));

    EXPECT_FALSE(loaded.sceneView.showGrid);
    EXPECT_TRUE(loaded.sceneView.showSkeleton);
    EXPECT_FALSE(loaded.sceneView.showStats);
    EXPECT_FLOAT_EQ(loaded.sceneView.gridSize, 2.5f);
}

/// @brief Round-trips the baked sweep toggle.
TEST_F(EditorSettingsTest, RoundTripsTheBakedSweepToggle)
{
    // 起動時の Library/Baked 掃除。既定は on で、off にしたら残ること。
    EditorSettings defaults;
    EXPECT_TRUE(defaults.general.sweepOrphanedBakedOnOpen);

    EditorSettings saved;
    saved.general.sweepOrphanedBakedOnOpen = false;
    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    EditorSettings loaded;
    ASSERT_TRUE(loaded.Load(ConfigPathUtf8(), ProjectRootUtf8()));
    EXPECT_FALSE(loaded.general.sweepOrphanedBakedOnOpen);
}

/// @brief Round-trips the hot reload toggle.
TEST_F(EditorSettingsTest, RoundTripsTheHotReloadToggle)
{
    EditorSettings saved;
    saved.general.hotReloadEnabled = false;
    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    EditorSettings loaded;
    ASSERT_TRUE(loaded.Load(ConfigPathUtf8(), ProjectRootUtf8()));
    EXPECT_FALSE(loaded.general.hotReloadEnabled);
}

/// @brief Round-trips the hot reload sound toggle.
TEST_F(EditorSettingsTest, RoundTripsTheHotReloadSoundToggle)
{
    EditorSettings saved;
    saved.general.hotReloadSound = false;
    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    EditorSettings loaded;
    ASSERT_TRUE(loaded.Load(ConfigPathUtf8(), ProjectRootUtf8()));
    EXPECT_FALSE(loaded.general.hotReloadSound);
}

/// @brief Keeps the camera out of the shared file.
TEST_F(EditorSettingsTest, KeepsTheCameraOutOfTheSharedFile)
{
    // カメラ位置は人ごとに違う。共有ファイルへ書くと全員の手元が常に差分になる。
    EditorSettings saved;
    saved.camera.lastPx = 123.5f;
    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    const std::string shared = ReadFile(ConfigPath());
    EXPECT_EQ(shared.find("123.5"), std::string::npos) << shared;
}

/// @brief Writes the camera to the local state file.
TEST_F(EditorSettingsTest, WritesTheCameraToTheLocalStateFile)
{
    EditorSettings saved;
    saved.camera.lastPx = 123.5f;
    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    ASSERT_TRUE(std::filesystem::exists(LocalStatePath()));
    EXPECT_NE(ReadFile(LocalStatePath()).find("123.5"), std::string::npos);
}

/// @brief Round-trips the camera through the local state file.
TEST_F(EditorSettingsTest, RoundTripsTheCameraThroughTheLocalStateFile)
{
    EditorSettings saved;
    saved.camera.lastPx      = 1.5f;
    saved.camera.lastPy      = 2.5f;
    saved.camera.speed       = 12.0f;
    saved.camera.orthographic = true;
    ASSERT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    EditorSettings loaded;
    loaded.Load(ConfigPathUtf8(), ProjectRootUtf8());

    EXPECT_FLOAT_EQ(loaded.camera.lastPx, 1.5f);
    EXPECT_FLOAT_EQ(loaded.camera.lastPy, 2.5f);
    EXPECT_FLOAT_EQ(loaded.camera.speed, 12.0f);
    EXPECT_TRUE(loaded.camera.orthographic);
}

/// @brief Local state wins over the shared file.
TEST_F(EditorSettingsTest, LocalStateWinsOverTheSharedFile)
{
    // 旧 editor_settings.toml に [camera] が残っていても、個人状態が勝つ。
    // これが逆だと «開くたびに他人のカメラ位置へ飛ぶ»。
    WriteFile(ConfigPath(), "[camera]\nspeed = 99.0\n");
    WriteFile(LocalStatePath(), "[camera]\nspeed = 7.0\n");

    EditorSettings loaded;
    loaded.Load(ConfigPathUtf8(), ProjectRootUtf8());

    EXPECT_FLOAT_EQ(loaded.camera.speed, 7.0f);
}

/// @brief A personal-state section left in the shared file is no longer read.
TEST_F(EditorSettingsTest, PersonalSectionsLeftInTheSharedFileAreNoLongerRead)
{
    // 個人状態のセクションは Library/EditorLocalState.toml だけが持つ。
    // 共有ファイルに残った旧形式は、Projects/DevTools/SettingsMigrate で個人状態のファイルへ移してから開く。
    WriteFile(ConfigPath(), "[camera]\nspeed = 99.0\n");

    EditorSettings loaded;
    loaded.Load(ConfigPathUtf8(), ProjectRootUtf8());

    EXPECT_FLOAT_EQ(loaded.camera.speed, EditorSettings{}.camera.speed);
}

/// @brief Unknown keys are ignored not fatal.
TEST_F(EditorSettingsTest, UnknownKeysAreIgnoredNotFatal)
{
    // 新しいエディターが書いた設定を古いエディターが読む場合。読める分だけ拾う。
    WriteFile(ConfigPath(),
              "[view]\nshow_grid = false\nsome_future_flag = true\n"
              "[a_whole_new_section]\nx = 1\n");

    EditorSettings loaded;
    ASSERT_TRUE(loaded.Load(ConfigPathUtf8(), ProjectRootUtf8()));
    EXPECT_FALSE(loaded.sceneView.showGrid);
}

/// @brief Missing keys keep their defaults.
TEST_F(EditorSettingsTest, MissingKeysKeepTheirDefaults)
{
    EditorSettings defaults;
    WriteFile(ConfigPath(), "[view]\nshow_grid = false\n");

    EditorSettings loaded;
    ASSERT_TRUE(loaded.Load(ConfigPathUtf8(), ProjectRootUtf8()));

    EXPECT_FALSE(loaded.sceneView.showGrid);
    EXPECT_EQ(loaded.sceneView.showSkeleton, defaults.sceneView.showSkeleton);
    EXPECT_EQ(loaded.general.hotReloadEnabled, defaults.general.hotReloadEnabled);
}

/// @brief Save creates the local state directory.
TEST_F(EditorSettingsTest, SaveCreatesTheLocalStateDirectory)
{
    // Library/ がまだ無い新規プロジェクトでも、個人状態を書けること。
    ASSERT_FALSE(std::filesystem::exists(LocalStatePath().parent_path()));

    EditorSettings saved;
    EXPECT_TRUE(saved.Save(ConfigPathUtf8(), ProjectRootUtf8()));

    EXPECT_TRUE(std::filesystem::exists(ConfigPath()));
    EXPECT_TRUE(std::filesystem::exists(LocalStatePath()));
}

/// @brief Survives an empty project root.
TEST_F(EditorSettingsTest, SurvivesAnEmptyProjectRoot)
{
    // プロジェクト未確定の段階でも落ちないこと (個人状態は素通りする)。
    EditorSettings settings;
    settings.Load(ConfigPathUtf8(), "");
    EXPECT_TRUE(settings.Save(ConfigPathUtf8(), ""));
}

} // namespace fbzz::tests
