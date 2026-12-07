/// @file    EditorSettings.cpp
/// @brief   エディター設定の TOML 永続化実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include <Editor/Project/EditorSettings.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace fbzz::editor {
namespace {

/// @note 個人の作業状態を置くファイル。Library は .gitignore 済みなので、clone しても
/// @note 他人の視点位置・開いていたシーン・パネル配置が付いてこない (Unity の UserSettings/ 相当)。
/// @note projectRoot が空 (プロジェクト未確定) なら保存先を決められないので空文字列を返す。
std::string EditorLocalStatePath(const std::string& projectRoot)
{
    if (projectRoot.empty()) {
        return {};
    }
    std::string root = projectRoot;
    if (root.back() != '/' && root.back() != '\\') {
        root.push_back('/');
    }
    return root + "Library/EditorLocalState.toml";
}

/// @note 共有設定を読んだテーブルの上へ、個人状態のセクションを被せる。
/// @note セクションごと差し替える: Load 本体は `tbl["scene"]` のような参照を 250 行にわたって持つため、
/// @note ファイル分割を読み出し側へ持ち込まず読む前に 1 つのテーブルへ合流させる。旧ファイルに同じセクションが残っていても local 側が勝つ。
void OverlayEditorLocalState(const std::string& projectRoot, toml::table& tbl)
{
    const std::string localPath = EditorLocalStatePath(projectRoot);
    if (localPath.empty()) {
        return;
    }

    std::string text;
    if (!util::FileSystem::ReadText(localPath, text)) {
        return;
    }

    auto result = toml::parse(text);
    if (!result) {
        // 壊れていても復旧は要らない。次の保存で書き直され、失うのは作業状態だけ。
        FBZZ_LOG_WARN("EditorSettings: parse failed: %s", localPath.c_str());
        return;
    }

    for (const auto& [key, value] : result.table()) {
        if (const toml::table* section = value.as_table()) {
            tbl.insert_or_assign(key.str(), *section);
        } else if (const toml::array* array = value.as_array()) {
            tbl.insert_or_assign(key.str(), *array);
        }
    }
}

/// @note 個人状態のセクションを Library/EditorLocalState.toml へ書き出す。
bool SaveEditorLocalState(const std::string& projectRoot, const std::string& localText)
{
    const std::string localPath = EditorLocalStatePath(projectRoot);
    if (localPath.empty()) {
        return false;
    }

    std::ostringstream ss;
    ss << "# 自動生成 — このマシンのエディター作業状態。git には載せない (Library は .gitignore 済み)。\n"
          "# 視点位置・開いていたシーン・パネル配置などは触るたびに変わり、人ごとに違う。\n"
          "# 共有ファイルへ置くと、同じプロジェクトを触る全員がこの行で衝突し続ける。\n\n";
    ss << localText;

    util::FileSystem::EnsureDirectory(util::FileSystem::GetDirectory(localPath));
    if (util::FileSystem::WriteText(localPath, ss.str())) {
        return true;
    }
    FBZZ_LOG_WARN("EditorSettings: local state write failed: %s", localPath.c_str());
    return false;
}


/// @name 共有設定 (Assets/EditorConfig/editor_settings.toml) のセクション
/// @note キー名とテーブル構造の唯一の定義。読み込みと書き出しは同じ関数を TomlReadReflector / TomlWriteReflector で通す。
/// @{

void ReflectUi(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "ui");
    r.Field("language", s.language);
    r.Field("scale", s.editorUiScale);
    r.Field("multi_viewport", s.multiViewportEnabled);
}

void ReflectView(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "view");
    r.Field("show_grid", s.showGrid);
    r.Field("grid_size", s.gridSize);
    r.Field("show_light_range", s.showLightRange);
    r.Field("show_vfx_gizmos", s.showVFXGizmos);
    r.Field("show_flow_fields", s.showFlowFields);
    r.Field("show_flow_samples", s.showFlowSamples);
    r.Field("show_physics_volumes", s.showPhysicsVolumes);
    r.Field("show_water_flow", s.showWaterFlow);
    r.Field("show_ragdoll", s.showRagdoll);
    r.Field("show_skeleton", s.showSkeleton);
    r.Field("skeleton_selected_only", s.skeletonSelectedOnly);
    r.Field("show_script_gizmos", s.showScriptGizmos);
    r.Field("show_constraints", s.showConstraints);
    r.Field("show_rigid_bodies", s.showRigidBodies);
    r.Field("show_ik", s.showIK);
    r.Field("show_spring_bones", s.showSpringBones);
    r.Field("show_attachments", s.showAttachments);
    r.Field("show_vfx_paths", s.showVFXPaths);
    r.Field("show_terrain_bounds", s.showTerrainBounds);
    r.Field("show_lod_bounds", s.showLODBounds);
    r.Field("show_scene_icons", s.showSceneIcons);
    r.ListField("hidden_scene_icons", s.hiddenSceneIcons);
    r.Field("show_stats", s.showStats);
    r.Field("scene_view_occlusion_culling", s.sceneViewOcclusionCulling);
    r.Field("surface_snap_align_to_normal", s.surfaceSnapAlignToNormal);
}

