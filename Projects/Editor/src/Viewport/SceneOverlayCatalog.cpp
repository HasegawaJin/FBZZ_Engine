/// @file    SceneOverlayCatalog.cpp
/// @brief   Scene View に重ねる表示の一覧と、用途ごとの組み合わせの実体。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Editor/Viewport/SceneOverlayCatalog.hpp>
#include <Editor/EditorContext.hpp>

#include <algorithm>
#include <iterator>
#include <optional>

namespace fbzz::editor {

namespace {

constexpr const char* HEADING_STATE = "How it behaves"; ///< 当たり判定を、シミュレーションでの扱われ方で分ける小見出し。
constexpr const char* HEADING_SHAPE = "Shape"; ///< 当たり判定を、形の種類で分ける小見出し。

constexpr SceneOverlay OVERLAYS[] = {
    {"grid", "render.show_grid", "Grid", "Show Grid",
        "Grid display in the Scene View.",
        "Draws a grid on the ground plane.",
        SceneOverlayGroup::GENERAL, true, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showGrid; }},
    {"sceneIcons", "render.show_scene_icons", "Scene Icons", "Show Scene Icons",
        "Component icons in the Scene View (lights, cameras, audio sources, etc.). Turning them off also disables click selection of the icons.",
        "Icons of components without meshes, such as lights, cameras, and audio sources.\n"
        "Turning it off also stops click selection of icons.",
        SceneOverlayGroup::GENERAL, true, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showSceneIcons; }},
    {"scriptGizmos", "render.show_script_gizmos", "Script Gizmos", "Show Script Gizmos",
        "Draws the script's OnDrawGizmos / OnDrawGizmosSelected and debug.Draw* in the Scene View. Not shown in the Game View or in distributed builds.",
        "Draws the script's OnDrawGizmos / OnDrawGizmosSelected and debug.Draw*.\n"
        "Not shown in the Game View or distribution builds.",
        SceneOverlayGroup::GENERAL, true, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showScriptGizmos; }},
    {"uiRects", "render.show_ui_rects", "UI Rects", "Show UI Rects",
        "Overlays UI element hit rectangles and pivots on the Canvas. Tells apart whether a click misses because of the rectangle or the order.",
        "Overlays UI element hit rectangles and pivots on the Canvas.",
        SceneOverlayGroup::GENERAL, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showUIRects; }},
    {"stats", "render.show_stats", "Stats", "Show Stats",
        "Shows rendering and culling statistics in the Scene / Game Viewport.",
        "Shows drawing and culling statistics for each view in the Scene / Game View.",
        SceneOverlayGroup::GENERAL, true, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showStats; }},
    {"colliders", "render.show_colliders", "Colliders", "Show Colliders",
        "Draws Collider shapes as lines at the place the physics uses. The first step to tell whether 'it does not hit' is caused by the shape or the layer. "
        "Parts hidden behind objects are faint. Colors follow render.collider_* : static, moving, sleeping, trigger, character. Selected objects are brighter.",
        "Draws the shapes the physics uses. Parts hidden behind objects are faint, and selected objects are brighter.\n"
        "Select two objects to see in the Inspector why they do or do not collide.",
        SceneOverlayGroup::COLLISION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showColliders; }},
    {"colliderStatic", "render.collider_static", "Does not move", "Colliders: Static",
        "Includes colliders that never move (no rigid body, or a static one) in the Colliders overlay.",
        "Walls and floors: no rigid body, or a static one.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.staticBodies; },
        HEADING_STATE, scene::ColliderDebugColor(scene::ColliderDebugState::STATIC)},
    {"colliderMoving", "render.collider_moving", "Moving", "Colliders: Moving",
        "Includes colliders of rigid bodies that are being simulated in the Colliders overlay.",
        "Rigid bodies that are being simulated now.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.movingBodies; },
        HEADING_STATE, scene::ColliderDebugColor(scene::ColliderDebugState::MOVING)},
    {"colliderSleeping", "render.collider_sleeping", "Sleeping", "Colliders: Sleeping",
        "Includes colliders of rigid bodies that came to rest and stopped being simulated in the Colliders overlay.",
        "Rigid bodies that came to rest. They wake up when something touches them.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.sleepingBodies; },
        HEADING_STATE, scene::ColliderDebugColor(scene::ColliderDebugState::SLEEPING)},
    {"colliderTriggers", "render.collider_triggers", "Trigger", "Colliders: Triggers",
        "Includes triggers, which only detect overlaps, in the Colliders overlay.",
        "Only detects overlaps. Nothing bounces off it.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.triggers; },
        HEADING_STATE, scene::ColliderDebugColor(scene::ColliderDebugState::TRIGGER)},
    {"colliderCharacters", "render.collider_characters", "Character", "Colliders: Characters",
        "Includes colliders moved by a CharacterController in the Colliders overlay.",
        "Moved by a CharacterController.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.characters; },
        HEADING_STATE, scene::ColliderDebugColor(scene::ColliderDebugState::CHARACTER)},
    {"colliderPrimitives", "render.collider_primitives", "Boxes and rounds", "Colliders: Primitives",
        "Includes boxes, spheres, capsules and cylinders in the Colliders overlay.",
        "Boxes, spheres, capsules and cylinders.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.primitives; },
        HEADING_SHAPE},
    {"colliderHulls", "render.collider_hulls", "Convex hull", "Colliders: Convex Hulls",
        "Includes convex hulls in the Colliders overlay.",
        "The shape wrapped around a mesh. Dents are filled in.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.convexHulls; },
        HEADING_SHAPE},
    {"colliderMeshes", "render.collider_meshes", "Triangle mesh", "Colliders: Meshes",
        "Includes triangle meshes in the Colliders overlay. Corners are solid and the triangles inside the faces are faint.",
        "Corners are solid. The triangles inside the faces are faint and appear near the camera.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.meshes; },
        HEADING_SHAPE},
    {"colliderTerrain", "render.collider_terrain", "Terrain", "Colliders: Terrain",
        "Includes terrain in the Colliders overlay. The grid gets coarser with distance; near the camera it is the exact collision triangles.",
        "The grid gets coarser with distance. Near the camera it shows the exact collision triangles.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.terrain; },
        HEADING_SHAPE},
    {"colliderWheels", "render.collider_wheels", "Wheels", "Colliders: Wheels",
        "Includes tires and suspension travel in the Colliders overlay.",
        "Tires at the shortest suspension length, and faintly at the longest.",
        SceneOverlayGroup::COLLISION, true, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.wheels; },
        HEADING_SHAPE, scene::WHEEL_DEBUG_COLOR},
    {"colliderSelectedOnly", "render.collider_selected_only", "Colliders: Selected Only", "Colliders: Selected Only",
        "Restricts the Colliders overlay to the selected objects and their children.",
        "Draws only the selected objects and their children.",
        SceneOverlayGroup::COLLISION, false, "colliders",
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.colliderFilter.selectedOnly; }},
    {"terrainCollision", "render.show_terrain_collision", "Terrain only", "Show Terrain Collision",
        "Draws the terrain collision shapes while Colliders is off. Colliders already includes them.",
        "Draws only the terrain collision while Colliders is off.",
        SceneOverlayGroup::COLLISION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showTerrainCollision; },
        nullptr, {0.0f, 0.0f, 0.0f, 0.0f}, "colliders"},
    {"wheelColliders", "render.show_wheel_colliders", "Wheels only", "Show Wheel Colliders",
        "Draws tire radius and width, and the travel of active suspension while Colliders is off. Colliders already includes them.",
        "Draws only the tires and suspension travel while Colliders is off.",
        SceneOverlayGroup::COLLISION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showWheelColliders; },
        nullptr, {0.0f, 0.0f, 0.0f, 0.0f}, "colliders"},
    {"contacts", "render.show_contacts", "Contact points", "Show Contact Points",
        "Draws the contact points the physics solved last: position, the direction that pushes the objects apart and the penetration depth (red). Purple = trigger. "
        "Empty while not playing, and for objects that are asleep on something that does not move.",
        "Draws where objects touch and the direction they are pushed. Red is how deep they overlap, purple is a trigger.\n"
        "Only while playing. Objects that came to rest are not drawn.",
        SceneOverlayGroup::PHYSICS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showContacts; }},
    {"constraints", "render.show_constraints", "Constraints", "Show Constraints",
        "Draws physics constraints. While editing, they are drawn from the JointComponent settings (anchor, axis, limits).",
        "Draws physics constraints. While editing, draws from the JointComponent settings (anchor, axis, range of motion).",
        SceneOverlayGroup::PHYSICS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showConstraints; }},
    {"rigidBodies", "render.show_rigid_bodies", "Rigid Bodies", "Show Rigid Bodies",
        "Draws the velocity of the selected rigid body (position after 1 second), its angular velocity and its center of mass.",
        "Draws the velocity (reach point after 1 second), angular velocity, and center of mass of the selected rigid body.",
        SceneOverlayGroup::PHYSICS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showRigidBodies; }},
    {"ragdoll", "render.show_ragdoll", "Ragdoll", "Show Ragdoll",
        "Draws ragdoll rigid bodies, joint limits and contact points. Joints pinned at the torque limit turn red, so you can see by position where force was insufficient.",
        "Overlays rigid bodies, joint ranges of motion, and contact points. Red joints are overpowered.",
        SceneOverlayGroup::PHYSICS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showRagdoll; }},
    {"physicsVolumes", "render.show_physics_volumes", "Physics Volumes", "Show Physics Volumes",
        "Draws VolumeComponent trigger shapes, the direction of effects (gravity, vortex, blast, time, magnetic field) and the remaining duration. Volumes with no trigger or an undeterminable shape are shown in red.",
        "Draws VolumeComponent trigger shapes, effect directions, and the remaining duration (ring on the top face).\n"
        "Blue = gravity / purple = vortex / orange = blast / yellow-green = time (dashed line is constant speed) / pink = magnetic field.\n"
        "A red × means no trigger; a red diagonal means a shape that cannot be judged (Box / Mesh / convex hull).",
        SceneOverlayGroup::PHYSICS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showPhysicsVolumes; }},
    {"skeleton", "render.show_skeleton", "Skeleton", "Show Skeleton",
        "Draws skeleton bones. Compare the picture against the numbers from animation_get_pose.",
        "Draws the bones of animated characters.",
        SceneOverlayGroup::ANIMATION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showSkeleton; }},
    {"skeletonSelectedOnly", "render.skeleton_selected_only", "Skeleton: Selected Only", "Skeleton: Selected Only",
        "Restricts the skeleton display to the selected character only.",
        "Draws only the bones of the selected character.",
        SceneOverlayGroup::ANIMATION, true, "skeleton",
        [](EditorContext& ctx) -> bool& { return ctx.skeletonSelectedOnly; }},
    {"ikChains", "render.show_ik", "IK Chains", "Show IK Chains",
        "Draws the chain, target and pole of an IKSolver.",
        "Draws IKSolver chains, targets (red), and poles (yellow).",
        SceneOverlayGroup::ANIMATION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showIK; }},
    {"springBones", "render.show_spring_bones", "Spring Bones", "Show Spring Bones",
        "Draws the swaying bones and colliders of a SpringBone.",
        "Draws SpringBone swaying bones and colliders.",
        SceneOverlayGroup::ANIMATION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showSpringBones; }},
    {"attachments", "render.show_attachments", "Attachments", "Show Attachments",
        "Draws lines to the follow targets of SocketAttachment / TransformConstraint.",
        "Draws lines to the follow targets of SocketAttachment / TransformConstraint.",
        SceneOverlayGroup::ANIMATION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showAttachments; }},
    {"vfxGizmos", "render.show_vfx_gizmos", "VFX Gizmos", "Show VFX Gizmos",
        "Draws emitter spawn shapes and initial velocities. For flow fields, see render.show_flow_fields.",
        "Draws emitter shapes and initial velocities.",
        SceneOverlayGroup::EFFECTS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showVFXGizmos; }},
    {"vfxPaths", "render.show_vfx_paths", "VFX Paths", "Show VFX Paths",
        "Draws the paths of the selected Trail / MeshTrail / LineRenderer / VFXLine / VFXBeam.",
        "Draws the paths and sample points of the selected Trail / MeshTrail / LineRenderer / VFXLine / VFXBeam.",
        SceneOverlayGroup::EFFECTS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showVFXPaths; }},
    {"flowFields", "render.show_flow_fields", "Flow Fields", "Show Flow Fields",
        "Draws the effective range of FlowFields (sphere / Baked box), a dashed sphere at 50% influence, and the flow direction. Fields with channels restricted are dashed; Baked fields whose velocity PNG cannot be read get a red diagonal line.",
        "Draws the range a FlowField affects and the flow direction. The dashed inner sphere is 50% influence.\n"
        "Fields with narrowed channels are dashed; a Baked field whose velocity PNG cannot be read has a red diagonal.",
        SceneOverlayGroup::EFFECTS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showFlowFields; }},
    {"flowSamples", "render.show_flow_samples", "Flow Samples", "Show Flow Samples",
        "Draws the effective flow velocity (ambient flow plus all overlapping fields) as arrows at grid points. Color shows speed (blue to red for 0-10 m/s). The range is the selected FlowField, or in front of the camera if none is selected.",
        "Draws the actual flow velocity (sum of the field overlapped with the ambient flow) at grid points as arrows. Color is speed (blue→red = 0 to 10 m/s).\n"
        "The range is the selected FlowField, or in front of the camera if none.",
        SceneOverlayGroup::EFFECTS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showFlowSamples; }},
    {"waterFlow", "render.show_water_flow", "Water Flow", "Show Water Flow",
        "Draws the extent of all WaterComponents, water flow (arrows on the wave surface), vortices and the buoyancy depth (dashed). Unlike the selected-only water gizmo, this is shown regardless of selection.",
        "Draws the extent of all water surfaces, currents (arrows on the wave surface), vortices (purple), and the depth buoyancy reaches (dashed).\n"
        "Uses the water-area outline shared by rendering and physics.",
        SceneOverlayGroup::EFFECTS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showWaterFlow; }},
    {"particleOverdraw", "render.particle_overdraw_view", "Particle Overdraw", "Particle Overdraw View",
        "Overrides the view with a heatmap of particle overlap counts. The real cost of particles depends on the number of painted pixels, not the particle count, but the overlap cannot be read from the normal picture.",
        "Overwrites the overlap count of particles with a heat map.",
        SceneOverlayGroup::EFFECTS, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.render.particles.overdrawView; }},
    {"navMesh", "render.show_navmesh", "NavMesh", "Show NavMesh",
        "Draws the walkable surface of the NavMesh. When navmesh_find_path returns found=false, where the hole is can only be seen in the picture. Also available in the Play Scene View.",
        "Draws the surface the AI can walk on.",
        SceneOverlayGroup::NAVIGATION, true, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showNavMesh; }},
    {"aiSensors", "render.show_nav_sensors", "AI Sensors", "Show AI Sensors",
        "Draws the sight and hearing range of a NavMeshSensor. Tells apart whether 'the enemy does not notice' is caused by the sensor range or by a BT condition.",
        "Draws the sight and hearing range of the AI.",
        SceneOverlayGroup::NAVIGATION, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showNavSensors; }},
    {"lightRange", "render.show_light_range", "Light Range", "Show Light Range",
        "Draws the influence range of lights. Tells apart whether 'too dark' is caused by range or intensity.",
        "Draws how far each light reaches.",
        SceneOverlayGroup::RENDERING, true, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showLightRange; }},
    {"decalBounds", "render.show_decal_bounds", "Decal Bounds", "Show Decal Bounds",
        "Draws the projection box of decals.",
        "Draws the projection box and direction of decals.",
        SceneOverlayGroup::RENDERING, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.debugView.showDecalBounds; }},
    {"terrainBounds", "render.show_terrain_bounds", "Terrain Bounds", "Show Terrain Bounds",
        "Draws the Terrain extent as a box.",
        "Draws the Terrain extent (±maxHeight) as a box.",
        SceneOverlayGroup::RENDERING, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showTerrainBounds; }},
    {"lodBounds", "render.show_lod_bounds", "LOD Bounds", "Show LOD Bounds",
        "Draws the LODGroup bounding sphere in the color of the current LOD level.",
        "Draws the LODGroup decision sphere. The color is the current LOD level.",
        SceneOverlayGroup::RENDERING, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.showLODBounds; }},
    {"shadowCascades", "render.show_shadow_cascades", "Shadow Cascades", "Show Shadow Cascades",
        "Colors the screen by shadow cascade number. Shows where the shadow resolution changes.",
        "Colors the cascade numbers.",
        SceneOverlayGroup::RENDERING, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.render.shadow.debugVisualizeCascades; }},
    {"lightClusters", "render.show_light_clusters", "Light Clusters", "Show Light Clusters",
        "Shows the number of lights per cluster as a heat map (Forward+ / Deferred+). Red areas are expensive to light.",
        "Shows the number of lights per cluster as a heat map (Forward+ / Deferred+).",
        SceneOverlayGroup::RENDERING, false, nullptr,
        [](EditorContext& ctx) -> bool& { return ctx.projectSettings.render.clustered.debugHeatmap; }},
};

