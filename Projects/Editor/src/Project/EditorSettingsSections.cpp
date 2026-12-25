/// @file    EditorSettingsSections.cpp
/// @brief   エディター設定の各構造体の TOML キー定義 (Reflect)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Project/EditorSettingsSections.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <algorithm>
#include <vector>

namespace fbzz::editor {

void UiSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "ui");
    r.Field("language", language);
    r.Field("scale", scale);
    r.Field("multi_viewport", multiViewport);
}

void SceneViewSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "view");
    r.Field("show_grid", showGrid);
    r.Field("grid_size", gridSize);
    r.Field("show_light_range", showLightRange);
    r.Field("show_vfx_gizmos", showVFXGizmos);
    r.Field("show_flow_fields", showFlowFields);
    r.Field("show_flow_samples", showFlowSamples);
    r.Field("show_physics_volumes", showPhysicsVolumes);
    r.Field("show_water_flow", showWaterFlow);
    r.Field("show_ragdoll", showRagdoll);
    r.Field("show_skeleton", showSkeleton);
    r.Field("skeleton_selected_only", skeletonSelectedOnly);
    r.Field("show_script_gizmos", showScriptGizmos);
    r.Field("show_constraints", showConstraints);
    r.Field("show_rigid_bodies", showRigidBodies);
    r.Field("show_ik", showIK);
    r.Field("show_spring_bones", showSpringBones);
    r.Field("show_attachments", showAttachments);
    r.Field("show_vfx_paths", showVFXPaths);
    r.Field("show_terrain_bounds", showTerrainBounds);
    r.Field("show_lod_bounds", showLODBounds);
    r.Field("show_scene_icons", showSceneIcons);
    r.ListField("hidden_scene_icons", hiddenSceneIcons);
    r.Field("show_stats", showStats);
    r.Field("scene_view_occlusion_culling", sceneViewOcclusionCulling);
    r.Field("scene_view_throttle_during_play", sceneViewThrottleDuringPlay);
    r.Field("surface_snap_align_to_normal", surfaceSnapAlignToNormal);
}

void SnapSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "snap");
    r.Field("enabled", enabled);
    r.Field("pos", pos);
    r.Field("rot", rot);
    r.Field("scale", scale);
}

void GizmoSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "gizmo");
    r.Field("mode", mode);
    r.Field("space", space);
    r.Field("pivot", pivot);
}

void GameViewSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "game_view");
    r.Field("aspect", aspect);
    r.Field("play_focus_mode", playFocusMode);
    r.Field("play_execution_mode", playExecutionMode);
}

void GeneralSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "misc");
    r.Field("hot_reload", hotReloadEnabled);
    r.Field("hot_reload_sound", hotReloadSound);
    r.Field("ai_command_bus", aiCommandBusEnabled);
    r.Field("developer_mode", developerMode);
    r.Field("sweep_orphaned_baked", sweepOrphanedBakedOnOpen);
}

void TerrainToolSettings::Reflect(scene::IReflector& r)
{
    {
        util::ObjectScope scope(r, "tools");
        r.Field("show_terrain", showWindow);
    }
    {
        util::ObjectScope scope(r, "terrain_tool");
        r.Field("brush_radius", brushRadius);
        r.Field("brush_strength", brushStrength);
        r.Field("brush_falloff", brushFalloff);
        r.Field("sculpt_mode", sculptMode);
        r.UInt32Field("paint_layer", paintLayer);
    }
}

void MapModeSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "map_mode");
    r.Field("hierarchy_filter", hierarchyFilter);
    r.Field("inspector_filter", inspectorFilter);
    r.Field("active_tool", activeTool);
}

void HierarchySettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "hierarchy");
    r.Field("show_generated_objects", showGeneratedObjects);
}

void HotkeySettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "hotkeys");
    util::ObjectListField(r, "overrides", overrides,
        [](scene::IReflector& element, Override& hotkey) {
            element.Field("name", hotkey.name);
            element.Field("key", hotkey.key);
            element.Field("ctrl", hotkey.ctrl);
            element.Field("shift", hotkey.shift);
            element.Field("alt", hotkey.alt);
        });
}

void AutosaveSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "autosave");
    r.Field("enabled", enabled);
    r.Field("interval_sec", intervalSec);
    r.Field("fluid_editor", fluidEditor);
}

void DebugOverlaySettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "debug");
    r.Field("show_colliders", showColliders);
    r.Field("show_ui_rects", showUIRects);
    r.Field("show_terrain_collision", showTerrainCollision);
    r.Field("show_wheel_colliders", showWheelColliders);
    r.Field("show_contacts", showContacts);
    r.Field("show_decal_bounds", showDecalBounds);
    r.Field("show_navmesh", showNavMesh);
    r.Field("show_nav_sensors", showNavSensors);
    r.Field("navmesh_draw_mode", navMeshDrawMode);
    r.Field("navmesh_draw_distance", navMeshDrawDistance);
    r.Field("view_mode", viewMode);
    {
        util::ObjectScope filterScope(r, "collider_filter");
        r.Field("static", colliderFilter.staticBodies);
        r.Field("moving", colliderFilter.movingBodies);
        r.Field("sleeping", colliderFilter.sleepingBodies);
        r.Field("triggers", colliderFilter.triggers);
        r.Field("characters", colliderFilter.characters);
        r.Field("primitives", colliderFilter.primitives);
        r.Field("convex_hulls", colliderFilter.convexHulls);
        r.Field("meshes", colliderFilter.meshes);
        r.Field("terrain", colliderFilter.terrain);
        r.Field("wheels", colliderFilter.wheels);
        r.Field("selected_only", colliderFilter.selectedOnly);
    }
}

void DebugOverlaySettings::ApplyTo(ProjectSettings& settings) const
{
    auto& view = settings.debugView;
    view.showColliders        = showColliders;
    view.showUIRects          = showUIRects;
    view.showTerrainCollision = showTerrainCollision;
    view.showWheelColliders   = showWheelColliders;
    view.colliderFilter       = colliderFilter;
    view.showContacts         = showContacts;
    view.showDecalBounds      = showDecalBounds;
    view.showNavMesh          = showNavMesh;
    view.showNavSensors       = showNavSensors;
    view.navMeshDrawMode      = static_cast<scene::NavMeshDrawMode>(std::clamp(navMeshDrawMode, 0, 4));
    view.navMeshDrawDistance  = navMeshDrawDistance;
    settings.render.plan.viewMode = static_cast<renderer::ViewMode>(viewMode);
}

void DebugOverlaySettings::CaptureFrom(const ProjectSettings& settings)
{
    const auto& view = settings.debugView;
    showColliders        = view.showColliders;
    showUIRects          = view.showUIRects;
    showTerrainCollision = view.showTerrainCollision;
    showWheelColliders   = view.showWheelColliders;
    colliderFilter       = view.colliderFilter;
    showContacts         = view.showContacts;
    showDecalBounds      = view.showDecalBounds;
    showNavMesh          = view.showNavMesh;
    showNavSensors       = view.showNavSensors;
    navMeshDrawMode      = static_cast<int>(view.navMeshDrawMode);
    navMeshDrawDistance  = view.navMeshDrawDistance;
    viewMode             = static_cast<int>(settings.render.plan.viewMode);
}

void FluidEditorSettings::ReflectShared(scene::IReflector& r)
{
    // 履歴・表示状態は個人状態の [fluid_editor_state] にあり、この節は共有の設定だけを持つ。
    util::ObjectScope scope(r, "fluid_editor");
    r.Field("follow_selection", followSelection);
}

void FluidEditorSettings::ReflectLocal(scene::IReflector& r)
{
    util::ObjectScope scope(r, "fluid_editor_state");
    {
        util::ObjectScope viewScope(r, "view");
        r.Field("loop", view.loop);
        r.Field("checker_background", view.checkerBackground);
        r.Field("show_overlays", view.showOverlays);
        r.Field("compare_baked", view.compareBaked);
        r.Field("show_volume_center_plane", view.showVolumeCenterPlane);
        r.Field("view_mode_chosen", view.viewModeChosen);
        r.Field("orbit_initialized", view.orbitInitialized);
        r.Field("quality", view.quality);
        r.Field("view_mode", view.viewMode);
        r.Field("center_plane", view.centerPlane);
        r.Field("gizmo", view.gizmo);
        r.Field("zoom", view.zoom);
        r.Field("pan_x", view.panX);
        r.Field("pan_y", view.panY);
        r.Field("yaw", view.yaw);
        r.Field("pitch", view.pitch);
        r.Field("outliner_width", view.outlinerWidth);
        r.Field("properties_width", view.propertiesWidth);
        r.Field("timeline_height", view.timelineHeight);
    }
    // 履歴は個人の作業状態。共有ファイルの [fluid_editor] と同名にすると、セクションごと差し替える重ね合わせが follow_selection を隠す。
    r.ListField("recent", recent);
}