void ReflectSnapAndGizmo(scene::IReflector& r, EditorSettings& s)
{
    {
        util::ObjectScope scope(r, "snap");
        r.Field("enabled", s.snapEnabled);
        r.Field("pos", s.snapPos);
        r.Field("rot", s.snapRot);
        r.Field("scale", s.snapScale);
    }
    {
        util::ObjectScope scope(r, "gizmo");
        r.Field("mode", s.gizmoMode);
        r.Field("space", s.gizmoSpace);
        r.Field("pivot", s.gizmoPivot);
    }
}

void ReflectGameView(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "game_view");
    r.Field("aspect", s.gameViewportAspect);
    r.Field("play_focus_mode", s.playFocusMode);
    r.Field("play_execution_mode", s.playExecutionMode);
}

void ReflectMiscAndTools(scene::IReflector& r, EditorSettings& s)
{
    {
        util::ObjectScope scope(r, "misc");
        r.Field("hot_reload", s.hotReloadEnabled);
        r.Field("hot_reload_sound", s.hotReloadSound);
        r.Field("ai_command_bus", s.aiCommandBusEnabled);
        r.Field("developer_mode", s.developerMode);
        r.Field("sweep_orphaned_baked", s.sweepOrphanedBakedOnOpen);
    }
    {
        util::ObjectScope scope(r, "tools");
        r.Field("show_terrain", s.showTerrainTool);
    }
    {
        util::ObjectScope scope(r, "map_mode");
        r.Field("hierarchy_filter", s.mapHierarchyFilter);
        r.Field("inspector_filter", s.mapInspectorFilter);
        r.Field("active_tool", s.mapActiveTool);
    }
    {
        util::ObjectScope scope(r, "hierarchy");
        r.Field("show_generated_objects", s.showGeneratedObjects);
    }
}

void ReflectTerrainTool(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "terrain_tool");
    r.Field("brush_radius", s.terrainBrushRadius);
    r.Field("brush_strength", s.terrainBrushStrength);
    r.Field("brush_falloff", s.terrainBrushFalloff);
    r.Field("sculpt_mode", s.terrainSculptMode);
    r.UInt32Field("paint_layer", s.terrainPaintLayer);
}

void ReflectHotkeys(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "hotkeys");
    util::ObjectListField(r, "overrides", s.hotkeyOverrides,
        [](scene::IReflector& element, EditorSettings::HotkeyOverride& hotkey) {
            element.Field("name", hotkey.name);
            element.Field("key", hotkey.key);
            element.Field("ctrl", hotkey.ctrl);
            element.Field("shift", hotkey.shift);
            element.Field("alt", hotkey.alt);
        });
}

void ReflectImport(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "import");
    FbxImportOptions& options = s.defaultImportOptions;
    util::IntegralField(r, "source_dcc", options.sourceDcc);
    util::IntegralField(r, "up_axis", options.upAxis);
    util::IntegralField(r, "normal_map_convention", options.normalMapConvention);
    r.Field("unit_scale_multiplier", options.unitScaleMultiplier);
    r.Field("generate_normals", options.generateNormals);
    r.Field("generate_tangents", options.generateTangents);
    r.Field("generate_tex_descriptors", options.generateTexDescriptors);
    util::IntegralField(r, "default_compression", options.defaultCompression);
}

