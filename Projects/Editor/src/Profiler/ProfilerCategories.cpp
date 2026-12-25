/// @file    ProfilerCategories.cpp
/// @brief   計測区間の所有者名と Profiler の表示カテゴリの対応表。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Profiler/ProfilerCategories.hpp>

#include <algorithm>
#include <iterator>

namespace fbzz::editor::detail {
namespace {

using Id = ProfilerCategoryId;

/// @brief 0xRRGGBB を、不透明な 0xAABBGGRR (ImGui の色) へ並べ替える。
constexpr uint32_t CategoryColor(uint32_t rgb)
{
    return 0xFF000000u | ((rgb & 0x0000FFu) << 16) | (rgb & 0x00FF00u) | ((rgb & 0xFF0000u) >> 16);
}

/// @note 隣り合う分類の色相を離し、帯の境目を色だけに頼らず読めるよう明るさも変える。
constexpr ProfilerCategory CATEGORIES[] = {
    {"Rendering", CategoryColor(0x5291FF), Id::RENDERING},
    {"Physics", CategoryColor(0xF2974C), Id::PHYSICS},
    {"Scripts", CategoryColor(0x4CD3C2), Id::SCRIPTS},
    {"Animation", CategoryColor(0x6ABE60), Id::ANIMATION},
    {"Effects", CategoryColor(0xB176E0), Id::EFFECTS},
    {"AI", CategoryColor(0xF0A3C0), Id::AI},
    {"Game UI", CategoryColor(0xC95FA0), Id::UI},
    {"Audio", CategoryColor(0x8FA0F0), Id::AUDIO},
    {"Scene update", CategoryColor(0xB9DB8C), Id::SCENE},
    {"Asset loading", CategoryColor(0xC79A6B), Id::ASSETS},
    {"Input", CategoryColor(0xE85F5F), Id::INPUT},
    {"Editor", CategoryColor(0xE2C456), Id::EDITOR},
    {"Waiting", CategoryColor(0x5C687C), Id::WAITING},
    {"Others", CategoryColor(0x8C8C8C), Id::OTHERS},
};
static_assert(std::size(CATEGORIES) == PROFILER_CATEGORY_COUNT);

struct ScopeRule {
    std::string_view name; ///< 照合する区間名または所有者名。
    Id category; ///< 一致したときのカテゴリ。
};

/// @note 所有者の分類と異なる区間だけを、区間名の完全一致で先に決める。
constexpr ScopeRule EXACT_SCOPES[] = {
    {"DX12Frame::Present", Id::WAITING},
    {"DX12Frame::WaitForFence", Id::WAITING},
    {"EditorApp::RenderGameView", Id::RENDERING},
    {"EditorApp::RenderSceneView", Id::RENDERING},
    {"Scheduler main wait", Id::WAITING},
    {"Scheduler queue wait", Id::WAITING},
    {"ThreadedRenderer::Flush", Id::WAITING},
    {"ThreadedRenderer::PacketAcceptance", Id::WAITING},
    {"ThreadedRenderer::PacketCompletionWait", Id::WAITING},
    {"ThreadedRenderer::SubmitCommandsBackpressure", Id::WAITING},
    {"ThreadedRenderer::WaitForCpuFrame", Id::WAITING},
};

/// @note 所有者は区間名の最初の `::` または `.` より前。スケジューラーが記録するシステム名も同じ表で引く。
constexpr ScopeRule SCOPE_OWNERS[] = {
    {"AnimationGraphPanel", Id::EDITOR},
    {"AnimatorSystem", Id::ANIMATION},
    {"AssetBrowser", Id::EDITOR},
    {"AssetStreamer", Id::ASSETS},
    {"AudioSystem", Id::AUDIO},
    {"BehaviorTreeSystem", Id::AI},
    {"BillboardSystem", Id::RENDERING},
    {"CameraRigSystem", Id::ANIMATION},
    {"ClothRenderSystem", Id::RENDERING},
    {"ClothSystem", Id::PHYSICS},
    {"ConstraintSystem", Id::ANIMATION},
    {"CullOccludedMeshes", Id::RENDERING},
    {"DX12Frame", Id::RENDERING},
    {"DirectionalShadowBake", Id::RENDERING},
    {"EditorApp", Id::EDITOR},
    {"EditorBegin", Id::EDITOR},
    {"EditorPanel", Id::EDITOR},
    {"EditorViewport", Id::EDITOR},
    {"FixedScriptSystem", Id::SCRIPTS},
    {"FlowFieldSystem", Id::EFFECTS},
    {"FlushDestroyQueueSystem", Id::SCENE},
    {"ForwardOpaque", Id::RENDERING},
    {"Graphics", Id::RENDERING},
    {"HotReload", Id::ASSETS},
    {"IKSystem", Id::ANIMATION},
    {"Input", Id::INPUT},
    {"InputActionMap", Id::INPUT},
    {"Inspector", Id::EDITOR},
    {"InstanceDraw", Id::RENDERING},
    {"InstanceVisibility", Id::RENDERING},
    {"LODSystem", Id::RENDERING},
    {"LateScriptSystem", Id::SCRIPTS},
    {"LifetimeSystem", Id::SCENE},
    {"LightFlickerSystem", Id::EFFECTS},
    {"ManagedHotReload", Id::ASSETS},
    {"Meshlet", Id::RENDERING},
    {"NativePoseTransfer", Id::SCRIPTS},
    {"NavMeshBakeSystem", Id::AI},
    {"NavMeshPatrolSystem", Id::AI},
    {"NavMeshSensorSystem", Id::AI},
    {"NavigationSystem", Id::AI},
    {"ParticleSimulationSystem", Id::EFFECTS},
    {"PhysicsSystem", Id::PHYSICS},
    {"PlayClone", Id::ASSETS},
    {"Prefab", Id::ASSETS},
    {"PresentationSystem", Id::RENDERING},
    {"PunctualStaticShadowCache", Id::RENDERING},
    {"RagdollContacts", Id::PHYSICS},
    {"RagdollRig", Id::PHYSICS},
    {"RagdollStandingControl", Id::PHYSICS},
    {"RagdollSystem", Id::PHYSICS},
    {"Render", Id::RENDERING},
    {"RenderPipeline", Id::RENDERING},
    {"RenderSceneExtractor", Id::RENDERING},
    {"RenderSystem", Id::RENDERING},
    {"Renderer", Id::RENDERING},
    {"ResolveMeshPath", Id::ASSETS},
    {"RuntimeMeshSystem", Id::RENDERING},
    {"Scene", Id::SCENE},
    {"SceneManager", Id::SCENE},
    {"SceneSave", Id::ASSETS},
    {"ScriptProfiler", Id::EDITOR},
    {"ScriptSystem", Id::SCRIPTS},
    {"ScriptTerrain", Id::SCRIPTS},
    {"SelectionMask", Id::RENDERING},
    {"SequenceSystem", Id::ANIMATION},
    {"ShadowStaticCache", Id::RENDERING},
    {"ShadowVisibility", Id::RENDERING},
    {"SkyLightBake", Id::RENDERING},
    {"SplineSystem", Id::ANIMATION},
    {"SpringBoneSystem", Id::ANIMATION},
    {"Standalone", Id::ASSETS},
    {"Terrain", Id::RENDERING},
    {"TerrainAuthoring", Id::EDITOR},
    {"TerrainMeshlet", Id::RENDERING},
    {"TerrainStrip", Id::RENDERING},
    {"TerrainSurfaceQuery", Id::PHYSICS},
    {"TerrainTool", Id::EDITOR},
    {"ThreadedRenderer", Id::RENDERING},
    {"Transform", Id::SCENE},
    {"TransformSystem", Id::SCENE},
    {"UIAnimatorSystem", Id::UI},
    {"UIAudioSystem", Id::UI},
    {"UIPass", Id::RENDERING},
    {"VFXBeamSystem", Id::EFFECTS},
    {"VFXLineSystem", Id::EFFECTS},
    {"VFXSystem", Id::EFFECTS},
    {"ViewOcclusion", Id::RENDERING},
    {"WaterInteractionSystem", Id::EFFECTS},
    {"WaterPrepare", Id::RENDERING},
    {"WaterRender", Id::RENDERING},
    {"WaterRipple", Id::RENDERING},
    {"WaterSystem", Id::EFFECTS},
    {"WeatherSystem", Id::EFFECTS},
    {"Window", Id::INPUT},
    {"WorldPcg", Id::EDITOR},
    {"physics", Id::PHYSICS},
};

/// @note 計測側が明示した分類。描画パスは名前が構成ごとに増えるため、名前の表ではなくこちらで決まる。
constexpr ScopeRule RECORDED_CATEGORIES[] = {
    {"Editor Panels", Id::EDITOR},
    {"Render synchronization", Id::RENDERING},
    {"Rendering", Id::RENDERING},
};

template<size_t N>
const ProfilerCategory* FindRule(const ScopeRule (&rules)[N], std::string_view name)
{
    // 表は名前の昇順に並べてあり、毎フレーム数百回引いても文字列比較が数回で済む。
    const auto found = std::lower_bound(std::begin(rules), std::end(rules), name,
        [](const ScopeRule& rule, std::string_view value) { return rule.name < value; });
    if (found == std::end(rules) || found->name != name) {
        return nullptr;
    }
    return &ProfilerCategoryInfo(found->category);
}

template<size_t N>
constexpr bool IsSortedByName(const ScopeRule (&rules)[N])
{
    for (size_t index = 1; index < N; ++index) {
        if (!(rules[index - 1].name < rules[index].name)) {
            return false;
        }
    }
    return true;
}
static_assert(IsSortedByName(EXACT_SCOPES));
static_assert(IsSortedByName(SCOPE_OWNERS));
static_assert(IsSortedByName(RECORDED_CATEGORIES));

} // namespace

std::span<const ProfilerCategory> ProfilerCategories()
{
    return CATEGORIES;
}

const ProfilerCategory& ProfilerCategoryInfo(ProfilerCategoryId id)
{
    const auto index = static_cast<size_t>(id);
    return CATEGORIES[index < PROFILER_CATEGORY_COUNT ? index : static_cast<size_t>(Id::OTHERS)];
}

const ProfilerCategory& ClassifyProfilerScope(std::string_view name, std::string_view recordedCategory)
{
    // エディターのパネルは «Scene» のような画面名で記録されるため、所有者の表より先に決める。
    if (recordedCategory == "Editor Panels") {
        return ProfilerCategoryInfo(Id::EDITOR);
    }
    if (const auto* exact = FindRule(EXACT_SCOPES, name)) {
        return *exact;
    }
    if (const auto* owner = FindRule(SCOPE_OWNERS, name.substr(0, name.find_first_of(":.")))) {
        return *owner;
    }
    if (const auto* recorded = FindRule(RECORDED_CATEGORIES, recordedCategory)) {
        return *recorded;
    }
    return ProfilerCategoryInfo(Id::OTHERS);
}

} // namespace fbzz::editor::detail
