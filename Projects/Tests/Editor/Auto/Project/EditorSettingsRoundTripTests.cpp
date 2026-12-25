/// @file    EditorSettingsRoundTripTests.cpp
/// @brief   EditorSettings の Reflect による読み書きが、値・キー名・保存先ごとの構造を保つことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/Project/EditorSettingsSections.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <initializer_list>
#include <sstream>
#include <string>
#include <utility>

namespace fbzz::tests {
namespace {

using editor::EditorSettings;
using EditorSettingsRoundTripTest = testkit::EngineFixture;

/// @brief 既定値以外を共有・個人の両方のセクションへ入れた設定を作る。
EditorSettings MakeDistinctSettings()
{
    EditorSettings s;
    s.ui.language = "en";
    s.ui.scale = 1.5f;
    s.sceneView.showGrid = false;
    s.sceneView.showVFXGizmos = true;
    s.sceneView.showFlowFields = false;
    s.sceneView.hiddenSceneIcons = { "Light", "Camera" };
    s.snap.enabled = true;
    s.snap.rot = 30.0f;
    s.gizmo.mode = 2;
    s.gameView.playFocusMode = 2;
    s.general.hotReloadSound = false;
    s.mapMode.activeTool = 1;
    s.terrainTool.brushRadius = 9.5f;
    s.terrainTool.paintLayer = 4000000000u;
    s.hotkeys.overrides = { { "scene.save", 600, true, false, true }, { "scene.open", 601, false, true, false } };
    s.defaultImportOptions.unitScaleMultiplier = 2.0f;
    s.defaultImportOptions.generateTangents = !s.defaultImportOptions.generateTangents;
    s.autosave.intervalSec = 90;
    s.debugOverlay.showColliders = true;
    s.debugOverlay.showWheelColliders = true;
    s.debugOverlay.showContacts = true;
    s.debugOverlay.colliderFilter.sleepingBodies = false;
    s.debugOverlay.colliderFilter.terrain = false;
    s.debugOverlay.colliderFilter.selectedOnly = true;
    s.debugOverlay.navMeshDrawDistance = 33.0f;
    s.build.productName = "RoundTripGame";
    s.build.packageLayout = "structured";
    s.build.generateBuildReport = false;
    s.build.scenes = { { "Assets/Scenes/A.scene", true }, { "Assets/Scenes/B.scene", false } };

    s.camera.speed = 8.0f;
    s.camera.lastPx = 125.5f;
    s.camera.bookmarks[2].valid = true;
    s.camera.bookmarks[2].px = 3.0f;
    s.camera.bookmarks[2].rw = 0.5f;
    s.console.collapse = true;
    s.console.detailRatio = 0.5f;
    s.animationPreview.showGhost = true;
    s.animationPreview.speed = 2.0f;
    s.panelState.visibility = { { "Console", false }, { "Hierarchy", true } };
    s.panelState.inspectorSections = { { 0xDEADBEEFu, true }, { 7u, false } };
    s.assetBrowser.panels.resize(2);
    s.assetBrowser.panels[1].iconSize = 120.0f;
    s.assetBrowser.panels[1].typeFilterMask = 0x80000001u;
    s.assetBrowser.panels[1].searchAllFolders = true;
    s.assetBrowser.bookmarks = { "Assets/Models" };
    s.assetBrowser.folderColors = { { "Assets/Models", 0xFF8040C0u } };
    s.assetBrowser.recentFolderColors = { 0xFF8040C0u, 0xFF000001u };
    s.profiler.scriptRange = 60;
    s.profiler.scriptNameFilter = "Update";
    s.fluidEditor.view.zoom = 2.5f;
    s.fluidEditor.view.quality = 1;
    s.sfxEditor.autoPreview = false;
    return s;
}

/// @brief 構造体 1 つの Reflect を TOML 本文へ書き出す。
/// @param[in,out] section 書き出す構造体。
/// @param[in]     reflect 構造体の Reflect を呼ぶ関数 `void(Section&, scene::IReflector&)`。
template<typename Section, typename Reflect>
std::string WriteSection(Section& section, Reflect&& reflect)
{
    toml::table table;
    util::TomlWriteReflector writer(table);
    reflect(section, writer);
    std::ostringstream stream;
    stream << table;
    return stream.str();
}

/// @brief TOML 本文を構造体 1 つの Reflect で読み込む。
template<typename Section, typename Reflect>
void ReadSection(Section& section, const std::string& text, Reflect&& reflect)
{
    auto parsed = toml::parse(text);
    ASSERT_TRUE(parsed);
    util::TomlReadReflector reader(parsed.table());
    reflect(section, reader);
}

/// @brief 既定値と違う値を入れた構造体が、書く → 読む → 書くで同じ本文になり、決まったテーブル名だけを書くことを確かめる。
/// @param[in] mutate 既定値と違う値を入れる関数 `void(Section&)`。
/// @param[in] tables 構造体が書くトップレベルのテーブル名 (従来の保存ファイルと同じ名前)。
/// @param[in] reflect 構造体の Reflect を呼ぶ関数。
template<typename Section, typename Mutate, typename Reflect>
void ExpectSectionRoundTrip(Mutate&& mutate, std::initializer_list<const char*> tables, Reflect&& reflect)
{
    Section source;
    mutate(source);
    const std::string first = WriteSection(source, reflect);
    Section defaults;
    EXPECT_NE(first, WriteSection(defaults, reflect));

    Section loaded;
    ReadSection(loaded, first, reflect);
    EXPECT_EQ(WriteSection(loaded, reflect), first);

    auto parsed = toml::parse(first);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed.table().size(), tables.size());
    for (const char* name : tables) {
        EXPECT_NE(parsed.table().get(name), nullptr) << name;
    }
}

/// @brief Section の Reflect を呼ぶ関数 (共有・個人の区別がない構造体用)。
constexpr auto kReflect = [](auto& section, scene::IReflector& reflector) { section.Reflect(reflector); };

} // namespace

