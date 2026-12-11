/// @file    RenderOperators.cpp
/// @brief   描画設定、デバッグ表示とビューモードの Operator。
/// @author  Hasegawa Jin
/// @date    2026-08-22

/// @note Debug メニューだけでなく Operator としても公開し、AI が viewport を撮るときに NavMesh/Collider/overdraw 等の診断表示も選べるようにする。
/// @note ビューの診断表示は Action、シーンに保存するライト設定は Mutation として扱う。
/// @see Docs/design/editor-operator-model.md
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/Features/RayTracing/RayTracingPipeline.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <memory>
#include <vector>

#include <string>
#include <string_view>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <initializer_list>

namespace fbzz::editor {
void RegisterViewportViewOperators(OperatorRegistry& registry);

namespace {

/// @brief 真偽値 1 つを切り替える / 明示設定する操作の共通部分 (enabled 省略で反転、指定でその値)。
/// @note 反転専用だと、読み取り手段の無い項目で AI が ON を保証するには 2 回撮って比べるしかない。
EditorOperator MakeToggleBase(const char* id, const char* label, const char* desc)
{
    EditorOperator op;
    op.id       = id;
    op.label    = label;
    op.category = "Render";
    op.desc     = desc;
    op.kind     = OpKind::Action;

    OpParam enabledParam;
    enabledParam.name     = "enabled";
    enabledParam.type     = OpParamType::Bool;
    enabledParam.desc     = "If omitted, the current value is toggled.";
    enabledParam.required = false;
    op.params = { enabledParam };
    return op;
}

/// @brief mode 文字列 1 つを受け取る Render 操作の共通部分。
EditorOperator MakeModeBase(const char* id, const char* label, const char* desc,
                            std::vector<std::string> values, const char* defaultValue)
{
    EditorOperator op;
    op.id       = id;
    op.label    = label;
    op.category = "Render";
    op.desc     = desc;
    op.kind     = OpKind::Action;
    OpParam mode;
    mode.name         = "mode";
    mode.type         = OpParamType::String;
    mode.enumValues   = std::move(values);
    mode.defaultValue = std::string(defaultValue);
    op.params = { mode };
    return op;
}

/// @brief Play 中か (Play 中の設定変更は一時的で、実行時の RenderSettings へ書く)。
/// @brief 文字列と列挙値の対応表から値を引く (表に無ければ fallback)。
template <typename Enum>
Enum LookupMode(std::initializer_list<std::pair<std::string_view, Enum>> table, const std::string& name, Enum fallback)
{
    for (const auto& [key, value] : table) {
        if (key == name) {
            return value;
        }
    }
    return fallback;
}

bool IsPlaying(const OpContext& context)
{
    return context.ctx.playMode && !context.ctx.playMode->IsInEditor();
}

/// @brief 操作が書く RenderSettings (Play 中は実行時のもの、編集中は ProjectSettings 側)。
renderer::RenderSettings* ResolveRenderSettings(OpContext& context)
{
    return IsPlaying(context) ? core::Application::Get().GetActiveRenderSettings()
                              : &context.ctx.projectSettings.render;
}

/// @brief 空間デバッグの状態表示と描画数を target 側だけ初期化する。
void ResetSpatialStatus(SpatialDebugVisualization& state, SpatialDebugTarget target, bool capture)
{
    const bool render = target == SpatialDebugTarget::RENDER;
    (render ? state.renderStatus : state.physicsStatus) = capture ? "Waiting for current snapshot" : "OFF";
    (render ? state.renderTraversalStatusAvailable : state.physicsTraversalStatusAvailable) = false;
    (render ? state.renderDrawCommands : state.physicsDrawCommands) = 0;
}

OpResult ApplyToggle(bool& value, const OpArgs& args)
{
    value = args.Has("enabled") ? args.GetBool("enabled") : !value;
    OpResult result;
    result.message = value ? "Enabled." : "Disabled.";
    return result;
}

/// @brief ProjectSettings 側が権威の診断フラグ (Graphics が読む RenderSettings 側)。
/// @tparam Section 診断フラグを持つ RenderSettings の節の型 (ParticleSettings など)。
template<typename Section>
EditorOperator MakeRenderToggle(const char* id, const char* label, const char* desc,
                                bool Section::*field)
{
    EditorOperator op = MakeToggleBase(id, label, desc);
    op.exec = [field](OpContext& c, const OpArgs& args) -> OpResult {
        return ApplyToggle(renderer::FindSettingsSection<Section>(c.ctx.projectSettings.render).*field, args);
    };
    // メニューのチェックと op.list の checked が同じ式から出る。
    op.checked = [field](const OpContext& c, const OpArgs&) {
        return renderer::FindSettingsSection<Section>(c.ctx.projectSettings.render).*field;
    };
    return op;
}

/// @brief ProjectSettings 側が権威の診断フラグ (Engine の Debug パスが読む DebugViewSettings 側)。
EditorOperator MakeDebugViewToggle(const char* id, const char* label, const char* desc,
                                   bool scene::DebugViewSettings::*field)
{
    EditorOperator op = MakeToggleBase(id, label, desc);
    op.exec = [field](OpContext& c, const OpArgs& args) -> OpResult {
        return ApplyToggle(c.ctx.projectSettings.debugView.*field, args);
    };
    op.checked = [field](const OpContext& c, const OpArgs&) {
        return c.ctx.projectSettings.debugView.*field;
    };
    return op;
}

EditorOperator MakeShadowToggle()
{
    EditorOperator op = MakeToggleBase("render.shadow_enabled", "Shadows",
        "Enables or disables shadow maps. Quality settings for an assigned asset are edited in the Inspector.");
    const auto playing = IsPlaying;
    op.poll = [playing](const OpContext& context, const OpArgs&) {
        if (playing(context)) {
            return core::Application::Get().GetActiveRenderSettings() != nullptr;
        }
        renderer::RenderSettings resolved;
        return !asset::ResolveRenderPipelineSettings(context.ctx.projectSettings.render,
            context.ctx.projectSettings.renderPipelineAssetPath, resolved);
    };
    op.exec = [playing](OpContext& context, const OpArgs& args) -> OpResult {
        if (playing(context)) {
            auto* runtime = core::Application::Get().GetActiveRenderSettings();
            if (!runtime) {
                return OpResult::Err("NO_RUNTIME_SETTINGS", "No runtime render settings are available.");
            }
            return ApplyToggle(runtime->shadow.enabled, args);
        }
        renderer::RenderSettings resolved;
        if (asset::ResolveRenderPipelineSettings(context.ctx.projectSettings.render,
            context.ctx.projectSettings.renderPipelineAssetPath, resolved)) {
            return OpResult::Err("PIPELINE_ASSET_OWNS_SETTING", "Edit the shadow quality settings in the Inspector of the Render Pipeline Asset.");
        }
        return ApplyToggle(context.ctx.projectSettings.render.shadow.enabled, args);
    };
    op.checked = [playing](const OpContext& context, const OpArgs&) {
        if (playing(context)) {
            const auto* runtime = core::Application::Get().GetActiveRenderSettings();
            return runtime && runtime->shadow.enabled;
        }
        renderer::RenderSettings resolved;
        (void)asset::ResolveRenderPipelineSettings(context.ctx.projectSettings.render,
            context.ctx.projectSettings.renderPipelineAssetPath, resolved);
        return resolved.shadow.enabled;
    };
    return op;
}

EditorOperator MakeDirectionalShadowMode()
{
    using Light = scene::LightComponent;
    EditorOperator op;
    op.id = "render.directional_shadow_mode";
    op.label = "Set Directional Shadow Mode";
    op.category = "Render";
    op.kind = OpKind::Mutation;
    op.undoLabel = op.label;
    op.desc = "Sets the shadow mode and maximum distance of a directional light. Cached Far Cascade reuses the mid and far cascades during Play.";
    OpParam node;
    node.name = "node";
    node.type = OpParamType::NodeId;
    node.desc = "GameObject ID of the directional light. Defaults to the selected light.";
    node.required = false;
    OpParam mode;
    mode.name = "mode";
    mode.enumValues = {"realtime", "auto_bake", "cached_far_cascade"};
    OpParam distance;
    distance.name = "distance";
    distance.type = OpParamType::Float;
    distance.desc = "Maximum shadow distance [m]. 0 uses the render settings value. If omitted, the current value is kept.";
    distance.required = false;
    distance.hasRange = true;
    distance.minValue = 0.0f;
    distance.maxValue = 2000.0f;
    op.params = {node, mode, distance};

    const auto resolve = [](const EditorContext& ctx, const OpArgs& args) -> scene::GameObject* {
        if (!ctx.activeScene) {
            return nullptr;
        }
        const auto id = args.GetString("node");
        auto* object = ctx.ResolveEditable(id.empty() ? ctx.GetSelectedGO() : ctx.activeScene->FindByGuid(id));
        if (!object) {
            return nullptr;
        }
        const auto* light = object->GetComponent<Light>();
        return light && light->type == Light::Type::Directional ? object : nullptr;
    };
    op.poll = [resolve](const OpContext& context, const OpArgs& args) {
        return resolve(context.ctx, args) != nullptr;
    };
    op.exec = [resolve](OpContext& context, const OpArgs& args) -> OpResult {
        auto& ctx = context.ctx;
        auto* object = resolve(ctx, args);
        if (!object) {
            return OpResult::Err("NO_DIRECTIONAL_LIGHT", "Select an editable directional light.");
        }
        const auto* light = object->GetComponent<Light>();
        const auto modeName = args.GetString("mode");
        auto nextMode = Light::ShadowMode::REALTIME;
        if (modeName == "auto_bake") {
            nextMode = Light::ShadowMode::AUTO_BAKE;
        }
        if (modeName == "cached_far_cascade") {
            nextMode = Light::ShadowMode::CACHED_FAR_CASCADE;
        }
        const bool setDistance = args.Has("distance");
        const auto nextDistance = setDistance
            ? args.GetFloat("distance", std::numeric_limits<float>::quiet_NaN()) : light->shadowDistance;
        if (setDistance && !std::isfinite(nextDistance)) {
            return OpResult::Err("BAD_ARG", "distance must be a finite distance.");
        }
        struct Values {
            Light::ShadowMode mode; ///< 影のモード。
            float distance; ///< 影の距離。
        };
        const Values before{light->shadowMode, light->shadowDistance};
        const Values after{nextMode, nextDistance};
        const bool changeMode = before.mode != after.mode;
        const bool changeDistance = setDistance && before.distance != after.distance;
        OpData data = OpData::MakeObject();
        data.Set("node", object->instanceId);
        data.Set("mode", modeName);
        if (std::isfinite(after.distance)) {
            data.Set("distance", after.distance);
        }
        auto result = OpResult::Data(std::move(data));
        if (!changeMode && !changeDistance) {
            result.noChange = true;
            return result;
        }

        auto* owner = ctx.activeScene;
        const auto entity = object->GetID();
        const auto sceneGeneration = owner->GetRenderSceneGeneration();
        const auto lifetime = owner->GetComponentLifetime<Light>(entity);
        // Undo は今回指定して変更した値だけを戻す。
        const auto apply = [&ctx, owner, entity, sceneGeneration, lifetime, changeMode, changeDistance](
                               const Values& expected, const Values& values, std::string& reason) {
            if (ctx.activeScene != owner || owner->GetRenderSceneGeneration() != sceneGeneration
                || owner->GetComponentLifetime<Light>(entity) != lifetime) {
                reason = "The directional light or the scene has changed.";
                return false;
            }
            auto* target = owner->GetComponent<Light>(entity);
            if (!target || target->type != Light::Type::Directional
                || (changeMode && target->shadowMode != expected.mode)
                || (changeDistance && target->shadowDistance != expected.distance
                    && !(std::isnan(target->shadowDistance) && std::isnan(expected.distance)))) {
                reason = "The directional light's shadow settings were changed by another operation.";
                return false;
            }
            if (changeMode) {
                target->shadowMode = values.mode;
            }
            if (changeDistance) {
                target->shadowDistance = values.distance;
            }
            if (ctx.markSceneDirty) {
                ctx.markSceneDirty();
            }
            return true;
        };
        auto command = std::make_unique<CheckedLambdaCommand>("Set Directional Shadow Mode", [apply, before, after](std::string& reason) { return apply(before, after, reason); }, [apply, before, after](std::string& reason) { return apply(after, before, reason); });
        std::string reason;
        if (!command->TryExecute(reason)) {
            return OpResult::Err("CONFLICT", std::move(reason));
        }
        result.command = std::move(command);
        return result;
    };
    return op;
}

/// @brief EditorContext 側が権威のフラグ。
/// @note Grid/Skeleton/LightRange/VFXGizmos は EditorContext が正本で、毎フレーム sceneRenderSettings へ複写される (EditorApp::RenderSceneView)。RenderSettings 側へ書くと次フレームで上書きされる。
EditorOperator MakeContextToggle(const char* id, const char* label, const char* desc,
                                 bool EditorContext::*field)
{
    EditorOperator op = MakeToggleBase(id, label, desc);
    op.exec = [field](OpContext& c, const OpArgs& args) -> OpResult {
        return ApplyToggle(c.ctx.*field, args);
    };
    op.checked = [field](const OpContext& c, const OpArgs&) { return c.ctx.*field; };
    return op;
}

} // namespace

void RegisterRenderOperators(OperatorRegistry& registry)
{
    RegisterViewportViewOperators(registry);
    RegisterGameViewportOperators(registry);
    {
        EditorOperator op;
        op.id = "water.set_wave_heading";
        op.label = "Set Main Swell Heading";
        op.category = "Render";
        op.kind = OpKind::Mutation;
        op.undoLabel = op.label;
        op.desc = "Angle in which the primary swell of the selected water surface travels. +X is 0 degrees and +Z is 90 degrees.";
        OpParam heading;
        heading.name = "heading";
        heading.type = OpParamType::Float;
        op.params = {heading};
        const auto resolve = [](const EditorContext& ctx) -> scene::GameObject* {
            auto* object = ctx.ResolveEditable(ctx.GetSelectedGO());
            if (!object) {
                return nullptr;
            }
            const auto* water = object->GetComponent<scene::WaterComponent>();
            return water && (water->waveAuthoring.preset != scene::WaterSeaPreset::AUTHORED
                || !water->wavesAssetRef.path.empty()) ? object : nullptr;
        };
        op.poll = [resolve](const OpContext& context, const OpArgs&) { return resolve(context.ctx) != nullptr; };
        op.exec = [resolve](OpContext& context, const OpArgs& args) -> OpResult {
            auto& ctx = context.ctx;
            auto* object = resolve(ctx);
            const float heading = args.GetFloat("heading", std::numeric_limits<float>::quiet_NaN());
            if (!object || !std::isfinite(heading)) {
                return OpResult::Err("BAD_ARG", "Specify a water surface and a finite wave travel angle.");
            }
            using Water = scene::WaterComponent;
            const auto& authoring = object->GetComponent<Water>()->waveAuthoring;
            using Heading = std::pair<bool, float>;
            const Heading before{authoring.overrideHeading, authoring.headingDegrees};
            const Heading after{true, std::remainder(heading, 360.0f)};
            OpResult result;
            if (before == after) {
                result.noChange = true;
                return result;
            }
            auto* scene = ctx.activeScene;
            const auto entity = object->GetID();
            const auto generation = scene->GetRenderSceneGeneration();
            const auto lifetime = scene->GetComponentLifetime<Water>(entity);
            const auto apply = [&ctx, scene, entity, generation, lifetime](
                const Heading& expected, const Heading& next, std::string& reason) {
                auto* water = ctx.activeScene == scene && scene->GetRenderSceneGeneration() == generation
                    && scene->GetComponentLifetime<Water>(entity) == lifetime ? scene->GetComponent<Water>(entity) : nullptr;
                if (!water || water->waveAuthoring.overrideHeading != expected.first
                    || (expected.first && water->waveAuthoring.headingDegrees != expected.second)) {
                    reason = "The water surface or the primary swell direction was changed by another operation.";
                    return false;
                }
                water->waveAuthoring.overrideHeading = next.first;
                water->waveAuthoring.headingDegrees = next.second;
                if (ctx.markSceneDirty) {
                    ctx.markSceneDirty();
                }
                return true;
            };
            auto command = std::make_unique<CheckedLambdaCommand>("Set Main Swell Heading", [apply, before, after](std::string& reason) { return apply(before, after, reason); }, [apply, before, after](std::string& reason) { return apply(after, before, reason); });
            std::string reason;
            if (!command->TryExecute(reason)) {
                return OpResult::Err("CONFLICT", std::move(reason));
            }
            result.command = std::move(command);
            return result;
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "render.get_spatial_debug";
        op.label = "Spatial Debug Status";
        op.category = "Render";
        op.kind = OpKind::Query;
        op.desc = "Read current spatial controls, validated snapshot status and last emitted Scene View command counts.";
        op.exec = [](OpContext& context, const OpArgs&) -> OpResult {
            const auto& state = context.ctx.spatialDebugVisualization;
            const auto targetData = [](const SpatialDebugTargetSettings& settings, const std::string& status,
                bool traversal, std::size_t commands) {
                auto result = OpData::MakeObject();
                result.Set("enabled", settings.enabled);
                result.Set("hierarchy", settings.hierarchy);
                result.Set("proxy_bounds", settings.proxyBounds);
                result.Set("candidate_pairs", settings.candidatePairs);
                result.Set("min_depth", settings.minDepth);
                result.Set("max_depth", settings.maxDepth);
                result.Set("max_draw_commands", settings.maxDrawCommands);
                result.Set("selected_only", settings.selectedOnly);
                result.Set("depth_test", settings.depthTest);
                result.Set("status", status);
                result.Set("traversal_status_available", traversal);
                result.Set("draw_commands", static_cast<int64_t>(commands));
                return result;
            };
            auto result = OpData::MakeObject();
            result.Set("target", state.target == SpatialDebugTarget::RENDER ? "render" : "physics");
            result.Set("render", targetData(state.render, state.renderStatus, state.renderTraversalStatusAvailable, state.renderDrawCommands));
            result.Set("physics", targetData(state.physics, state.physicsStatus, state.physicsTraversalStatusAvailable, state.physicsDrawCommands));
            result.Set("scene_generation", std::to_string(state.captureSceneGeneration));
            result.Set("runtime_active", state.captureRuntimeActive);
            return OpResult::Data(std::move(result));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "render.set_spatial_debug";
        op.label = "Spatial Debug Visualization";
        op.category = "Render";
        op.desc = "Configure independent Render shadow-query BVH or Physics broadphase overlays in Scene View.";
        op.kind = OpKind::Action;
        OpParam target;
        target.name = "target";
        target.type = OpParamType::String;
        target.enumValues = {"render", "physics"};
        op.params.push_back(target);
        for (const char* name : {"enabled", "hierarchy", "proxy_bounds", "candidate_pairs", "selected_only", "depth_test"}) {
            OpParam parameter;
            parameter.name = name;
            parameter.type = OpParamType::Bool;
            parameter.required = false;
            op.params.push_back(std::move(parameter));
        }
        for (const char* name : {"min_depth", "max_depth", "max_draw_commands"}) {
            OpParam parameter;
            parameter.name = name;
            parameter.type = OpParamType::Int;
            parameter.required = false;
            parameter.hasRange = true;
            const bool budget = std::string_view(name) == "max_draw_commands";
            parameter.minValue = budget ? 1.0f : 0.0f;
            parameter.maxValue = budget ? 4096.0f : 64.0f;
            op.params.push_back(std::move(parameter));
        }
        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            const auto target = args.GetString("target");
            if (target != "render" && target != "physics") {
                return OpResult::Err("BAD_SPATIAL_TARGET", "target must be render or physics");
            }
            auto& state = context.ctx.spatialDebugVisualization;
            auto& destination = target == "render" ? state.render : state.physics;
            auto settings = destination;
            const std::pair<const char*, bool*> flags[] = {
                {"enabled", &settings.enabled}, {"hierarchy", &settings.hierarchy},
                {"proxy_bounds", &settings.proxyBounds}, {"candidate_pairs", &settings.candidatePairs},
                {"selected_only", &settings.selectedOnly}, {"depth_test", &settings.depthTest}};
            for (const auto& [name, field] : flags) {
                if (args.Has(name)) {
                    *field = args.GetBool(name);
                }
            }
            const std::pair<const char*, int*> numbers[] = {
                {"min_depth", &settings.minDepth}, {"max_depth", &settings.maxDepth},
                {"max_draw_commands", &settings.maxDrawCommands}};
            for (const auto& [name, field] : numbers) {
                if (args.Has(name)) {
                    *field = args.GetInt(name);
                }
            }
            if (settings.minDepth < 0 || settings.maxDepth > 64 || settings.minDepth > settings.maxDepth
                || settings.maxDrawCommands < 1 || settings.maxDrawCommands > 4096) {
                return OpResult::Err("BAD_SPATIAL_RANGE", "Use ordered depth 0..64 and draw budget 1..4096");
            }
            if (target == "render" && (settings.proxyBounds || settings.candidatePairs)) {
                return OpResult::Err("UNSUPPORTED_SPATIAL_CONTENT", "Broadphase proxy bounds and pairs belong to Physics");
            }
            destination = settings;
            state.target = target == "render" ? SpatialDebugTarget::RENDER : SpatialDebugTarget::PHYSICS;
            ResetSpatialStatus(state, state.target, settings.AnyCapture());
            OpResult result;
            result.message = target + " spatial visualization " + (settings.AnyCapture() ? "ON" : "OFF");
            return result;
        };
        registry.Register(std::move(op));
    }
    for (const auto target : {SpatialDebugTarget::RENDER, SpatialDebugTarget::PHYSICS}) {
        const bool render = target == SpatialDebugTarget::RENDER;
        auto op = MakeToggleBase(render ? "render.show_render_bvh" : "render.show_physics_broadphase",
            render ? "Render Shadow-query BVH" : "Physics Broadphase Visualization",
            "Toggle Scene View spatial diagnostics. Configure contents and filters in Scene View > Overlays > Spatial Visualization.");
        op.exec = [target](OpContext& context, const OpArgs& args) -> OpResult {
            auto& state = context.ctx.spatialDebugVisualization;
            auto& settings = target == SpatialDebugTarget::RENDER ? state.render : state.physics;
            state.target = target;
            if (target == SpatialDebugTarget::PHYSICS && !settings.hierarchy && !settings.proxyBounds && !settings.candidatePairs) {
                settings.hierarchy = true;
            }
            if (target == SpatialDebugTarget::RENDER) {
                settings.hierarchy = true;
            }
            auto result = ApplyToggle(settings.enabled, args);
            ResetSpatialStatus(state, target, settings.AnyCapture());
            return result;
        };
        op.checked = [target](const OpContext& context, const OpArgs&) {
            const auto& state = context.ctx.spatialDebugVisualization;
            return (target == SpatialDebugTarget::RENDER ? state.render : state.physics).enabled;
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op = MakeModeBase("render.instance_mode", "Instance Drawing",
            "Compares shared placements drawn normally, as CPU-culled instances, and as GPU-culled indirect draws. Temporary setting during Play.",
            {"individual", "cpu_instanced", "gpu"}, "cpu_instanced");
        op.exec=[](OpContext& context,const OpArgs& args)->OpResult {
            const auto mode=args.GetString("mode","cpu_instanced");
            if (mode!="individual" && mode!="cpu_instanced" && mode!="gpu") {
                return OpResult::Err("BAD_INSTANCE_MODE","mode must be individual / cpu_instanced / gpu.");
            }
            if (mode=="gpu" && !core::Application::Get().GetRenderer().SupportsIndirectDraw()) {
                return OpResult::Err("UNSUPPORTED_INSTANCE_MODE","This backend does not support indirect drawing.");
            }
            auto* settings=ResolveRenderSettings(context);
            if (!settings) {
                return OpResult::Err("NO_RUNTIME_SETTINGS","No render settings are available.");
            }
            settings->geometry.gpuInstancing=mode!="individual";
            settings->geometry.bulkInstanceGpuCulling=mode=="gpu";
            settings->geometry.drawMode=mode=="gpu" ? renderer::GeometryDrawMode::GPU_INDIRECT : renderer::GeometryDrawMode::CPU;
            OpResult result;
            result.message="Instance drawing: "+mode;
            return result;
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeModeBase("render.geometry_mode", "Geometry Draw Mode",
            "Compares CPU: normal drawing, Indirect: GPU drawing of terrain, water and large numbers of static instances, Mesh: meshlet drawing of dense static meshes and shadows. Changes during Play are temporary.",
            {"cpu", "indirect", "mesh"}, "cpu");
        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            const auto mode = args.GetString("mode", "cpu");
            if (mode != "cpu" && mode != "indirect" && mode != "mesh") {
                return OpResult::Err("BAD_GEOMETRY_MODE", "mode must be cpu / indirect / mesh.");
            }
            auto& device = core::Application::Get().GetRenderer();
            if (mode == "indirect" && !device.SupportsIndirectDraw()) {
                return OpResult::Err("UNSUPPORTED_GEOMETRY_MODE", "This GPU/backend does not support indirect drawing.");
            }
            if (mode == "mesh" && !device.SupportsMeshShaders()) {
                return OpResult::Err("UNSUPPORTED_GEOMETRY_MODE", "This GPU/backend does not support Mesh Shaders.");
            }
            auto* settings = ResolveRenderSettings(context);
            if (!settings) {
                return OpResult::Err("NO_RUNTIME_SETTINGS", "No render settings are available.");
            }
            settings->geometry.drawMode = mode == "mesh" ? renderer::GeometryDrawMode::MESH_SHADER
                : mode == "indirect" ? renderer::GeometryDrawMode::GPU_INDIRECT : renderer::GeometryDrawMode::CPU;
            OpResult result;
            result.message = "Geometry drawing: " + mode;
            return result;
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeModeBase("render.raster_geometry_mode", "Raster Geometry Mode",
            "Compares List and Strip for grass, terrain and water. Indexed Fiber switches only grass to a vertex-sharing List.",
            {"list", "strip", "indexed_fiber"}, "list");
        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            using renderer::RasterGeometryMode;
            const auto mode = args.GetString("mode", "list");
            if (mode != "list" && mode != "strip" && mode != "indexed_fiber") {
                return OpResult::Err("BAD_RASTER_GEOMETRY_MODE", "mode must be list / strip / indexed_fiber.");
            }
            auto* settings = ResolveRenderSettings(context);
            if (!settings) {
                return OpResult::Err("NO_RUNTIME_SETTINGS", "No render settings are available.");
            }
            settings->geometry.rasterMode = mode == "strip" ? RasterGeometryMode::TRIANGLE_STRIP
                : mode == "indexed_fiber" ? RasterGeometryMode::INDEXED_FIBER_LIST : RasterGeometryMode::TRIANGLE_LIST;
            OpResult result;
            result.message = "Raster geometry: " + mode;
            return result;
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeModeBase("render.local_light_mode", "Local Light Mode",
            "Compares standard clustered lighting, evaluating all lights, and importance sampling from the same viewpoint. Changes during Play are temporary.",
            {"sampled", "clustered", "all"}, "sampled");
        OpParam samples;
        samples.name = "samples";
        samples.type = OpParamType::Int;
        samples.defaultValue = 8;
        samples.required = false;
        op.params.push_back(samples);
        op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
            const std::string mode = args.GetString("mode", "sampled");
            if (mode != "sampled" && mode != "clustered" && mode != "all") {
                return OpResult::Err("BAD_LIGHT_MODE", "mode must be sampled / clustered / all.");
            }
            const bool playing = IsPlaying(context);
            auto* settings = ResolveRenderSettings(context);
            if (!settings) {
                return OpResult::Err("NO_RUNTIME_SETTINGS", "No render settings are available.");
            }
            if (!playing) {
                renderer::RenderSettings resolved;
                if (asset::ResolveRenderPipelineSettings(*settings, context.ctx.projectSettings.renderPipelineAssetPath, resolved)) {
                    return OpResult::Err("PIPELINE_ASSET_OWNS_SETTING", "Edit the Many Lights settings of the Render Pipeline Asset.");
                }
            }
            if (settings->plan.pipeline != renderer::RenderingPipeline::ForwardPlus
                && settings->plan.pipeline != renderer::RenderingPipeline::DeferredPlus) {
                settings->plan.pipeline = renderer::RenderingPipeline::DeferredPlus;
            }
            settings->clustered.enabled = true;
            settings->clustered.forceAllLights = mode == "all";
            settings->clustered.manyLights = mode == "sampled";
            settings->clustered.manyLightSamples = std::clamp(args.GetInt("samples", 8), 1, 32);
            OpResult result;
            result.message = "Local lighting: " + mode;
            return result;
        };
        registry.Register(std::move(op));
    }
    // EditorContext が正本のもの
    registry.Register(MakeContextToggle(
        "render.show_grid", "Show Grid",
        "Grid display in the Scene View.", &EditorContext::showGrid));

    registry.Register(MakeContextToggle(
        "render.show_skeleton", "Show Skeleton",
        "Draws skeleton bones. Compare the picture against the numbers from animation_get_pose.",
        &EditorContext::showSkeleton));

    registry.Register(MakeContextToggle(
        "render.show_light_range", "Show Light Range",
        "Draws the influence range of lights. Tells apart whether 'too dark' is caused by range or intensity.",
        &EditorContext::showLightRange));

    registry.Register(MakeContextToggle(
        "render.show_vfx_gizmos", "Show VFX Gizmos",
        "Draws emitter spawn shapes and initial velocities. For flow fields, see render.show_flow_fields.",
        &EditorContext::showVFXGizmos));

    registry.Register(MakeContextToggle(
        "render.show_flow_fields", "Show Flow Fields",
        "Draws the effective range of FlowFields (sphere / Baked box), a dashed sphere at 50% influence, and the flow direction."
        "Fields with channels restricted are dashed; Baked fields whose velocity PNG cannot be read get a red diagonal line.",
        &EditorContext::showFlowFields));

    registry.Register(MakeContextToggle(
        "render.show_flow_samples", "Show Flow Samples",
        "Draws the effective flow velocity (ambient flow plus all overlapping fields) as arrows at grid points. Color shows speed (blue to red for 0-10 m/s)."
        "The range is the selected FlowField, or in front of the camera if none is selected.",
        &EditorContext::showFlowSamples));

    registry.Register(MakeContextToggle(
        "render.show_physics_volumes", "Show Physics Volumes",
        "Draws VolumeComponent trigger shapes, the direction of effects (gravity, vortex, blast, time, magnetic field) and the remaining duration."
        "Volumes with no trigger or an undeterminable shape are shown in red.",
        &EditorContext::showPhysicsVolumes));

    registry.Register(MakeContextToggle(
        "render.show_water_flow", "Show Water Flow",
        "Draws the extent of all WaterComponents, water flow (arrows on the wave surface), vortices and the buoyancy depth (dashed)."
        "Unlike the selected-only water gizmo, this is shown regardless of selection.",
        &EditorContext::showWaterFlow));

    registry.Register(MakeContextToggle(
        "render.show_ragdoll", "Show Ragdoll",
        "Draws ragdoll rigid bodies, joint limits and contact points."
        "Joints pinned at the torque limit turn red, so you can see by position where force was insufficient.",
        &EditorContext::showRagdoll));

    registry.Register(MakeContextToggle(
        "render.show_script_gizmos", "Show Script Gizmos",
        "Draws the script's OnDrawGizmos / OnDrawGizmosSelected and debug.Draw* in the Scene View."
        "Not shown in the Game View or in distributed builds.", &EditorContext::showScriptGizmos));

    registry.Register(MakeContextToggle(
        "render.skeleton_selected_only", "Skeleton: Selected Only",
        "Restricts the skeleton display to the selected character only.", &EditorContext::skeletonSelectedOnly));

    registry.Register(MakeContextToggle(
        "render.show_constraints", "Show Constraints",
        "Draws physics constraints. While editing, they are drawn from the JointComponent settings (anchor, axis, limits).",
        &EditorContext::showConstraints));

    registry.Register(MakeContextToggle(
        "render.show_rigid_bodies", "Show Rigid Bodies",
        "Draws the velocity of the selected rigid body (position after 1 second), its angular velocity and its center of mass.", &EditorContext::showRigidBodies));

    registry.Register(MakeContextToggle(
        "render.show_ik", "Show IK Chains",
        "Draws the chain, target and pole of an IKSolver.", &EditorContext::showIK));

    registry.Register(MakeContextToggle(
        "render.show_spring_bones", "Show Spring Bones",
        "Draws the swaying bones and colliders of a SpringBone.", &EditorContext::showSpringBones));

    registry.Register(MakeContextToggle(
        "render.show_attachments", "Show Attachments",
        "Draws lines to the follow targets of SocketAttachment / TransformConstraint.", &EditorContext::showAttachments));

    registry.Register(MakeContextToggle(
        "render.show_vfx_paths", "Show VFX Paths",
        "Draws the paths of the selected Trail / MeshTrail / LineRenderer / VFXLine / VFXBeam.", &EditorContext::showVFXPaths));

    registry.Register(MakeContextToggle(
        "render.show_terrain_bounds", "Show Terrain Bounds",
        "Draws the Terrain extent as a box.", &EditorContext::showTerrainBounds));

    registry.Register(MakeContextToggle(
        "render.show_lod_bounds", "Show LOD Bounds",
        "Draws the LODGroup bounding sphere in the color of the current LOD level.", &EditorContext::showLODBounds));

    registry.Register(MakeContextToggle(
        "render.show_stats", "Show Stats",
        "Shows rendering and culling statistics in the Scene / Game Viewport.",
        &EditorContext::showStats));

    registry.Register(MakeContextToggle(
        "render.show_scene_icons", "Show Scene Icons",
        "Component icons in the Scene View (lights, cameras, audio sources, etc.). Turning them off also disables click selection of the icons.",
        &EditorContext::showSceneIcons));

    registry.Register(MakeContextToggle(
        "render.scene_view_occlusion_culling", "Scene View Occlusion Culling",
        "Enables occlusion culling by terrain and opaque meshes in the Scene View. Default is OFF."
        "Skips drawing meshes, mass placements, Fiber, water and effects hidden behind mountains or walls."
        "Drawing continues when the bounds or opaque coverage are unknown."
        "The Scene View is drawn with a debug camera, so CameraComponent settings have no effect,"
        "and this is the only place to toggle it for the edit view.",
        &EditorContext::sceneViewOcclusionCulling));

    registry.Register(MakeContextToggle(
        "render.scene_view_throttle_during_play", "Pause Scene View During Play",
        "While playing with the Game View visible, draws the Scene View only while it has focus or the mouse is over it. Default is ON."
        "The Scene View is a full second render (shadows through post), so drawing it every frame keeps the Game View below 60 FPS."
        "Turn it off to see the Scene View update every frame during Play.",
        &EditorContext::sceneViewThrottleDuringPlay));

    registry.Register(MakeContextToggle(
        "render.scene_view_game_camera_culling", "Scene View Game Camera Culling",
        "Culls the Scene View with the game camera's frustum and occlusion instead of its own. Default is OFF."
        "For checking from above what the game camera's frustum and occlusion culling remove."
        "The view itself still comes from the Scene View camera.",
        &EditorContext::sceneViewGameCameraCulling));

    registry.Register(MakeContextToggle(
        "render.gpu_frustum_culling", "GPU Frustum Culling",
        "Tests the frustum of regular meshes on the GPU, in the same compute pass as the Hi-Z occlusion test, instead of on the CPU. Default is OFF."
        "For comparing the cost: Stats shows the CPU and GPU time of the CullOccludedMeshes pass."
        "Views without GPU occlusion (camera occlusion culling off) still test the frustum on the CPU.",
        &EditorContext::gpuFrustumCulling));

    // 描画でなくスクリプト DLL の監視のため Render でなく Tools。Play 前に自動リロードを止めたい場面 (途中の再構築で NodeId が無効化) があるので切り替え手段を出す。
    {
        EditorOperator op = MakeContextToggle(
            "debug.hot_reload", "Hot Reload",
            "Watches for automatic hot reload of the script DLL. Turning it OFF"
            "prevents the scene from being rebuilt by an unexpected reload while editing.",
            &EditorContext::hotReloadEnabled);
        op.category = "Tools";
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeContextToggle(
            "debug.hot_reload_sound", "Hot Reload Sound",
            "Plays a sound when a script / shader hot reload finishes (success or failure)."
            "You notice completion even when you are not looking at the editor.",
            &EditorContext::hotReloadSound);
        op.category = "Tools";
        registry.Register(std::move(op));
    }

    // ProjectSettings が正本のもの
    registry.Register(MakeDebugViewToggle(
        "render.show_colliders", "Show Colliders",
        "Draws Collider shapes as wireframes."
        "The first step to tell whether 'it does not hit' is caused by the shape or the layer."
        "Green = static / yellow = moving rigid body / dark yellow = sleeping / purple = trigger.",
        &scene::DebugViewSettings::showColliders));

    registry.Register(MakeDebugViewToggle(
        "render.show_terrain_collision", "Show Terrain Collision",
        "Draws the terrain collision shapes.", &scene::DebugViewSettings::showTerrainCollision));

    registry.Register(MakeDebugViewToggle(
        "render.show_navmesh", "Show NavMesh",
        "Draws the walkable surface of the NavMesh. When navmesh_find_path returns found=false,"
        "where the hole is can only be seen in the picture. Also available in the Play Scene View.",
        &scene::DebugViewSettings::showNavMesh));

    registry.Register(MakeDebugViewToggle(
        "render.show_nav_sensors", "Show AI Sensors",
        "Draws the sight and hearing range of a NavMeshSensor."
        "Tells apart whether 'the enemy does not notice' is caused by the sensor range or by a BT condition.",
        &scene::DebugViewSettings::showNavSensors));

    registry.Register(MakeDebugViewToggle(
        "render.show_decal_bounds", "Show Decal Bounds",
        "Draws the projection box of decals.", &scene::DebugViewSettings::showDecalBounds));

    registry.Register(MakeShadowToggle());
    registry.Register(MakeDirectionalShadowMode());

    registry.Register(MakeRenderToggle(
        "render.particle_overdraw_view", "Particle Overdraw View",
        "Overrides the view with a heatmap of particle overlap counts."
        "The real cost of particles depends on the number of painted pixels, not the particle count,"
        "but the overlap cannot be read from the normal picture.",
        &renderer::ParticleSettings::overdrawView));

    // ビューモード
    // 排他選択と現在値の判定を同じ操作へ集約する。
    {
        EditorOperator op;
        op.id       = "render.set_view_mode";
        op.label    = "Set View Mode";
        op.category = "Render";
        op.desc     = "Switches between normal drawing and the ray intersection diagnostic display.";
        op.kind     = OpKind::Action;

        OpParam modeParam;
        modeParam.name = "mode";
        modeParam.type = OpParamType::String;
        modeParam.desc = "Draw mode";
        // AI バスの候補提示と入力検証もこの宣言を使う。
        modeParam.enumValues = { "lit", "unlit", "wireframe_lit", "wireframe_unlit",
            "ray_hit_distance", "ray_geometric_normal", "ray_instance_id" };
        op.params = { modeParam };

        // exec と checked は同じ文字列と enum の対応を使う。
        const auto toViewMode = [](const std::string& mode) {
            using renderer::ViewMode;
            return LookupMode<ViewMode>({{"unlit", ViewMode::Unlit}, {"wireframe_lit", ViewMode::WireframeLit},
                {"wireframe_unlit", ViewMode::WireframeUnlit}, {"ray_hit_distance", ViewMode::RayHitDistance},
                {"ray_geometric_normal", ViewMode::RayGeometricNormal}, {"ray_instance_id", ViewMode::RayInstanceId}},
                mode, ViewMode::Lit);
        };

        op.poll = [toViewMode](const OpContext&, const OpArgs& args) {
            return !renderer::IsRayDebugView(toViewMode(args.GetString("mode")))
                || core::DeveloperMode::IsEnabled();
        };
        op.exec = [toViewMode](OpContext& c, const OpArgs& args) -> OpResult {
            // 未知の綴りは ValidateArgs (enumValues) が入口で弾く。
            if (renderer::IsRayDebugView(toViewMode(args.GetString("mode"))) && !core::DeveloperMode::IsEnabled()) {
                return OpResult::Err("DEVELOPER_MODE_REQUIRED", "DeveloperMode is required for the ray diagnostic display.");
            }
            c.ctx.projectSettings.render.plan.viewMode = toViewMode(args.GetString("mode"));
            return OpResult::Ok();
        };
        op.checked = [toViewMode](const OpContext& c, const OpArgs& args) {
            if (!args.Has("mode")) {
                return false;
            }
            return c.ctx.projectSettings.render.plan.viewMode == toViewMode(args.GetString("mode"));
        };
        registry.Register(std::move(op));
    }

    // NavMesh の可視性と診断表示の種類は独立して指定する。
    {
        EditorOperator op;
        op.id       = "render.set_navmesh_draw_mode";
        op.label    = "Set NavMesh Draw Mode";
        op.category = "Render";
        op.desc     = "Switches how the NavMesh overlay is drawn."
                      "areas shows the areaType coloring of NavMesh Modifiers,"
                      "portals shows connections between polygons,"
                      "voxels shows the bake cell classification (steep slope / step / obstacle / insufficient radius)."
                      "When navmesh_find_path returns found=false, tells apart the reason the path fails visually.";
        op.kind     = OpKind::Action;

        OpParam modeParam;
        modeParam.name       = "mode";
        modeParam.type       = OpParamType::String;
        modeParam.desc       = "Draw style";
        modeParam.enumValues = { "solid", "transparent", "areas", "portals", "voxels" };
        op.params = { modeParam };

        const auto toDrawMode = [](const std::string& mode) {
            using scene::NavMeshDrawMode;
            return LookupMode<NavMeshDrawMode>({{"transparent", NavMeshDrawMode::Transparent},
                {"areas", NavMeshDrawMode::Areas}, {"portals", NavMeshDrawMode::Portals},
                {"voxels", NavMeshDrawMode::Voxels}}, mode, NavMeshDrawMode::Solid);
        };
        op.exec = [toDrawMode](OpContext& c, const OpArgs& args) -> OpResult {
            c.ctx.projectSettings.debugView.navMeshDrawMode = toDrawMode(args.GetString("mode"));
            // 描き方だけ変えても表示が消えていれば何も起きないので、同時に点ける。
            c.ctx.projectSettings.debugView.showNavMesh = true;
            return OpResult::Ok();
        };
        op.checked = [toDrawMode](const OpContext& c, const OpArgs& args) {
            if (!args.Has("mode")) {
                return false;
            }
            return c.ctx.projectSettings.debugView.navMeshDrawMode == toDrawMode(args.GetString("mode"));
        };
        registry.Register(std::move(op));
    }

    // NavMesh のベイクは描画ではないが、登録先を分けると専用グループと EditorApp 登録列の二重管理が要る。debug.hot_reload と同じく category だけ Tools に寄せる。
    // 地形を彫った直後の NavMesh は古い形のままで、経路を引くと壁を通り抜ける経路が返る。sculpt の後は必ずこれを通す運用にする。
    {
        EditorOperator op;
        op.id       = "navmesh.bake_all";
        op.label    = "Bake All NavMesh";
        op.category = "Tools";
        op.desc     = "Rebakes the enabled NavMesh Surfaces in the scene. If surface is specified, only that Surface is baked (even if disabled)."
                      "After carving terrain or moving colliders, paths are still computed with the old NavMesh."
                      "The bake runs in the background, so completion of this operation only means that the bake has started.";
        op.kind          = OpKind::Action;
        op.deferredApply = true;

        OpParam surfaceParam;
        surfaceParam.name     = "surface";
        surfaceParam.type     = OpParamType::String;
        surfaceParam.desc     = "instanceId of the GameObject that has the NavMeshSurface to bake. If omitted, all enabled Surfaces in the scene.";
        surfaceParam.required = false;
        op.params = { surfaceParam };
        op.poll = [](const OpContext& c, const OpArgs&) { return c.ctx.activeScene != nullptr; };

        op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
            scene::Scene* activeScene = c.ctx.activeScene;
            if (!activeScene) {
                return OpResult::Err("NO_SCENE", "No scene is open.");
            }
            const std::string id = args.GetString("surface");
            std::vector<std::string> targets;
            for (scene::EntityID eid : activeScene->GetEntities<scene::NavMeshSurfaceComponent>()) {
                scene::GameObject* surfaceGo = activeScene->GetGameObject(eid);
                auto* surface = activeScene->GetComponent<scene::NavMeshSurfaceComponent>(eid);
                if (surfaceGo == nullptr || surface == nullptr) {
                    continue;
                }
                if (!id.empty() && surfaceGo->instanceId != id) {
                    continue;
                }
                if (id.empty() && !surface->enabled) {
                    continue;
                }
                targets.push_back(surfaceGo->instanceId);
            }
            if (targets.empty()) {
                return OpResult::Err("NO_NAVMESH_SURFACE", id.empty()
                    ? "There is no enabled NavMesh Surface in the scene."
                    : "NavMeshSurfaceComponent not found: " + id);
            }

            OpData surfaceIds = OpData::MakeArray();
            for (const std::string& target : targets) {
                surfaceIds.Push(OpData(target));
            }
            OpData detail = OpData::MakeObject();
            detail.Set("surfaces", std::move(surfaceIds));
            // ベイクはバックグラウンドスレッドで走る。完了は navmesh_get_state で確認させる。
            detail.Set("async", OpData(true));
            detail.Set("poll", OpData("Check that bakeState=done with navmesh_get_state."));

            // Undo はベイク要求を取り消せない (結果は Terrain/Collider から再生成されるキャッシュでシーンにも保存されない)。履歴に残すのは AI が操作列を追えるようにするため。
            const auto targetsShared = std::make_shared<std::vector<std::string>>(std::move(targets));
            const auto request = [activeScene, targetsShared]() {
                for (const std::string& target : *targetsShared) {
                    if (scene::GameObject* g = activeScene->FindByGuid(target)) {
                        if (auto* surface = g->GetComponent<scene::NavMeshSurfaceComponent>()) {
                            surface->needsBake = true;
                        }
                    }
                }
            };
            OpResult result;
            result.message = std::to_string(targetsShared->size()) + " surface(s): bake started";
            result.command = std::make_unique<LambdaCommand>(
                HistoryLabel(c, "Bake NavMesh"), request, request);
            result.commandApplied = false;
            OpData data = OpData::MakeObject();
            data.Set("detail", std::move(detail));
            result.data = std::move(data);
            return result;
        };
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