/// @note どの組み合わせでも出しておくもの。位置の目安が無いと、重ねた表示がどこのものか分からなくなる。
constexpr std::string_view BASE_KEYS[] = {"grid", "sceneIcons", "scriptGizmos"};
constexpr std::string_view COLLISION_KEYS[] = {"colliders", "contacts", "constraints", "rigidBodies", "physicsVolumes"};
constexpr std::string_view AI_KEYS[] = {"navMesh", "aiSensors"};
constexpr std::string_view RENDER_LOAD_KEYS[] = {"stats", "lodBounds", "lightClusters"};

constexpr SceneOverlayPreset PRESETS[] = {
    {"standard", "Standard view", "Back to what is usually shown."},
    {"collision", "Check collision", "Shows collision shapes, contact points, constraints, rigid bodies and physics volumes."},
    {"ai", "Check AI", "Shows where the AI can walk and what it can sense."},
    {"render_load", "Check drawing cost", "Shows statistics, the current LOD levels and how many lights overlap."},
    {"none", "Hide everything", "Hides every overlay, including the grid and icons."},
};

template<size_t Count>
bool Contains(const std::string_view (&keys)[Count], std::string_view key)
{
    return std::find(std::begin(keys), std::end(keys), key) != std::end(keys);
}

/// @brief 組み合わせのとおりなら、この表示を出すか。
/// @return 出すなら true。知らない組み合わせなら空。
std::optional<bool> VisibleInPreset(const SceneOverlay& overlay, std::string_view presetId)
{
    if (presetId == "standard") {
        return overlay.standard;
    }
    if (presetId == "none") {
        return false;
    }
    const bool base = Contains(BASE_KEYS, overlay.key);
    if (presetId == "collision") {
        return base || Contains(COLLISION_KEYS, overlay.key);
    }
    if (presetId == "ai") {
        return base || Contains(AI_KEYS, overlay.key);
    }
    if (presetId == "render_load") {
        return base || Contains(RENDER_LOAD_KEYS, overlay.key);
    }
    return std::nullopt;
}

} // namespace