/// @brief 新しいビルド設定がない旧プロジェクトには直前の出力形式やレポートの無効化を持ち越さない。
TEST_F(EditorSettingsRoundTripTest, LegacyBuildSettingsUseFlatLayoutWithReport)
{
    EditorSettings loaded = MakeDistinctSettings();
    ASSERT_TRUE(loaded.LoadFromToml("[build]\nproduct_name = 'Legacy'\n"));
    EXPECT_EQ(loaded.build.packageLayout, "flat");
    EXPECT_TRUE(loaded.build.generateBuildReport);
}

/// @brief 書き、読み、再び書くと同じ本文になり、主要な値も同じになる。
TEST_F(EditorSettingsRoundTripTest, WriteReadWriteKeepsEveryValue)
{
    const EditorSettings source = MakeDistinctSettings();
    const std::string first = source.ToToml();

    EditorSettings loaded;
    ASSERT_TRUE(loaded.LoadFromToml(first));
    EXPECT_EQ(loaded.ToToml(), first);

    EXPECT_EQ(loaded.ui.language, "en");
    EXPECT_FALSE(loaded.sceneView.showGrid);
    EXPECT_TRUE(loaded.sceneView.showVFXGizmos);
    EXPECT_FALSE(loaded.sceneView.showFlowFields);
    EXPECT_EQ(loaded.sceneView.hiddenSceneIcons, source.sceneView.hiddenSceneIcons);
    EXPECT_EQ(loaded.terrainTool.paintLayer, 4000000000u);
    ASSERT_EQ(loaded.hotkeys.overrides.size(), 2u);
    EXPECT_EQ(loaded.hotkeys.overrides[1].name, "scene.open");
    EXPECT_TRUE(loaded.hotkeys.overrides[0].alt);
    EXPECT_EQ(loaded.build.productName, "RoundTripGame");
    EXPECT_EQ(loaded.build.packageLayout, "structured");
    EXPECT_FALSE(loaded.build.generateBuildReport);
    ASSERT_EQ(loaded.build.scenes.size(), 2u);
    EXPECT_FALSE(loaded.build.scenes[1].enabled);
    EXPECT_FLOAT_EQ(loaded.camera.lastPx, 125.5f);
    EXPECT_TRUE(loaded.camera.bookmarks[2].valid);
    EXPECT_FLOAT_EQ(loaded.camera.bookmarks[2].rw, 0.5f);
    EXPECT_FALSE(loaded.camera.bookmarks[3].valid);
    EXPECT_TRUE(loaded.console.collapse);
    EXPECT_FLOAT_EQ(loaded.animationPreview.speed, 2.0f);
    ASSERT_EQ(loaded.panelState.visibility.size(), 2u);
    EXPECT_EQ(loaded.panelState.visibility[0].first, "Console");
    EXPECT_FALSE(loaded.panelState.visibility[0].second);
    ASSERT_EQ(loaded.panelState.inspectorSections.size(), 2u);
    EXPECT_EQ(loaded.panelState.inspectorSections[0].first, 0xDEADBEEFu);
    ASSERT_EQ(loaded.assetBrowser.panels.size(), 2u);
    EXPECT_EQ(loaded.assetBrowser.panels[1].typeFilterMask, 0x80000001u);
    ASSERT_EQ(loaded.assetBrowser.folderColors.size(), 1u);
    EXPECT_EQ(loaded.assetBrowser.folderColors[0].second, 0xFF8040C0u);
    EXPECT_EQ(loaded.assetBrowser.recentFolderColors, source.assetBrowser.recentFolderColors);
    EXPECT_EQ(loaded.profiler.scriptNameFilter, "Update");
    EXPECT_FLOAT_EQ(loaded.fluidEditor.view.zoom, 2.5f);
    EXPECT_FALSE(loaded.sfxEditor.autoPreview);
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
    EXPECT_FLOAT_EQ(loaded.console.detailRatio, 0.80f);
    EXPECT_FLOAT_EQ(loaded.animationPreview.speed, 4.0f);
    EXPECT_FLOAT_EQ(loaded.animationPreview.fov, 12.0f);
    EXPECT_EQ(loaded.animationPreview.labelMode, 2);
    EXPECT_EQ(loaded.profiler.scriptRange, 240);
    EXPECT_FLOAT_EQ(loaded.fluidEditor.view.zoom, 1.0f);
    EXPECT_EQ(loaded.fluidEditor.view.quality, 0);
    ASSERT_EQ(loaded.hotkeys.overrides.size(), 1u);
    EXPECT_EQ(loaded.hotkeys.overrides[0].name, "x");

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
    EXPECT_TRUE(loaded.sceneView.showVFXGizmos);
    EXPECT_FALSE(loaded.sceneView.showFlowFields);
    ASSERT_EQ(loaded.assetBrowser.panels.size(), 1u);
    EXPECT_FLOAT_EQ(loaded.assetBrowser.panels[0].iconSize, editor::AssetBrowserSettings::PanelState{}.iconSize);
    EXPECT_EQ(loaded.assetBrowser.panels[0].typeFilterMask, 0u);
}