void ReflectAutosaveAndDebug(scene::IReflector& r, EditorSettings& s)
{
    {
        util::ObjectScope scope(r, "autosave");
        r.Field("enabled", s.autoSaveEnabled);
        r.Field("interval_sec", s.autoSaveIntervalSec);
        r.Field("fluid_editor", s.fluidEditorAutoSave);
    }
    {
        // 履歴・表示状態は個人状態の [fluid_editor_state] にあり、この節は共有の設定だけを持つ。
        util::ObjectScope scope(r, "fluid_editor");
        r.Field("follow_selection", s.fluidEditorFollowSelection);
    }
    {
        util::ObjectScope scope(r, "debug");
        r.Field("show_colliders", s.showColliders);
        r.Field("show_ui_rects", s.showUIRects);
        r.Field("show_terrain_collision", s.showTerrainCollision);
        r.Field("show_decal_bounds", s.showDecalBounds);
        r.Field("show_navmesh", s.showNavMesh);
        r.Field("show_nav_sensors", s.showNavSensors);
        r.Field("navmesh_draw_mode", s.navMeshDrawMode);
        r.Field("navmesh_draw_distance", s.navMeshDrawDistance);
        r.Field("view_mode", s.viewMode);
    }
}

void ReflectBuild(scene::IReflector& r, BuildSettings& build)
{
    util::ObjectScope scope(r, "build");
    r.Field("product_name", build.productName);
    r.Field("version", build.version);
    r.Field("output_dir", build.outputDirectory);
    r.Field("icon", build.iconPath);
    r.Field("development", build.developmentBuild);
    r.Field("strip_editor_assets", build.stripEditorAssets);
    util::ObjectListField(r, "scenes", build.scenes,
        [](scene::IReflector& element, SceneEntry& entry) {
            element.Field("path", entry.path);
            element.Field("enabled", entry.enabled);
        });
}

void ReflectShared(scene::IReflector& r, EditorSettings& s)
{
    ReflectUi(r, s);
    ReflectView(r, s);
    ReflectSnapAndGizmo(r, s);
    ReflectGameView(r, s);
    ReflectMiscAndTools(r, s);
    ReflectTerrainTool(r, s);
    ReflectHotkeys(r, s);
    ReflectImport(r, s);
    ReflectAutosaveAndDebug(r, s);
    ReflectBuild(r, s.build);
}

/// @}

/// @name 個人状態 (Library/EditorLocalState.toml) のセクション
/// @{

void ReflectCamera(scene::IReflector& r, EditorSettings& s)
{
    {
        util::ObjectScope scope(r, "camera");
        r.Field("speed", s.cameraSpeed);
        r.Field("sensitivity", s.cameraSensitivity);
        r.Field("last_pos_x", s.cameraLastPx);
        r.Field("last_pos_y", s.cameraLastPy);
        r.Field("last_pos_z", s.cameraLastPz);
        r.Field("last_rot_x", s.cameraLastRx);
        r.Field("last_rot_y", s.cameraLastRy);
        r.Field("last_rot_z", s.cameraLastRz);
        r.Field("last_rot_w", s.cameraLastRw);
        r.Field("orthographic", s.cameraOrthographic);
        r.Field("ortho_height", s.cameraOrthoHeight);
    }

    // ブックマークは固定 9 件。ファイルに無い・足りない分は現在の値を残す。
    std::vector<EditorSettings::CameraBookmark> bookmarks(s.cameraBookmarks.begin(), s.cameraBookmarks.end());
    util::ObjectListField(r, "camera_bookmarks", bookmarks,
        [](scene::IReflector& element, EditorSettings::CameraBookmark& bookmark) {
            element.Field("valid", bookmark.valid);
            element.Field("px", bookmark.px);
            element.Field("py", bookmark.py);
            element.Field("pz", bookmark.pz);
            element.Field("rx", bookmark.rx);
            element.Field("ry", bookmark.ry);
            element.Field("rz", bookmark.rz);
            element.Field("rw", bookmark.rw);
        });
    for (std::size_t i = 0; i < s.cameraBookmarks.size() && i < bookmarks.size(); ++i) {
        s.cameraBookmarks[i] = bookmarks[i];
    }
}

void ReflectScene(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "scene");
    r.Field("last_path", s.lastScenePath);
    r.ListField("recent", s.recentScenes);
}