void SceneCameraSettings::Reflect(scene::IReflector& r)
{
    {
        util::ObjectScope scope(r, "camera");
        r.Field("speed", speed);
        r.Field("sensitivity", sensitivity);
        r.Field("last_pos_x", lastPx);
        r.Field("last_pos_y", lastPy);
        r.Field("last_pos_z", lastPz);
        r.Field("last_rot_x", lastRx);
        r.Field("last_rot_y", lastRy);
        r.Field("last_rot_z", lastRz);
        r.Field("last_rot_w", lastRw);
        r.Field("orthographic", orthographic);
        r.Field("ortho_height", orthoHeight);
    }

    // ブックマークは固定 9 件。ファイルに無い・足りない分は現在の値を残す。
    std::vector<Bookmark> list(bookmarks.begin(), bookmarks.end());
    util::ObjectListField(r, "camera_bookmarks", list,
        [](scene::IReflector& element, Bookmark& bookmark) {
            element.Field("valid", bookmark.valid);
            element.Field("px", bookmark.px);
            element.Field("py", bookmark.py);
            element.Field("pz", bookmark.pz);
            element.Field("rx", bookmark.rx);
            element.Field("ry", bookmark.ry);
            element.Field("rz", bookmark.rz);
            element.Field("rw", bookmark.rw);
        });
    for (std::size_t i = 0; i < bookmarks.size() && i < list.size(); ++i) {
        bookmarks[i] = list[i];
    }
}

void SceneFileSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "scene");
    r.Field("last_path", lastPath);
    r.ListField("recent", recent);
}

void AssetBrowserSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "asset_browser");
    util::ObjectListField(r, "panels", panels,
        [](scene::IReflector& element, PanelState& panel) {
            element.Field("icon_size", panel.iconSize);
            element.Field("tree_width", panel.treeWidth);
            element.Field("view_mode", panel.viewMode);
            element.Field("sort_mode", panel.sortMode);
            element.UInt32Field("type_filter_mask", panel.typeFilterMask);
            element.Field("search_all_folders", panel.searchAllFolders);
            element.Field("tree_show_files", panel.treeShowFiles);
            element.Field("current_folder", panel.currentFolder);
        });
    r.ListField("bookmarks", bookmarks);
    util::ObjectListField(r, "folder_colors", folderColors,
        [](scene::IReflector& element, std::pair<std::string, unsigned int>& entry) {
            element.Field("path", entry.first);
            element.UInt32Field("color", entry.second);
        });
    r.UInt32ListField("recent_folder_colors", recentFolderColors);
}

void ConsoleSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "console");
    r.Field("show_debug", showDebug);
    r.Field("show_info", showInfo);
    r.Field("show_warn", showWarn);
    r.Field("show_error", showError);
    r.Field("auto_scroll", autoScroll);
    r.Field("collapse", collapse);
    r.Field("clear_on_play", clearOnPlay);
    r.Field("show_detail", showDetail);
    r.Field("detail_ratio", detailRatio);
}

void AnimationPreviewSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "animation_preview");
    r.Field("show_mesh", showMesh);
    r.Field("show_bones", showBones);
    r.Field("show_bone_names", showBoneNames);
    r.Field("show_trail", showTrail);
    r.Field("show_ghost", showGhost);
    r.Field("show_info", showInfo);
    r.Field("show_curves", showCurves);
    r.Field("show_root_motion", showRootMotion);
    r.Field("label_mode", labelMode);
    r.Field("ghost_offset", ghostOffset);
    r.Field("loop", loop);
    r.Field("speed", speed);
    r.Field("camera_yaw", cameraYaw);
    r.Field("camera_pitch", cameraPitch);
    r.Field("show_grid", showGrid);
    r.Field("show_ground_ring", showGroundRing);
    r.Field("wireframe", wireframe);
    r.Field("show_axis_gizmo", showAxisGizmo);
    r.Field("background", background);
    r.Field("fov", fov);
    r.Field("light_yaw", lightYaw);
}

void ProfilerSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "profiler");
    r.Field("performance_recording", performanceRecording);
    r.Field("script_recording", scriptRecording);
    r.Field("memory_recording", memoryRecording);
    r.Field("script_group", scriptGroup);
    r.Field("script_mode", scriptMode);
    r.Field("script_range", scriptRange);
    r.Field("script_name", scriptNameFilter);
    r.Field("script_type", scriptTypeFilter);
    r.Field("script_instance", scriptInstanceFilter);
    r.Field("script_callback", scriptCallbackFilter);
    r.Field("script_scene", scriptSceneFilter);
}

void PanelStateSettings::Reflect(scene::IReflector& r)
{
    {
        util::ObjectScope scope(r, "panels");
        util::ObjectListField(r, "visible", visibility,
            [](scene::IReflector& element, std::pair<std::string, bool>& entry) {
                element.Field("name", entry.first);
                element.Field("open", entry.second);
            });
    }
    {
        util::ObjectScope scope(r, "inspector_sections");
        util::ObjectListField(r, "states", inspectorSections,
            [](scene::IReflector& element, std::pair<uint32_t, bool>& entry) {
                element.UInt32Field("k", entry.first);
                element.Field("v", entry.second);
            });
    }
}

void SfxEditorSettings::Reflect(scene::IReflector& r)
{
    util::ObjectScope scope(r, "sfx_editor");
    r.Field("auto_preview", autoPreview);
}

} // namespace fbzz::editor