/// @brief 欠けたキーは既定値のまま、[build] の無いファイルはシーン一覧を現在値のまま残す。
TEST_F(EditorSettingsRoundTripTest, MissingKeysKeepDefaultsAndBuildScenes)
{
    EditorSettings loaded;
    loaded.build.scenes = { { "Assets/Scenes/Keep.scene", true } };
    ASSERT_TRUE(loaded.LoadFromToml("[game_view]\naspect = 4\n"));
    EXPECT_EQ(loaded.gameView.aspect, 4);
    EXPECT_EQ(loaded.gameView.playFocusMode, EditorSettings{}.gameView.playFocusMode);
    ASSERT_EQ(loaded.build.scenes.size(), 1u);
}


/// @brief パネル別の構造体ごとに、書く → 読む → 書くが同じ本文になり、従来のテーブル名だけを書く。
TEST_F(EditorSettingsRoundTripTest, SharedSectionsRoundTripWithTheirOwnTables)
{
    ExpectSectionRoundTrip<editor::UiSettings>([](auto& s) { s.language = "en"; s.scale = 1.5f; s.multiViewport = true; }, {"ui"}, kReflect);
    ExpectSectionRoundTrip<editor::SceneViewSettings>([](auto& s) { s.showGrid = false; s.hiddenSceneIcons = { "Light" }; s.showStats = false; }, {"view"}, kReflect);
    ExpectSectionRoundTrip<editor::SnapSettings>([](auto& s) { s.enabled = true; s.rot = 30.0f; }, {"snap"}, kReflect);
    ExpectSectionRoundTrip<editor::GizmoSettings>([](auto& s) { s.mode = 2; s.pivot = 1; }, {"gizmo"}, kReflect);
    ExpectSectionRoundTrip<editor::GameViewSettings>([](auto& s) { s.aspect = 4; s.playFocusMode = 2; }, {"game_view"}, kReflect);
    ExpectSectionRoundTrip<editor::GeneralSettings>([](auto& s) { s.hotReloadSound = false; s.developerMode = true; }, {"misc"}, kReflect);
    ExpectSectionRoundTrip<editor::TerrainToolSettings>([](auto& s) { s.showWindow = true; s.brushRadius = 9.5f; s.paintLayer = 4000000000u; }, {"tools", "terrain_tool"}, kReflect);
    ExpectSectionRoundTrip<editor::MapModeSettings>([](auto& s) { s.hierarchyFilter = false; s.activeTool = 2; }, {"map_mode"}, kReflect);
    ExpectSectionRoundTrip<editor::HierarchySettings>([](auto& s) { s.showGeneratedObjects = true; }, {"hierarchy"}, kReflect);
    ExpectSectionRoundTrip<editor::HotkeySettings>([](auto& s) { s.overrides = {{"scene.save", 600, true, false, true}}; }, {"hotkeys"}, kReflect);
    ExpectSectionRoundTrip<editor::AutosaveSettings>([](auto& s) { s.intervalSec = 90; s.fluidEditor = true; }, {"autosave"}, kReflect);
    ExpectSectionRoundTrip<editor::DebugOverlaySettings>([](auto& s) { s.showColliders = true; s.navMeshDrawDistance = 33.0f; s.viewMode = 2; }, {"debug"}, kReflect);
}