void ReflectAssetBrowser(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "asset_browser");
    util::ObjectListField(r, "panels", s.assetBrowserPanels,
        [](scene::IReflector& element, EditorSettings::AssetBrowserPanelState& panel) {
            element.Field("icon_size", panel.iconSize);
            element.Field("tree_width", panel.treeWidth);
            element.Field("view_mode", panel.viewMode);
            element.Field("sort_mode", panel.sortMode);
            element.UInt32Field("type_filter_mask", panel.typeFilterMask);
            element.Field("search_all_folders", panel.searchAllFolders);
            element.Field("tree_show_files", panel.treeShowFiles);
            element.Field("current_folder", panel.currentFolder);
        });
    r.ListField("bookmarks", s.assetBrowserBookmarks);
    util::ObjectListField(r, "folder_colors", s.assetBrowserFolderColors,
        [](scene::IReflector& element, std::pair<std::string, unsigned int>& entry) {
            element.Field("path", entry.first);
            element.UInt32Field("color", entry.second);
        });
    r.UInt32ListField("recent_folder_colors", s.assetBrowserRecentFolderColors);
}

void ReflectConsole(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "console");
    r.Field("show_debug", s.consoleShowDebug);
    r.Field("show_info", s.consoleShowInfo);
    r.Field("show_warn", s.consoleShowWarn);
    r.Field("show_error", s.consoleShowError);
    r.Field("auto_scroll", s.consoleAutoScroll);
    r.Field("collapse", s.consoleCollapse);
    r.Field("clear_on_play", s.consoleClearOnPlay);
    r.Field("show_detail", s.consoleShowDetail);
    r.Field("detail_ratio", s.consoleDetailRatio);
}

void ReflectAnimationPreview(scene::IReflector& r, EditorSettings& s)
{
    util::ObjectScope scope(r, "animation_preview");
    r.Field("show_mesh", s.animPreviewShowMesh);
    r.Field("show_bones", s.animPreviewShowBones);
    r.Field("show_bone_names", s.animPreviewShowBoneNames);
    r.Field("show_trail", s.animPreviewShowTrail);
    r.Field("show_ghost", s.animPreviewShowGhost);
    r.Field("show_info", s.animPreviewShowInfo);
    r.Field("show_curves", s.animPreviewShowCurves);
    r.Field("show_root_motion", s.animPreviewShowRootMotion);
    r.Field("label_mode", s.animPreviewLabelMode);
    r.Field("ghost_offset", s.animPreviewGhostOffset);
    r.Field("loop", s.animPreviewLoop);
    r.Field("speed", s.animPreviewSpeed);
    r.Field("camera_yaw", s.animPreviewCameraYaw);
    r.Field("camera_pitch", s.animPreviewCameraPitch);
    r.Field("show_grid", s.animPreviewShowGrid);
    r.Field("show_ground_ring", s.animPreviewShowGroundRing);
    r.Field("wireframe", s.animPreviewWireframe);
    r.Field("show_axis_gizmo", s.animPreviewShowAxisGizmo);
    r.Field("background", s.animPreviewBackground);
    r.Field("fov", s.animPreviewFov);
    r.Field("light_yaw", s.animPreviewLightYaw);
}

void ReflectProfilerAndPanels(scene::IReflector& r, EditorSettings& s)
{
    {
        util::ObjectScope scope(r, "profiler");
        r.Field("performance_recording", s.performanceProfilerRecording);
        r.Field("script_recording", s.scriptProfilerRecording);
        r.Field("memory_recording", s.memoryProfilerRecording);
        r.Field("script_group", s.scriptProfilerGroup);
        r.Field("script_mode", s.scriptProfilerMode);
        r.Field("script_range", s.scriptProfilerRange);
        r.Field("script_name", s.scriptProfilerNameFilter);
        r.Field("script_type", s.scriptProfilerTypeFilter);
        r.Field("script_instance", s.scriptProfilerInstanceFilter);
        r.Field("script_callback", s.scriptProfilerCallbackFilter);
        r.Field("script_scene", s.scriptProfilerSceneFilter);
    }
    {
        util::ObjectScope scope(r, "panels");
        util::ObjectListField(r, "visible", s.panelVisibility,
            [](scene::IReflector& element, std::pair<std::string, bool>& entry) {
                element.Field("name", entry.first);
                element.Field("open", entry.second);
            });
    }
    {
        util::ObjectScope scope(r, "inspector_sections");
        util::ObjectListField(r, "states", s.inspectorSectionState,
            [](scene::IReflector& element, std::pair<uint32_t, bool>& entry) {
                element.UInt32Field("k", entry.first);
                element.Field("v", entry.second);
            });
    }
}

