/// @file    ProfilerGroups.cpp
/// @brief   計測区間と描画パスの名前から、大分類の中の区分を決める対応表。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Profiler/ProfilerGroups.hpp>

#include <algorithm>
#include <iterator>

namespace fbzz::editor::detail {
namespace {

using Group = ProfilerGroupId;
using Category = ProfilerCategoryId;

/// @brief 0xRRGGBB を、不透明な 0xAABBGGRR (ImGui の色) へ並べ替える。
constexpr uint32_t GroupColor(uint32_t rgb)
{
    return 0xFF000000u | ((rgb & 0x0000FFu) << 16) | (rgb & 0x00FF00u) | ((rgb & 0xFF0000u) >> 16);
}

constexpr ProfilerGroup GROUPS[] = {
    {Group::RENDER_PREPARE, Category::RENDERING, "Preparing the scene", GroupColor(0x8FA8C8)},
    {Group::RENDER_CULLING, Category::RENDERING, "Culling", GroupColor(0x5FC4B8)},
    {Group::RENDER_SHADOWS, Category::RENDERING, "Shadows", GroupColor(0x9A86E8)},
    {Group::RENDER_OPAQUE, Category::RENDERING, "Opaque objects", GroupColor(0x5291FF)},
    {Group::RENDER_LIGHTING, Category::RENDERING, "Lighting and reflections", GroupColor(0xF0C454)},
    {Group::RENDER_TRANSPARENT, Category::RENDERING, "Transparent and effects", GroupColor(0x58C878)},
    {Group::RENDER_RAY_TRACING, Category::RENDERING, "Ray tracing", GroupColor(0xE86A8A)},
    {Group::RENDER_POST, Category::RENDERING, "Screen effects", GroupColor(0xF2974C)},
    {Group::RENDER_OVERLAY, Category::RENDERING, "UI and debug lines", GroupColor(0xB8C4D4)},
    {Group::RENDER_GRAPH, Category::RENDERING, "Planning passes", GroupColor(0x7088A8)},
    {Group::RENDER_SUBMIT, Category::RENDERING, "Sending commands", GroupColor(0xC58BD8)},
    {Group::PHYSICS_STEP, Category::PHYSICS, "Finding and solving contacts"},
    {Group::PHYSICS_SYNC, Category::PHYSICS, "Exchange with the scene"},
    {Group::PHYSICS_RAGDOLL, Category::PHYSICS, "Ragdoll"},
    {Group::PHYSICS_CLOTH, Category::PHYSICS, "Cloth"},
    {Group::PHYSICS_TERRAIN, Category::PHYSICS, "Terrain surface"},
    {Group::SCRIPT_UPDATE, Category::SCRIPTS, "Update"},
    {Group::SCRIPT_FIXED, Category::SCRIPTS, "FixedUpdate"},
    {Group::SCRIPT_LATE, Category::SCRIPTS, "LateUpdate"},
    {Group::SCRIPT_TRANSFER, Category::SCRIPTS, "Exchange with the engine"},
    {Group::ANIMATION_POSE, Category::ANIMATION, "Poses"},
    {Group::ANIMATION_CORRECT, Category::ANIMATION, "IK and swaying bones"},
    {Group::ANIMATION_DIRECT, Category::ANIMATION, "Camera and sequences"},
    {Group::EFFECT_PARTICLES, Category::EFFECTS, "Particles"},
    {Group::EFFECT_WATER, Category::EFFECTS, "Water simulation"},
    {Group::EFFECT_ENVIRONMENT, Category::EFFECTS, "Weather and wind"},
    {Group::AI_NAVIGATION, Category::AI, "Paths"},
    {Group::AI_DECISION, Category::AI, "Sensing and decisions"},
    {Group::SCENE_TRANSFORM, Category::SCENE, "Transform"},
    {Group::SCENE_LIFECYCLE, Category::SCENE, "Creating and destroying"},
    {Group::ASSET_STREAMING, Category::ASSETS, "Loading"},
    {Group::ASSET_RELOAD, Category::ASSETS, "Hot reload"},
    {Group::ASSET_SCENE_COPY, Category::ASSETS, "Copying scenes and prefabs"},
    {Group::EDITOR_PANELS, Category::EDITOR, "Panels"},
    {Group::EDITOR_INSPECTOR, Category::EDITOR, "Inspector"},
    {Group::EDITOR_ASSETS, Category::EDITOR, "Asset Browser"},
    {Group::EDITOR_VIEWPORT, Category::EDITOR, "Scene View tools"},
    {Group::EDITOR_AUTHORING, Category::EDITOR, "Terrain and world editing"},
    {Group::WAIT_GPU, Category::WAITING, "GPU"},
    {Group::WAIT_WORKERS, Category::WAITING, "Parallel jobs"},
};
static_assert(std::size(GROUPS) == PROFILER_GROUP_COUNT);

struct GroupRule {
    std::string_view name; ///< 照合する区間名・所有者名・パス名。
    Group group; ///< 一致したときの区分。
};

/// @note 所有者の区分と異なる区間だけを、区間名の完全一致で先に決める。
constexpr GroupRule GROUP_BY_SCOPE[] = {
    {"DX12Frame::Present", Group::WAIT_GPU},
    {"DX12Frame::WaitForFence", Group::WAIT_GPU},
    {"EditorApp::RenderGameView", Group::RENDER_PREPARE},
    {"EditorApp::RenderSceneView", Group::RENDER_PREPARE},
    {"LateScriptSystem::NativeCrowdTransfer", Group::SCRIPT_TRANSFER},
    {"LateScriptSystem::NativePoseTransfer", Group::SCRIPT_TRANSFER},
    {"RenderSystem::ComputeShadowBounds", Group::RENDER_SHADOWS},
    {"RenderSystem::DirectionalShadowCache", Group::RENDER_SHADOWS},
    {"Scheduler main wait", Group::WAIT_WORKERS},
    {"Scheduler queue wait", Group::WAIT_WORKERS},
    {"ScriptSystem::OwnedJobs", Group::SCRIPT_TRANSFER},
    {"ScriptSystem::Prepare", Group::SCRIPT_TRANSFER},
    {"ScriptSystem::Snapshot", Group::SCRIPT_TRANSFER},
    {"ThreadedRenderer::Flush", Group::WAIT_GPU},
    {"ThreadedRenderer::PacketAcceptance", Group::WAIT_GPU},
    {"ThreadedRenderer::PacketCompletionWait", Group::WAIT_GPU},
    {"ThreadedRenderer::SubmitCommandsBackpressure", Group::WAIT_GPU},
    {"ThreadedRenderer::WaitForCpuFrame", Group::WAIT_GPU},
};

/// @note 所有者は区間名の最初の `::` または `.` より前。
constexpr GroupRule GROUP_BY_SCOPE_OWNER[] = {
    {"AnimatorSystem", Group::ANIMATION_POSE},
    {"AssetBrowser", Group::EDITOR_ASSETS},
    {"AssetStreamer", Group::ASSET_STREAMING},
    {"BehaviorTreeSystem", Group::AI_DECISION},
    {"BillboardSystem", Group::RENDER_PREPARE},
    {"CameraRigSystem", Group::ANIMATION_DIRECT},
    {"ClothRenderSystem", Group::RENDER_PREPARE},
    {"ClothSystem", Group::PHYSICS_CLOTH},
    {"ConstraintSystem", Group::ANIMATION_CORRECT},
    {"CullOccludedMeshes", Group::RENDER_CULLING},
    {"DX12Frame", Group::RENDER_SUBMIT},
    {"DirectionalShadowBake", Group::RENDER_SHADOWS},
    {"EditorViewport", Group::EDITOR_VIEWPORT},
    {"FixedScriptSystem", Group::SCRIPT_FIXED},
    {"FlowFieldSystem", Group::EFFECT_ENVIRONMENT},
    {"FlushDestroyQueueSystem", Group::SCENE_LIFECYCLE},
    {"ForwardOpaque", Group::RENDER_OPAQUE},
    {"Graphics", Group::RENDER_GRAPH},
    {"HotReload", Group::ASSET_RELOAD},
    {"IKSystem", Group::ANIMATION_CORRECT},
    {"Inspector", Group::EDITOR_INSPECTOR},
    {"InstanceDraw", Group::RENDER_OPAQUE},
    {"InstanceVisibility", Group::RENDER_CULLING},
    {"LODSystem", Group::RENDER_PREPARE},
    {"LateScriptSystem", Group::SCRIPT_LATE},
    {"LifetimeSystem", Group::SCENE_LIFECYCLE},
    {"LightFlickerSystem", Group::EFFECT_ENVIRONMENT},
    {"ManagedHotReload", Group::ASSET_RELOAD},
    {"Meshlet", Group::RENDER_CULLING},
    {"NativePoseTransfer", Group::SCRIPT_TRANSFER},
    {"NavMeshBakeSystem", Group::AI_NAVIGATION},
    {"NavMeshPatrolSystem", Group::AI_NAVIGATION},
    {"NavMeshSensorSystem", Group::AI_DECISION},
    {"NavigationSystem", Group::AI_NAVIGATION},
    {"ParticleSimulationSystem", Group::EFFECT_PARTICLES},
    {"PhysicsSystem", Group::PHYSICS_SYNC},
    {"PlayClone", Group::ASSET_SCENE_COPY},
    {"Prefab", Group::ASSET_SCENE_COPY},
    {"PresentationSystem", Group::RENDER_PREPARE},
    {"PunctualStaticShadowCache", Group::RENDER_SHADOWS},
    {"RagdollContacts", Group::PHYSICS_RAGDOLL},
    {"RagdollRig", Group::PHYSICS_RAGDOLL},
    {"RagdollStandingControl", Group::PHYSICS_RAGDOLL},
    {"RagdollSystem", Group::PHYSICS_RAGDOLL},
    {"Render", Group::RENDER_OPAQUE},
    {"RenderPipeline", Group::RENDER_GRAPH},
    {"RenderSceneExtractor", Group::RENDER_PREPARE},
    {"RenderSystem", Group::RENDER_PREPARE},
    {"Renderer", Group::RENDER_SUBMIT},
    {"ResolveMeshPath", Group::ASSET_STREAMING},
    {"RuntimeMeshSystem", Group::RENDER_PREPARE},
    {"Scene", Group::SCENE_LIFECYCLE},
    {"SceneManager", Group::SCENE_LIFECYCLE},
    {"SceneSave", Group::ASSET_SCENE_COPY},
    {"ScriptSystem", Group::SCRIPT_UPDATE},
    {"ScriptTerrain", Group::SCRIPT_TRANSFER},
    {"SelectionMask", Group::RENDER_OVERLAY},
    {"SequenceSystem", Group::ANIMATION_DIRECT},
    {"ShadowStaticCache", Group::RENDER_SHADOWS},
    {"ShadowVisibility", Group::RENDER_SHADOWS},
    {"SkyLightBake", Group::RENDER_LIGHTING},
    {"SplineSystem", Group::ANIMATION_DIRECT},
    {"SpringBoneSystem", Group::ANIMATION_CORRECT},
    {"Standalone", Group::ASSET_STREAMING},
    {"Terrain", Group::RENDER_OPAQUE},
    {"TerrainAuthoring", Group::EDITOR_AUTHORING},
    {"TerrainMeshlet", Group::RENDER_OPAQUE},
    {"TerrainStrip", Group::RENDER_OPAQUE},
    {"TerrainSurfaceQuery", Group::PHYSICS_TERRAIN},
    {"TerrainTool", Group::EDITOR_AUTHORING},
    {"ThreadedRenderer", Group::RENDER_SUBMIT},
    {"Transform", Group::SCENE_TRANSFORM},
    {"TransformSystem", Group::SCENE_TRANSFORM},
    {"UIPass", Group::RENDER_OVERLAY},
    {"VFXBeamSystem", Group::EFFECT_PARTICLES},
    {"VFXLineSystem", Group::EFFECT_PARTICLES},
    {"VFXSystem", Group::EFFECT_PARTICLES},
    {"ViewOcclusion", Group::RENDER_CULLING},
    {"WaterInteractionSystem", Group::EFFECT_WATER},
    {"WaterPrepare", Group::RENDER_TRANSPARENT},
    {"WaterRender", Group::RENDER_TRANSPARENT},
    {"WaterRipple", Group::RENDER_TRANSPARENT},
    {"WaterSystem", Group::EFFECT_WATER},
    {"WeatherSystem", Group::EFFECT_ENVIRONMENT},
    {"WorldPcg", Group::EDITOR_AUTHORING},
    {"physics", Group::PHYSICS_STEP},
};

/// @note 描画パスの正式名。Graphics/Frame/View/RenderPassNames.hpp と各パスの Name() が決めた名前に合わせる。
constexpr GroupRule RENDER_PASSES[] = {
    {"AnimationSkinningCompute", Group::RENDER_PREPARE},
    {"AnimatorDebug", Group::RENDER_OVERLAY},
    {"AttachmentDebug", Group::RENDER_OVERLAY},
    {"AutoExposure", Group::RENDER_POST},
    {"BakedBoneReplay", Group::RENDER_PREPARE},
    {"Bloom", Group::RENDER_POST},
    {"BoundsDebug", Group::RENDER_OVERLAY},
    {"BuildOcclusionHiZ", Group::RENDER_CULLING},
    {"ClusterLightCull", Group::RENDER_LIGHTING},
    {"Composite", Group::RENDER_POST},
    {"ConstraintDebug", Group::RENDER_OVERLAY},
    {"ContactShadows", Group::RENDER_SHADOWS},
    {"CullOccludedMeshes", Group::RENDER_CULLING},
    {"DebugColliders", Group::RENDER_OVERLAY},
    {"DebugDecalBounds", Group::RENDER_OVERLAY},
    {"Decal", Group::RENDER_OPAQUE},
    {"DecalDepthCopy", Group::RENDER_OPAQUE},
    {"DeferredDepthCopy", Group::RENDER_OPAQUE},
    {"DeferredForwardOpaque", Group::RENDER_OPAQUE},
    {"DeferredForwardTransparent", Group::RENDER_TRANSPARENT},
    {"DeferredGBuffer", Group::RENDER_OPAQUE},
    {"DeferredLighting", Group::RENDER_LIGHTING},
    {"DeferredOpaqueDepth", Group::RENDER_OPAQUE},
    {"DeferredSkinnedForward", Group::RENDER_OPAQUE},
    {"DepthPrePass", Group::RENDER_OPAQUE},
    {"FXAA", Group::RENDER_POST},
    {"FiberForward", Group::RENDER_OPAQUE},
    {"FlowFieldDebug", Group::RENDER_OVERLAY},
    {"FlowSampleDebug", Group::RENDER_OVERLAY},
    {"ForwardOpaque", Group::RENDER_OPAQUE},
    {"ForwardTransparent", Group::RENDER_TRANSPARENT},
    {"FroxelFog", Group::RENDER_LIGHTING},
    {"GTAO", Group::RENDER_LIGHTING},
    {"GridDebug", Group::RENDER_OVERLAY},
    {"IBLBrdfBake", Group::RENDER_LIGHTING},
    {"IKDebug", Group::RENDER_OVERLAY},
    {"LensFlare", Group::RENDER_POST},
    {"LightCookie", Group::RENDER_LIGHTING},
    {"LightRangeDebug", Group::RENDER_OVERLAY},
    {"MotionBlur", Group::RENDER_POST},
    {"NavMeshDebug", Group::RENDER_OVERLAY},
    {"ObjectMask", Group::RENDER_OVERLAY},
    {"Particle", Group::RENDER_TRANSPARENT},
    {"ParticleOverdraw", Group::RENDER_OVERLAY},
    {"ParticleReactive", Group::RENDER_TRANSPARENT},
    {"PhysicsVolumeDebug", Group::RENDER_OVERLAY},
    {"RagdollDebug", Group::RENDER_OVERLAY},
    {"RayDebug", Group::RENDER_RAY_TRACING},
    {"RayDebugCopy", Group::RENDER_RAY_TRACING},
    {"RayGameSpatial", Group::RENDER_RAY_TRACING},
    {"RayGameTemporal", Group::RENDER_RAY_TRACING},
    {"RayPathColor", Group::RENDER_RAY_TRACING},
    {"RayPathResolve", Group::RENDER_RAY_TRACING},
    {"RayPathTrace", Group::RENDER_RAY_TRACING},
    {"RayReflection", Group::RENDER_RAY_TRACING},
    {"RayReflectionSpatial", Group::RENDER_RAY_TRACING},
    {"RayReflectionTemporal", Group::RENDER_RAY_TRACING},
    {"ReflectionSourceLighting", Group::RENDER_LIGHTING},
    {"RigidBodyDebug", Group::RENDER_OVERLAY},
    {"SSAO", Group::RENDER_LIGHTING},
    {"SSR", Group::RENDER_LIGHTING},
    {"SSRResolve", Group::RENDER_LIGHTING},
    {"ScriptGizmos", Group::RENDER_OVERLAY},
    {"ScriptGizmosDepth", Group::RENDER_OVERLAY},
    {"SelectionMask", Group::RENDER_OVERLAY},
    {"SelectionOutline", Group::RENDER_OVERLAY},
    {"Shadow", Group::RENDER_SHADOWS},
    {"SkinningCompute", Group::RENDER_PREPARE},
    {"Sky", Group::RENDER_LIGHTING},
    {"SpringBoneDebug", Group::RENDER_OVERLAY},
    {"SunMoon", Group::RENDER_LIGHTING},
    {"TAA", Group::RENDER_POST},
    {"TAA_Blit", Group::RENDER_POST},
    {"TerrainForward", Group::RENDER_OPAQUE},
    {"TerrainGBuffer", Group::RENDER_OPAQUE},
    {"UIPass", Group::RENDER_OVERLAY},
    {"Upscale", Group::RENDER_POST},
    {"VFXGizmoDebug", Group::RENDER_OVERLAY},
    {"VFXPathDebug", Group::RENDER_OVERLAY},
    {"Velocity", Group::RENDER_OPAQUE},
    {"VertexSkinningCompute", Group::RENDER_PREPARE},
    {"VolumetricCloud", Group::RENDER_LIGHTING},
    {"VolumetricLight", Group::RENDER_LIGHTING},
    {"WaterCaustics", Group::RENDER_TRANSPARENT},
    {"WaterFlowDebug", Group::RENDER_OVERLAY},
    {"WaterInterface", Group::RENDER_TRANSPARENT},
    {"WaterMediumAtlas", Group::RENDER_TRANSPARENT},
    {"WaterfallSurfaces", Group::RENDER_TRANSPARENT},
};

/// @note 同じ種類のパスを複数作り、名前の後ろに番号を付けるもの。前方一致で決める。
constexpr GroupRule NUMBERED_PASSES[] = {
    {"BuildRay", Group::RENDER_RAY_TRACING},
    {"CustomAfterOpaque", Group::RENDER_TRANSPARENT},
    {"CustomPostProcess", Group::RENDER_POST},
    {"CustomSceneHDR", Group::RENDER_POST},
};

template<size_t N>
std::optional<Group> FindGroup(const GroupRule (&rules)[N], std::string_view name)
{
    // 表は名前の昇順に並べてある。
    const auto found = std::lower_bound(std::begin(rules), std::end(rules), name,
        [](const GroupRule& rule, std::string_view value) { return rule.name < value; });
    return found != std::end(rules) && found->name == name ? std::optional(found->group) : std::nullopt;
}

template<size_t N>
constexpr bool IsSortedByName(const GroupRule (&rules)[N])
{
    for (size_t index = 1; index < N; ++index) {
        if (!(rules[index - 1].name < rules[index].name)) {
            return false;
        }
    }
    return true;
}
static_assert(IsSortedByName(GROUP_BY_SCOPE));
static_assert(IsSortedByName(GROUP_BY_SCOPE_OWNER));
static_assert(IsSortedByName(RENDER_PASSES));

constexpr bool IsIndexedById()
{
    for (size_t index = 0; index < PROFILER_GROUP_COUNT; ++index) {
        if (GROUPS[index].id != static_cast<Group>(index)) {
            return false;
        }
    }
    return true;
}
static_assert(IsIndexedById());

} // namespace

std::span<const ProfilerGroup> ProfilerGroups()
{
    return GROUPS;
}

std::optional<ProfilerGroupId> ClassifyRenderPass(std::string_view pass)
{
    if (const auto group = FindGroup(RENDER_PASSES, pass)) {
        return group;
    }
    const auto numbered = std::find_if(std::begin(NUMBERED_PASSES), std::end(NUMBERED_PASSES),
        [pass](const GroupRule& rule) { return pass.starts_with(rule.name); });
    return numbered != std::end(NUMBERED_PASSES) ? std::optional(numbered->group) : std::nullopt;
}

std::optional<ProfilerGroupId> ClassifyProfilerGroup(std::string_view name, ProfilerCategoryId category)
{
    // 大分類と区分が食い違うと、分類を絞ったときに合計が合わなくなる。別の大分類の規則に当たったものは捨てる。
    const auto within = [category](std::optional<Group> group) {
        return group && GROUPS[static_cast<size_t>(*group)].category == category ? group : std::nullopt;
    };
    if (const auto exact = within(FindGroup(GROUP_BY_SCOPE, name))) {
        return exact;
    }
    if (const auto owner = within(FindGroup(GROUP_BY_SCOPE_OWNER, name.substr(0, name.find_first_of(":."))))) {
        return owner;
    }
    if (category == Category::RENDERING) {
        return ClassifyRenderPass(name);
    }
    // エディターの残りは、画面名で記録されたパネル。
    return category == Category::EDITOR ? std::optional(Group::EDITOR_PANELS) : std::nullopt;
}

} // namespace fbzz::editor::detail
