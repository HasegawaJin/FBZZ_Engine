/// @file    EditorSettingsRoundTripTests.cpp
/// @brief   EditorSettings の Reflect による読み書きが、値・キー名・保存先ごとの構造を保つことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <toml++/toml.hpp>
#include <string>

namespace fbzz::tests {
namespace {

using editor::EditorSettings;
using EditorSettingsRoundTripTest = testkit::EngineFixture;

/// @brief 既定値以外を共有・個人の両方のセクションへ入れた設定を作る。
EditorSettings MakeDistinctSettings()
{
    EditorSettings s;
    s.language = "en";
    s.editorUiScale = 1.5f;
    s.showGrid = false;
    s.showVFXGizmos = true;
    s.showFlowFields = false;
    s.hiddenSceneIcons = { "Light", "Camera" };
    s.snapEnabled = true;
    s.snapRot = 30.0f;
    s.gizmoMode = 2;
    s.playFocusMode = 2;
    s.hotReloadSound = false;
    s.mapActiveTool = 1;
    s.terrainBrushRadius = 9.5f;
    s.terrainPaintLayer = 4000000000u;
    s.hotkeyOverrides = { { "scene.save", 600, true, false, true }, { "scene.open", 601, false, true, false } };
    s.defaultImportOptions.unitScaleMultiplier = 2.0f;
    s.defaultImportOptions.generateTangents = !s.defaultImportOptions.generateTangents;
    s.autoSaveIntervalSec = 90;
    s.showColliders = true;
    s.navMeshDrawDistance = 33.0f;
    s.build.productName = "RoundTripGame";
    s.build.scenes = { { "Assets/Scenes/A.scene", true }, { "Assets/Scenes/B.scene", false } };

    s.cameraSpeed = 8.0f;
    s.cameraLastPx = 125.5f;
    s.cameraBookmarks[2].valid = true;
    s.cameraBookmarks[2].px = 3.0f;
    s.cameraBookmarks[2].rw = 0.5f;
    s.consoleCollapse = true;
    s.consoleDetailRatio = 0.5f;
    s.animPreviewShowGhost = true;
    s.animPreviewSpeed = 2.0f;
    s.panelVisibility = { { "Console", false }, { "Hierarchy", true } };
    s.inspectorSectionState = { { 0xDEADBEEFu, true }, { 7u, false } };
    s.assetBrowserPanels.resize(2);
    s.assetBrowserPanels[1].iconSize = 120.0f;
    s.assetBrowserPanels[1].typeFilterMask = 0x80000001u;
    s.assetBrowserPanels[1].searchAllFolders = true;
    s.assetBrowserBookmarks = { "Assets/Models" };
    s.assetBrowserFolderColors = { { "Assets/Models", 0xFF8040C0u } };
    s.assetBrowserRecentFolderColors = { 0xFF8040C0u, 0xFF000001u };
    s.scriptProfilerRange = 60;
    s.scriptProfilerNameFilter = "Update";
    s.fluidEditorView.zoom = 2.5f;
    s.fluidEditorView.quality = 1;
    s.sfxAutoPreview = false;
    return s;
}

} // namespace

/// @brief 書き、読み、再び書くと同じ本文になり、主要な値も同じになる。
TEST_F(EditorSettingsRoundTripTest, WriteReadWriteKeepsEveryValue)
{
    const EditorSettings source = MakeDistinctSettings();
    const std::string first = source.ToToml();

    EditorSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(first));
    EXPECT_EQ(loaded.ToToml(), first);

