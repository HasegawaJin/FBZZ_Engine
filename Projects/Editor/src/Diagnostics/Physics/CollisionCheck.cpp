/// @file    CollisionCheck.cpp
/// @brief   当たらない理由の説明文と、診断に渡す条件の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Editor/Diagnostics/Physics/CollisionCheck.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Project/ProjectRuntime.hpp>
#include <Physics/World/World.hpp>

namespace fbzz::editor {

namespace {

constexpr const char* CHECK_SHAPES =
    "If the models look like they touch, the collision shape is smaller than the model. Turn on Colliders in Overlays to compare."; ///< 形の大きさを見比べる案内。

} // namespace

const CollisionReason& DescribeCollisionVerdict(scene::CollisionVerdict verdict)
{
    static constexpr CollisionReason TOUCHING = {"TOUCHING", "They are touching and push each other.", nullptr};
    static constexpr CollisionReason OVERLAPPING_TRIGGER = {"OVERLAPPING_TRIGGER",
        "They overlap, but one of them is a trigger. A trigger only detects overlaps and never pushes.",
        "Turn off Is Trigger to make them collide."};
    static constexpr CollisionReason NO_COLLIDER = {"NO_COLLIDER", "There is no collider on the object or its children.",
        "Add a collider component."};
    static constexpr CollisionReason INACTIVE = {"INACTIVE", "The object that has the collider is inactive.",
        "Turn on the object and all of its parents."};
    static constexpr CollisionReason COLLIDER_DISABLED = {"COLLIDER_DISABLED", "The collider is turned off.",
        "Turn on Enabled of the collider."};
    static constexpr CollisionReason SHAPE_NOT_READY = {"SHAPE_NOT_READY", "The collision shape could not be built.",
        "Check that the mesh or terrain it is made from can be loaded."};
    static constexpr CollisionReason LAYERS_IGNORED = {"LAYERS_IGNORED",
        "The project settings make these two layers ignore each other.",
        "Change the layer of one object, or turn this pair on in the layer collision table of Project Settings."};
    static constexpr CollisionReason SAME_BODY = {"SAME_BODY", "Both belong to the same rigid body, so they never collide.",
        "Give one of them its own rigid body."};
    static constexpr CollisionReason BOTH_FIXED = {"BOTH_FIXED", "Neither of them can move. Two objects that do not move are not tested.",
        "Add a rigid body that is not static to the one that should move."};
    static constexpr CollisionReason SHAPES_NOT_SUPPORTED = {"SHAPES_NOT_SUPPORTED",
        "There is no collision test for this pair of shapes. Triangle meshes and terrain do not collide with each other.",
        "Change the moving one to a convex hull, a box, a sphere or a capsule."};
    static constexpr CollisionReason APART = {"APART", "They are apart.", CHECK_SHAPES};
    static constexpr CollisionReason NEAR_MISS = {"NEAR_MISS", "They are close, but the shapes do not touch.", CHECK_SHAPES};

    switch (verdict) {
    case scene::CollisionVerdict::TOUCHING:
        return TOUCHING;
    case scene::CollisionVerdict::OVERLAPPING_TRIGGER:
        return OVERLAPPING_TRIGGER;
    case scene::CollisionVerdict::NO_COLLIDER:
        return NO_COLLIDER;
    case scene::CollisionVerdict::INACTIVE:
        return INACTIVE;
    case scene::CollisionVerdict::COLLIDER_DISABLED:
        return COLLIDER_DISABLED;
    case scene::CollisionVerdict::SHAPE_NOT_READY:
        return SHAPE_NOT_READY;
    case scene::CollisionVerdict::LAYERS_IGNORED:
        return LAYERS_IGNORED;
    case scene::CollisionVerdict::SAME_BODY:
        return SAME_BODY;
    case scene::CollisionVerdict::BOTH_FIXED:
        return BOTH_FIXED;
    case scene::CollisionVerdict::SHAPES_NOT_SUPPORTED:
        return SHAPES_NOT_SUPPORTED;
    case scene::CollisionVerdict::APART:
        return APART;
    case scene::CollisionVerdict::NEAR_MISS:
        break;
    }
    return NEAR_MISS;
}

const char* ColliderTypeLabel(physics::ColliderType type)
{
    switch (type) {
    case physics::ColliderType::SPHERE:
        return "Sphere";
    case physics::ColliderType::AABB:
        return "Axis-aligned box";
    case physics::ColliderType::OBB:
        return "Box";
    case physics::ColliderType::CAPSULE:
        return "Capsule";
    case physics::ColliderType::CYLINDER:
        return "Cylinder";
    case physics::ColliderType::TRIANGLE_MESH:
        return "Triangle mesh";
    case physics::ColliderType::CONVEX_HULL:
        return "Convex hull";
    case physics::ColliderType::HEIGHT_FIELD:
        break;
    }
    return "Terrain";
}

scene::CollisionDiagnosis CheckCollision(EditorContext& ctx, scene::GameObject& a, scene::GameObject& b)
{
    scene::CollisionDiagnosisOptions options;
    options.layers = ctx.projectSettings.physics.collisionMatrix;
    options.simulating = ctx.playMode && !ctx.playMode->IsInEditor();
    if (options.simulating) {
        const physics::World& world = ctx.playMode->ActiveRuntime().GetPhysicsWorld();
        options.stepSeconds = Time::fixedDeltaTime / static_cast<float>(world.GetSubsteps());
    }
    return scene::DiagnoseCollision(*ctx.activeScene, a, b, options);
}

} // namespace fbzz::editor