void ReflectFluidAndSfx(scene::IReflector& r, EditorSettings& s)
{
    {
        util::ObjectScope scope(r, "fluid_editor_state");
        {
            util::ObjectScope view(r, "view");
            EditorSettings::FluidEditorViewSettings& v = s.fluidEditorView;
            r.Field("loop", v.loop);
            r.Field("checker_background", v.checkerBackground);
            r.Field("show_overlays", v.showOverlays);
            r.Field("compare_baked", v.compareBaked);
            r.Field("show_volume_center_plane", v.showVolumeCenterPlane);
            r.Field("view_mode_chosen", v.viewModeChosen);
            r.Field("orbit_initialized", v.orbitInitialized);
            r.Field("quality", v.quality);
            r.Field("view_mode", v.viewMode);
            r.Field("center_plane", v.centerPlane);
            r.Field("gizmo", v.gizmo);
            r.Field("zoom", v.zoom);
            r.Field("pan_x", v.panX);
            r.Field("pan_y", v.panY);
            r.Field("yaw", v.yaw);
            r.Field("pitch", v.pitch);
            r.Field("outliner_width", v.outlinerWidth);
            r.Field("properties_width", v.propertiesWidth);
            r.Field("timeline_height", v.timelineHeight);
        }
        // 履歴は個人の作業状態。共有ファイルの [fluid_editor] と同名にすると、セクションごと差し替える重ね合わせが follow_selection を隠す。
        r.ListField("recent", s.recentFluids);
    }
    {
        util::ObjectScope scope(r, "sfx_editor");
        r.Field("auto_preview", s.sfxAutoPreview);
    }
}

void ReflectLocal(scene::IReflector& r, EditorSettings& s)
{
    ReflectProfilerAndPanels(r, s);
    ReflectCamera(r, s);
    ReflectScene(r, s);
    ReflectAssetBrowser(r, s);
    ReflectConsole(r, s);
    ReflectAnimationPreview(r, s);
    ReflectFluidAndSfx(r, s);
}

/// @}

/// @brief 個人状態のセクション名。ReflectLocal が書くトップレベルのキーそのもので、別に一覧を持たない。
std::vector<std::string> LocalSectionNames()
{
    EditorSettings defaults;
    toml::table table;
    util::TomlWriteReflector writer(table);
    ReflectLocal(writer, defaults);
    std::vector<std::string> names;
    for (const auto& [key, value] : table) {
        names.emplace_back(key.str());
    }
    return names;
}

/// @name 読み込み後・書き出し前の段階
/// @note Reflect は型と鍵だけを宣言する。範囲の丸めとパス変換はここに集める (IntRange / FloatRange は Inspector の表示範囲で、TOML 読み込みで丸めると Scene の読み込みまで変わるため使わない)。
/// @{

/// @brief 範囲外・非有限の値を Fluid Editor の既定値へ戻す。丸めず捨てるのは、壊れたファイルの値を表示へ持ち込まないため。
void SanitizeFluidView(EditorSettings::FluidEditorViewSettings& view)
{
    const EditorSettings::FluidEditorViewSettings defaults;
    const auto keepInt = [](int& value, int fallback, int upper) {
        if (value < 0 || value > upper) {
            value = fallback;
        }
    };
    const auto keepFloat = [](float& value, float fallback, float lower, float upper) {
        if (!(std::isfinite(value) && value >= lower && value <= upper)) {
            value = fallback;
        }
    };
    keepInt(view.quality, defaults.quality, 2);
    keepInt(view.viewMode, defaults.viewMode, 1);
    keepInt(view.centerPlane, defaults.centerPlane, 2);
    keepInt(view.gizmo, defaults.gizmo, 2);
    keepFloat(view.zoom, defaults.zoom, 0.1f, 20.0f);
    keepFloat(view.panX, defaults.panX, -100000.0f, 100000.0f);
    keepFloat(view.panY, defaults.panY, -100000.0f, 100000.0f);
    keepFloat(view.yaw, defaults.yaw, std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max());
    keepFloat(view.pitch, defaults.pitch, -89.0f, 89.0f);
    keepFloat(view.outlinerWidth, defaults.outlinerWidth, 140.0f, 100000.0f);
    keepFloat(view.propertiesWidth, defaults.propertiesWidth, 220.0f, 100000.0f);
    keepFloat(view.timelineHeight, defaults.timelineHeight, 32.0f, 100000.0f);
}