    EXPECT_EQ(loaded.language, "en");
    EXPECT_FALSE(loaded.showGrid);
    EXPECT_TRUE(loaded.showVFXGizmos);
    EXPECT_FALSE(loaded.showFlowFields);
    EXPECT_EQ(loaded.hiddenSceneIcons, source.hiddenSceneIcons);
    EXPECT_EQ(loaded.terrainPaintLayer, 4000000000u);
    ASSERT_EQ(loaded.hotkeyOverrides.size(), 2u);
    EXPECT_EQ(loaded.hotkeyOverrides[1].name, "scene.open");
    EXPECT_TRUE(loaded.hotkeyOverrides[0].alt);
    EXPECT_EQ(loaded.build.productName, "RoundTripGame");
    ASSERT_EQ(loaded.build.scenes.size(), 2u);
    EXPECT_FALSE(loaded.build.scenes[1].enabled);
    EXPECT_FLOAT_EQ(loaded.cameraLastPx, 125.5f);
    EXPECT_TRUE(loaded.cameraBookmarks[2].valid);
    EXPECT_FLOAT_EQ(loaded.cameraBookmarks[2].rw, 0.5f);
    EXPECT_FALSE(loaded.cameraBookmarks[3].valid);
    EXPECT_TRUE(loaded.consoleCollapse);
    EXPECT_FLOAT_EQ(loaded.animPreviewSpeed, 2.0f);
    ASSERT_EQ(loaded.panelVisibility.size(), 2u);
    EXPECT_EQ(loaded.panelVisibility[0].first, "Console");
    EXPECT_FALSE(loaded.panelVisibility[0].second);
    ASSERT_EQ(loaded.inspectorSectionState.size(), 2u);
    EXPECT_EQ(loaded.inspectorSectionState[0].first, 0xDEADBEEFu);
    ASSERT_EQ(loaded.assetBrowserPanels.size(), 2u);
    EXPECT_EQ(loaded.assetBrowserPanels[1].typeFilterMask, 0x80000001u);
    ASSERT_EQ(loaded.assetBrowserFolderColors.size(), 1u);
    EXPECT_EQ(loaded.assetBrowserFolderColors[0].second, 0xFF8040C0u);
    EXPECT_EQ(loaded.assetBrowserRecentFolderColors, source.assetBrowserRecentFolderColors);
    EXPECT_EQ(loaded.scriptProfilerNameFilter, "Update");
    EXPECT_FLOAT_EQ(loaded.fluidEditorView.zoom, 2.5f);
    EXPECT_FALSE(loaded.sfxAutoPreview);
}

/// @brief 保存先ごとの構造とキー名が従来のままである (共有 / 個人状態の分離、IM_COL32 の整数表現)。
TEST_F(EditorSettingsRoundTripTest, SharedAndLocalSectionsKeepTheirFileStructure)
{
    std::string shared;
    std::string local;
    MakeDistinctSettings().SerializeToml(shared, local);
    auto sharedParsed = toml::parse(shared);
    auto localParsed = toml::parse(local);
    ASSERT_TRUE(sharedParsed);
    ASSERT_TRUE(localParsed);
    const toml::table& s = sharedParsed.table();
    const toml::table& l = localParsed.table();

    EXPECT_NE(s["view"]["show_grid"].as_boolean(), nullptr);
    EXPECT_NE(s["snap"]["pos"].as_floating_point(), nullptr);
    EXPECT_NE(s["gizmo"]["mode"].as_integer(), nullptr);
    ASSERT_NE(s["hotkeys"]["overrides"].as_array(), nullptr);
    EXPECT_NE(s["hotkeys"]["overrides"].as_array()->front().as_table(), nullptr);
    ASSERT_NE(s["build"]["scenes"].as_array(), nullptr);
    EXPECT_EQ(s["build"]["scenes"].as_array()->size(), 2u);
    EXPECT_EQ(s["terrain_tool"]["paint_layer"].value_or<int64_t>(0), 4000000000);
    EXPECT_EQ(s.get("camera"), nullptr);
    EXPECT_EQ(s.get("asset_browser"), nullptr);

    EXPECT_NE(l["camera"]["speed"].as_floating_point(), nullptr);
    ASSERT_NE(l["camera_bookmarks"].as_array(), nullptr);
    EXPECT_EQ(l["camera_bookmarks"].as_array()->size(), 9u);
    ASSERT_NE(l["asset_browser"]["panels"].as_array(), nullptr);
    EXPECT_EQ(l["asset_browser"]["panels"].as_array()->size(), 2u);
    EXPECT_EQ(l["asset_browser"]["folder_colors"][0]["color"].value_or<int64_t>(0), 0xFF8040C0);
    EXPECT_EQ(l["inspector_sections"]["states"][0]["k"].value_or<int64_t>(0), 0xDEADBEEF);
    EXPECT_NE(l["fluid_editor_state"]["view"]["zoom"].as_floating_point(), nullptr);
    EXPECT_EQ(l["sfx_editor"]["auto_preview"].value_or(true), false);
    EXPECT_EQ(l.get("view"), nullptr);
}