std::span<const SceneOverlay> SceneOverlays()
{
    return OVERLAYS;
}

const char* SceneOverlayGroupLabel(SceneOverlayGroup group)
{
    switch (group) {
    case SceneOverlayGroup::GENERAL:
        return "General display";
    case SceneOverlayGroup::COLLISION:
        return "Collision shapes";
    case SceneOverlayGroup::PHYSICS:
        return "Physics";
    case SceneOverlayGroup::ANIMATION:
        return "Animation";
    case SceneOverlayGroup::EFFECTS:
        return "Effects";
    case SceneOverlayGroup::NAVIGATION:
        return "Navigation";
    default:
        return "Rendering";
    }
}

std::span<const SceneOverlayPreset> SceneOverlayPresets()
{
    return PRESETS;
}

const SceneOverlay* FindSceneOverlay(std::string_view key)
{
    const auto found = std::find_if(std::begin(OVERLAYS), std::end(OVERLAYS),
        [key](const SceneOverlay& overlay) { return key == overlay.key; });
    return found != std::end(OVERLAYS) ? &*found : nullptr;
}

int CountHiddenColliderKinds(EditorContext& ctx)
{
    return static_cast<int>(std::count_if(std::begin(OVERLAYS), std::end(OVERLAYS), [&](const SceneOverlay& overlay) {
        return overlay.group == SceneOverlayGroup::COLLISION && overlay.heading != nullptr && !overlay.value(ctx);
    }));
}