void Sanitize(EditorSettings& s)
{
    s.consoleDetailRatio = std::clamp(s.consoleDetailRatio, 0.10f, 0.80f);

    s.animPreviewLabelMode   = std::clamp(s.animPreviewLabelMode, 0, 2);
    s.animPreviewGhostOffset = std::clamp(s.animPreviewGhostOffset, 0.0f, 0.5f);
    s.animPreviewSpeed       = std::clamp(s.animPreviewSpeed, 0.05f, 4.0f);
    s.animPreviewCameraPitch = std::clamp(s.animPreviewCameraPitch, -1.35f, 1.35f);
    s.animPreviewBackground  = std::clamp(s.animPreviewBackground, 0, 3);
    s.animPreviewFov         = std::clamp(s.animPreviewFov, 12.0f, 90.0f);

    s.scriptProfilerGroup = std::clamp(s.scriptProfilerGroup, 0, 2);
    s.scriptProfilerMode  = std::clamp(s.scriptProfilerMode, 0, 2);
    s.scriptProfilerRange = std::clamp(s.scriptProfilerRange, 1, 240);

    SanitizeFluidView(s.fluidEditorView);
    if (s.recentFluids.size() > static_cast<std::size_t>(EditorSettings::kMaxRecentFluids)) {
        s.recentFluids.resize(static_cast<std::size_t>(EditorSettings::kMaxRecentFluids));
    }

    // 名前の無い行は復元できないので捨てる。
    std::erase_if(s.hotkeyOverrides, [](const EditorSettings::HotkeyOverride& hotkey) { return hotkey.name.empty(); });
    std::erase_if(s.panelVisibility, [](const std::pair<std::string, bool>& panel) { return panel.first.empty(); });
    std::erase_if(s.assetBrowserFolderColors, [](const std::pair<std::string, unsigned int>& entry) { return entry.first.empty(); });
    std::erase_if(s.build.scenes, [](const SceneEntry& entry) { return entry.path.empty(); });
}

/// @brief 保存ファイルのプロジェクト相対パスを絶対パスへ戻す。
void ToAbsolutePaths(EditorSettings& s, const std::string& projectRoot)
{
    const auto toAbs = [&projectRoot](std::string& path) {
        if (projectRoot.empty() || path.empty()) {
            return;
        }
        const std::filesystem::path fp = util::FileSystem::PathFromUtf8(path);
        if (fp.is_relative()) {
            const auto abs = util::FileSystem::MakeAbsolute(util::FileSystem::PathFromUtf8(projectRoot) / fp);
            path = util::FileSystem::PathToUtf8(abs);
        }
    };
    toAbs(s.lastScenePath);
    for (std::string& path : s.recentScenes) {
        toAbs(path);
    }
    for (std::string& path : s.recentFluids) {
        toAbs(path);
    }
    for (EditorSettings::AssetBrowserPanelState& panel : s.assetBrowserPanels) {
        toAbs(panel.currentFolder);
    }
    for (auto& entry : s.assetBrowserFolderColors) {
        toAbs(entry.first);
    }
}

/// @brief 絶対パスを projectRoot 相対へ変換する (プロジェクトを移動しても壊れない)。
void ToRelativePaths(EditorSettings& s, const std::string& projectRoot)
{
    const auto toRel = [&projectRoot](std::string& path) {
        if (projectRoot.empty() || path.empty()) {
            return;
        }
        const std::filesystem::path rel = util::FileSystem::RelativePath(
            util::FileSystem::PathFromUtf8(path), util::FileSystem::PathFromUtf8(projectRoot));
        if (!rel.empty()) {
            path = rel.generic_string();
        }
    };
    toRel(s.lastScenePath);
    for (std::string& path : s.recentScenes) {
        toRel(path);
    }
    for (std::string& path : s.recentFluids) {
        toRel(path);
    }
    for (EditorSettings::AssetBrowserPanelState& panel : s.assetBrowserPanels) {
        toRel(panel.currentFolder);
    }
    for (auto& entry : s.assetBrowserFolderColors) {
        toRel(entry.first);
    }
}

/// @}

} // namespace

