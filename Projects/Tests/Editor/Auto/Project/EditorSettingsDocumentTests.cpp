/// @file    EditorSettingsDocumentTests.cpp
/// @brief   直接API用の設定ドキュメントと通常保存の境界を検証する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <fstream>

namespace fbzz::tests {
class EditorSettingsDocumentTest : public testkit::EditorFixture {};
/// @brief Memory round trip includes shared and local values without disk writes.
TEST_F(EditorSettingsDocumentTest, MemoryRoundTripIncludesSharedAndLocalValuesWithoutDiskWrites)
{
    editor::EditorSettings source;
    source.sceneView.showGrid = false;
    source.camera.lastPx = 125.5f;
    source.animationPreview.showGhost = true;
    source.console.collapse = true;
    source.hotkeys.overrides.push_back({"scene.save", 600, true, false, false});
    source.assetBrowser.panels.push_back({});
    source.assetBrowser.panels[0].currentFolder = File("Assets/Models").generic_string();
    source.sceneFile.lastPath = File("Assets/Test.scene").generic_string();
    const std::string root = ProjectRoot().generic_string();
    const std::string text = source.ToToml(root);
    editor::EditorSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(text, root));
    EXPECT_FALSE(loaded.sceneView.showGrid);
    EXPECT_FLOAT_EQ(loaded.camera.lastPx, 125.5f);
    EXPECT_TRUE(loaded.animationPreview.showGhost);
    EXPECT_TRUE(loaded.console.collapse);
    ASSERT_EQ(loaded.hotkeys.overrides.size(), 1u);
    EXPECT_EQ(loaded.hotkeys.overrides[0].name, "scene.save");
    EXPECT_EQ(loaded.sceneFile.lastPath, source.sceneFile.lastPath);
    ASSERT_EQ(loaded.assetBrowser.panels.size(), 1u);
    EXPECT_EQ(loaded.assetBrowser.panels[0].currentFolder, source.assetBrowser.panels[0].currentFolder);
    EXPECT_FALSE(std::filesystem::exists(File("Library/EditorLocalState.toml")));
    EXPECT_EQ(loaded.ToToml(root), text);
}
/// @brief Memory load never overlays personal state from disk.
TEST_F(EditorSettingsDocumentTest, MemoryLoadNeverOverlaysPersonalStateFromDisk)
{
    editor::EditorSettings disk;
    disk.camera.lastPx = 999.0f;
    const std::string root = ProjectRoot().generic_string();
    ASSERT_TRUE(disk.Save(File("Assets/editor_settings.toml").generic_string(), root));
    editor::EditorSettings source;
    source.camera.lastPx = 2.0f;
    editor::EditorSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(source.ToToml(root), root));
    EXPECT_FLOAT_EQ(loaded.camera.lastPx, 2.0f);
}
/// @brief Split serialization keeps personal values out of shared settings.
TEST_F(EditorSettingsDocumentTest, SplitSerializationKeepsPersonalValuesOutOfSharedSettings)
{
    editor::EditorSettings source;
    source.camera.lastPx = 125.5f;
    source.sceneView.showGrid = false;
    std::string shared, local;
    source.SerializeToml(shared, local, ProjectRoot().generic_string());
    EXPECT_EQ(shared.find("last_pos_x"), std::string::npos);
    EXPECT_NE(local.find("125.5"), std::string::npos);
    EXPECT_NE(shared.find("show_grid = false"), std::string::npos);
}
} /// @note namespace fbzz::tests