int CountExtraSceneOverlays(EditorContext& ctx)
{
    // 親の描き方を変えるだけの項目は、それだけでは何も重ねないので数えない。
    return static_cast<int>(std::count_if(std::begin(OVERLAYS), std::end(OVERLAYS),
        [&](const SceneOverlay& overlay) { return overlay.parentKey == nullptr && !overlay.standard && overlay.value(ctx); }));
}

bool ApplySceneOverlayPreset(EditorContext& ctx, std::string_view presetId)
{
    if (!VisibleInPreset(OVERLAYS[0], presetId)) {
        return false;
    }
    for (const SceneOverlay& overlay : OVERLAYS) {
        // 親の描き方を変えるだけの項目は、出す・消すとは別の好みなので触らない。
        if (overlay.parentKey == nullptr) {
            overlay.value(ctx) = VisibleInPreset(overlay, presetId).value_or(false);
        }
    }
    return true;
}

bool IsSceneOverlayPresetActive(EditorContext& ctx, std::string_view presetId)
{
    return std::all_of(std::begin(OVERLAYS), std::end(OVERLAYS), [&](const SceneOverlay& overlay) {
        return overlay.parentKey != nullptr || VisibleInPreset(overlay, presetId) == overlay.value(ctx);
    });
}

} // namespace fbzz::editor