bool EditorSettings::Load(const std::string& path, const std::string& projectRoot)
{
    toml::table tbl;
    bool sharedLoaded = false;

    std::string text;
    if (util::FileSystem::ReadText(path, text)) {
        // TOML_EXCEPTIONS=0 なので parse_result で受ける
        auto result = toml::parse(text);
        if (!result) {
            FBZZ_LOG_WARN("EditorSettings: parse failed: %s", path.c_str());
            return false;
        }
        tbl = std::move(result.table());
        // 個人状態のセクションは共有ファイルに置かない。旧ファイルに残っていても読まない (移行は Projects/DevTools/SettingsMigrate)。
        for (const std::string& name : LocalSectionNames()) {
            tbl.erase(name);
        }
        sharedLoaded = true;
    }
    // 共有設定がまだ無いプロジェクトでも読み出しは続ける。空テーブル相手なら
    // 全項目が既定値のまま素通りし、個人状態だけが拾われる。

    // 個人状態のセクションを被せる。共有側からは上で取り除いてあるので、互いに素な合流になる。
    OverlayEditorLocalState(projectRoot, tbl);

    std::ostringstream merged;
    merged << tbl;
    if (!LoadFromToml(merged.str(), projectRoot)) {
        return false;
    }

    return sharedLoaded;
}

bool EditorSettings::LoadFromToml(const std::string& text, const std::string& projectRoot)
{
    auto parsed = toml::parse(text);
    if (!parsed) {
        return false;
    }
    const toml::table& tbl = parsed.table();

    // 旧ファイルや別プロジェクトの欠落項目に、直前の個人表示設定を引き継がない。
    fluidEditorView = FluidEditorViewSettings{};
    sfxAutoPreview = true;
    // 一覧は «キーが無ければ空» が正で、ListField は無いキーでは何もしないため先に空にする (オブジェクトの配列は読み込みが要素数を決める)。
    hiddenSceneIcons.clear();
    assetBrowserBookmarks.clear();
    assetBrowserRecentFolderColors.clear();
    recentScenes.clear();
    recentFluids.clear();
    const std::vector<SceneEntry> previousScenes = build.scenes;

    util::TomlReadReflector reader(tbl);
    ReflectShared(reader, *this);
    ReflectLocal(reader, *this);

    // [build] 自体が無いファイルではシーン一覧を現在値のまま残す。
    if (!tbl["build"].is_table()) {
        build.scenes = previousScenes;
    }
    Sanitize(*this);
    ToAbsolutePaths(*this, projectRoot);
    // パネルが 1 枚も無いファイルでも Asset Browser は 1 枚目を既定の状態で開く。
    if (assetBrowserPanels.empty()) {
        assetBrowserPanels.emplace_back();
    }
    return true;
}

bool EditorSettings::Save(const std::string& path, const std::string& projectRoot) const
{
    std::string shared, local;
    SerializeToml(shared, local, projectRoot);
    const bool localSaved = projectRoot.empty() || SaveEditorLocalState(projectRoot, local);
    const bool sharedSaved = util::FileSystem::WriteText(path, shared);
    return localSaved && sharedSaved;
}

void EditorSettings::SerializeToml(std::string& shared, std::string& local, const std::string& projectRoot) const
{
    // Reflect は読み込みと共用で非 const。範囲外の値を書き出さず、パスを相対へ直した複製を書く。
    EditorSettings normalized = *this;
    Sanitize(normalized);
    ToRelativePaths(normalized, projectRoot);

    // 個人状態は Library/EditorLocalState.toml (git 管理外)。共有しても相手の役に立たず、触るたびに書き換わるので分けて置く。
    toml::table sharedRoot;
    toml::table localRoot;
    util::TomlWriteReflector sharedWriter(sharedRoot);
    util::TomlWriteReflector localWriter(localRoot);
    ReflectShared(sharedWriter, normalized);
    ReflectLocal(localWriter, normalized);

    std::ostringstream sharedStream;
    sharedStream << sharedRoot;
    shared = sharedStream.str();
    std::ostringstream localStream;
    localStream << localRoot;
    local = localStream.str();
}

std::string EditorSettings::ToToml(const std::string& projectRoot) const
{
    std::string shared, local;
    SerializeToml(shared, local, projectRoot);
    auto merged = toml::parse(shared);
    const auto state = toml::parse(local);
    if (!merged || !state) {
        return {};
    }
    for (const auto& [key, value] : state.table()) {
        if (const auto* table = value.as_table()) {
            merged.table().insert_or_assign(key.str(), *table);
        } else if (const auto* array = value.as_array()) {
            merged.table().insert_or_assign(key.str(), *array);
        }
    }
    std::ostringstream output;
    output << merged.table();
    return output.str();
}

} // namespace fbzz::editor