/// @brief 範囲外の値は読み込みで丸めるか既定値へ戻し、往復後は安定する。
TEST_F(EditorSettingsRoundTripTest, OutOfRangeValuesAreSanitizedOnLoad)
{
    EditorSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(
        "[console]\ndetail_ratio = 5.0\n"
        "[animation_preview]\nspeed = 100.0\nfov = 1.0\nlabel_mode = 9\n"
        "[profiler]\nscript_range = 9999\n"
        "[fluid_editor_state.view]\nzoom = 0.0\nquality = 7\n"
        "[hotkeys]\noverrides = [{ name = '', key = 1 }, { name = 'x', key = 2 }]\n"));
    EXPECT_FLOAT_EQ(loaded.consoleDetailRatio, 0.80f);
    EXPECT_FLOAT_EQ(loaded.animPreviewSpeed, 4.0f);
    EXPECT_FLOAT_EQ(loaded.animPreviewFov, 12.0f);
    EXPECT_EQ(loaded.animPreviewLabelMode, 2);
    EXPECT_EQ(loaded.scriptProfilerRange, 240);
    EXPECT_FLOAT_EQ(loaded.fluidEditorView.zoom, 1.0f);
    EXPECT_EQ(loaded.fluidEditorView.quality, 0);
    ASSERT_EQ(loaded.hotkeyOverrides.size(), 1u);
    EXPECT_EQ(loaded.hotkeyOverrides[0].name, "x");

    const std::string first = loaded.ToToml();
    EditorSettings again;
    ASSERT_TRUE(again.LoadFromToml(first));
    EXPECT_EQ(again.ToToml(), first);
}

/// @brief 旧形式 (show_flow_fields の引き継ぎ・asset_browser 直下のスカラー・type_filter) は読まない。移行は SettingsMigrate が行う。
TEST_F(EditorSettingsRoundTripTest, LegacyFormsAreNoLongerRead)
{
    EditorSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(
        "[view]\nshow_vfx_gizmos = true\n"
        "[asset_browser]\nicon_size = 200.0\ntype_filter = 3\n"));
    EXPECT_TRUE(loaded.showVFXGizmos);
    EXPECT_FALSE(loaded.showFlowFields);
    ASSERT_EQ(loaded.assetBrowserPanels.size(), 1u);
    EXPECT_FLOAT_EQ(loaded.assetBrowserPanels[0].iconSize, EditorSettings::AssetBrowserPanelState{}.iconSize);
    EXPECT_EQ(loaded.assetBrowserPanels[0].typeFilterMask, 0u);
}

/// @brief 欠けたキーは既定値のまま、[build] の無いファイルはシーン一覧を現在値のまま残す。
TEST_F(EditorSettingsRoundTripTest, MissingKeysKeepDefaultsAndBuildScenes)
{
    EditorSettings loaded;
    loaded.build.scenes = { { "Assets/Scenes/Keep.scene", true } };
    ASSERT_TRUE(loaded.LoadFromToml("[game_view]\naspect = 4\n"));
    EXPECT_EQ(loaded.gameViewportAspect, 4);
    EXPECT_EQ(loaded.playFocusMode, EditorSettings{}.playFocusMode);
    ASSERT_EQ(loaded.build.scenes.size(), 1u);
}

} // namespace fbzz::tests