/// @brief 個人状態の構造体ごとに、書く → 読む → 書くが同じ本文になり、従来のテーブル名だけを書く。
TEST_F(EditorSettingsRoundTripTest, LocalSectionsRoundTripWithTheirOwnTables)
{
    ExpectSectionRoundTrip<editor::SceneCameraSettings>([](auto& s) { s.speed = 8.0f; s.lastPx = 125.5f; s.bookmarks[2].valid = true; s.bookmarks[2].rw = 0.5f; }, {"camera", "camera_bookmarks"}, kReflect);
    ExpectSectionRoundTrip<editor::SceneFileSettings>([](auto& s) { s.lastPath = "Assets/A.scene"; s.recent = { "Assets/A.scene", "Assets/B.scene" }; }, {"scene"}, kReflect);
    ExpectSectionRoundTrip<editor::AssetBrowserSettings>([](auto& s) {
        s.panels.resize(2);
        s.panels[1].iconSize = 120.0f;
        s.panels[1].typeFilterMask = 0x80000001u;
        s.bookmarks = { "Assets/Models" };
        s.folderColors = { { "Assets/Models", 0xFF8040C0u } };
        s.recentFolderColors = { 0xFF8040C0u };
    }, { "asset_browser" }, kReflect);
    ExpectSectionRoundTrip<editor::ConsoleSettings>([](auto& s) { s.collapse = true; s.detailRatio = 0.5f; }, {"console"}, kReflect);
    ExpectSectionRoundTrip<editor::AnimationPreviewSettings>([](auto& s) { s.showGhost = true; s.speed = 2.0f; s.fov = 60.0f; }, {"animation_preview"}, kReflect);
    ExpectSectionRoundTrip<editor::ProfilerSettings>([](auto& s) { s.scriptRange = 60; s.scriptNameFilter = "Update"; }, {"profiler"}, kReflect);
    ExpectSectionRoundTrip<editor::PanelStateSettings>([](auto& s) { s.visibility = { { "Console", false } }; s.inspectorSections = { { 0xDEADBEEFu, true } }; }, {"panels", "inspector_sections"}, kReflect);
    ExpectSectionRoundTrip<editor::SfxEditorSettings>([](auto& s) { s.autoPreview = false; }, {"sfx_editor"}, kReflect);
}

/// @brief Fluid Editor は共有の [fluid_editor] と個人の [fluid_editor_state] に分かれ、それぞれ別の Reflect で往復する。
TEST_F(EditorSettingsRoundTripTest, FluidEditorSettingsSplitSharedAndLocalTables)
{
    const auto shared = [](auto& section, scene::IReflector& reflector) { section.ReflectShared(reflector); };
    const auto local = [](auto& section, scene::IReflector& reflector) { section.ReflectLocal(reflector); };
    ExpectSectionRoundTrip<editor::FluidEditorSettings>([](auto& s) { s.followSelection = false; }, {"fluid_editor"}, shared);
    ExpectSectionRoundTrip<editor::FluidEditorSettings>([](auto& s) { s.view.zoom = 2.5f; s.recent = { "Assets/A.fluid" }; }, {"fluid_editor_state"}, local);
}

} // namespace fbzz::tests
