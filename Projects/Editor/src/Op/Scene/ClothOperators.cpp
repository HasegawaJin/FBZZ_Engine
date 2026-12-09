/// @file    ClothOperators.cpp
/// @brief   静的・スキンメッシュの布アセット書き出しと固定点編集。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Tools/ControlPointEditing.hpp>
#include <Engine/Asset/Physics/ClothAsset.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Scene/Components/Physics/ClothComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <charconv>
#include <sstream>
#include <cmath>
#include <map>

namespace fbzz::editor {
void RegisterClothOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "cloth.export_mesh";
    op.label = "Export Selected Mesh as Cloth";
    op.category = "Cloth";
    op.desc = "Saves the selected static or skinned mesh as a Cloth. For skins, bone names, inverse binds and 4 weights are also transferred.";
    op.caution = "When simulationAsset is specified, the selected mesh is bound to that low-resolution cloth. Both must be in the same model space. submesh is a local slot index.";
    op.kind = OpKind::Action;
    OpParam submesh;
    submesh.name = "submesh";
    submesh.type = OpParamType::Int;
    submesh.required = false;
    submesh.defaultValue = 0;
    OpParam simulationAsset;
    simulationAsset.name = "simulationAsset";
    simulationAsset.type = OpParamType::String;
    simulationAsset.required = false;
    simulationAsset.defaultValue = std::string{};
    OpParam maxDistance;
    maxDistance.name = "maxBindDistance";
    maxDistance.type = OpParamType::Float;
    maxDistance.required = false;
    maxDistance.defaultValue = 0.1f;
    op.params = {submesh, simulationAsset, maxDistance};
    op.poll = [](const OpContext& context, const OpArgs& args) {
        auto* go = context.ctx.GetSelectedGO();
        if (!go || (context.ctx.playMode && !context.ctx.playMode->IsInEditor()) || context.ctx.projectRoot.empty()
            || go->GetComponent<scene::ClothComponent>()) {
            return false;
        }
        if (const auto* skin = go->GetComponent<scene::SkinnedMeshRenderer>())
            return skin->model && skin->model->skeleton && args.GetInt("submesh", 0) >= 0
                && skin->SubmeshMesh(static_cast<size_t>(args.GetInt("submesh", 0)));
        const auto* renderer = go->GetComponent<scene::MeshRenderer>();
        return renderer && renderer->mesh && !renderer->mesh->isSkinned;
    };
    op.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = context.ctx.GetSelectedGO();
        auto* meshRenderer = go ? go->GetComponent<scene::MeshRenderer>() : nullptr;
        auto* skin = go ? go->GetComponent<scene::SkinnedMeshRenderer>() : nullptr;
        asset::ClothAsset cloth;
        bool created = false;
        if (skin) {
            const int slot = args.GetInt("submesh", 0);
            const auto* mesh = slot >= 0 ? skin->SubmeshMesh(static_cast<size_t>(slot)) : nullptr;
            if (!mesh || !skin->model || !skin->model->skeleton) {
                return OpResult::Err("NO_MESH", "Specify a submesh of a valid skinned mesh.");
            }
            created = asset::CreateSkinnedClothAsset(*mesh, *skin->model->skeleton, {}, cloth);
        } else if (meshRenderer && meshRenderer->mesh) {
            created = asset::CreateClothAsset(*meshRenderer->mesh, {}, cloth);
        } else {
            return OpResult::Err("NO_MESH", "Select a mesh.");
        }
        if (!created) {
            return OpResult::Err("INVALID_MESH", "Check the shape, bone names, bind matrices and weights. Morphs are not transferred.");
        }
        const auto simulationPath = args.GetString("simulationAsset");
        if (!simulationPath.empty()) {
            asset::ClothAsset simulation, bound;
            const auto reference = asset::AssetDatabase::IsGuidRef(simulationPath)
                ? asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(simulationPath)) : simulationPath;
            const auto path = util::path_util::FromUtf8(context.ctx.projectRoot) / util::path_util::FromUtf8(reference);
            if (reference.empty() || !asset::LoadClothAssetFromFile(util::path_util::ToUtf8(path),simulation)) {
                return OpResult::Err("INVALID_SIMULATION", "Could not load the low-resolution .cloth.");
            }
            renderer::Mesh renderMesh;
            renderMesh.cpuVertices = cloth.vertices;
            renderMesh.cpuIndices = cloth.indices;
            if (!asset::BindClothRenderMesh(simulation,renderMesh,args.GetFloat("maxBindDistance",0.1f),bound)) {
                return OpResult::Err("BIND_FAILED", "Check the model space, binding distance and shape. The search limit is 20 million (render vertex count x physics triangle count).");
            }
            cloth = std::move(bound);
        }
        const auto path = asset::ProjectAssetsDirPath(util::path_util::FromUtf8(context.ctx.projectRoot)) / "Cloth"
            / (asset::AssetDatabase::GenerateGuid() + ".cloth");
        const std::string filename = util::path_util::ToUtf8(path);
        if (!asset::SaveClothAssetToFile(filename, cloth)) {
            return OpResult::Err("WRITE_FAILED", "Could not save the cloth asset.");
        }
        const std::string guid = asset::AssetDatabase::GuidFromPath(filename);
        if (guid.empty()) {
            return OpResult::Err("META_FAILED", "The cloth was saved but the .meta could not be created: " + filename);
        }
        context.ctx.requests.Post(request::RefreshAssetBrowser{});
        context.ctx.requests.Post(request::RevealAsset{ filename, true });
        OpResult result;
        result.message = "Cloth saved: guid:" + guid + " (" + filename + ")";
        return result;
    };
    registry.Register(std::move(op));

    EditorOperator toggle;
    toggle.id = "cloth.paint_mode";
    toggle.label = "Paint Cloth Pins";
    toggle.category = "Cloth";
    toggle.desc = "Toggles the pin brush of the selected cloth. Shift releases pins, and vertices behind are also affected.";
    toggle.kind = OpKind::Action;
    toggle.poll = [](const OpContext& c, const OpArgs&) {
        auto* go = c.ctx.GetSelectedGO();
        return c.ctx.clothPinPainting || (go && go->GetComponent<scene::ClothComponent>()
            && (!c.ctx.playMode || c.ctx.playMode->IsInEditor()));
    };
    toggle.checked = [](const OpContext& c, const OpArgs&) { return c.ctx.clothPinPainting; };
    toggle.exec = [](OpContext& c, const OpArgs&) {
        c.ctx.clothPinPainting = !c.ctx.clothPinPainting;
        return OpResult::Ok();
    };
    registry.Register(std::move(toggle));

    EditorOperator paint;
    paint.id = "cloth.paint_pins";
    paint.label = "Apply Cloth Pin Stroke";
    paint.category = "Cloth";
    paint.desc = "Pins or unpins the space-separated physics particle indices. One stroke is one Undo entry.";
    paint.kind = OpKind::Mutation;
    paint.undoLabel = "Paint Cloth Pins";
    OpParam node;
    node.name = "node";
    node.type = OpParamType::NodeId;
    node.required = false;
    OpParam particles;
    particles.name = "particles";
    particles.type = OpParamType::String;
    OpParam pin;
    pin.name = "pin";
    pin.type = OpParamType::Bool;
    pin.required = false;
    pin.defaultValue = true;
    paint.params = {node, particles, pin};
    paint.poll = [](const OpContext& c, const OpArgs&) {
        return c.ctx.activeScene && (!c.ctx.playMode || c.ctx.playMode->IsInEditor());
    };
    paint.exec = [](OpContext& c, const OpArgs& args) {
        auto* go = args.GetString("node").empty() ? c.ctx.GetSelectedGO() : c.ctx.activeScene->FindByGuid(args.GetString("node"));
        auto* cloth = go ? go->GetComponent<scene::ClothComponent>() : nullptr;
        if (!cloth || !cloth->enabled || !cloth->runtime.initialized || cloth->runtime.failed) {
            return OpResult::Err("NOT_READY", "Select a valid cloth whose rendering initialization has completed.");
        }
        if (cloth->runtime.appliedAsset != cloth->clothAssetPath
            || (cloth->clothAssetPath.empty() && (cloth->runtime.shape[2] != static_cast<float>(cloth->segments)
                || (!cloth->overridePins && cloth->runtime.shape[4] != static_cast<float>((cloth->pinTop ? 1 : 0) | (cloth->pinLeft ? 2 : 0)))))) {
            return OpResult::Err("NOT_READY", "Wait for reinitialization after the shape change.");
        }
        const size_t count = cloth->runtime.restLocal.size();
        std::vector<bool> selected(count, false), fixed(count, false);
        std::istringstream input(args.GetString("particles"));
        std::string token;
        bool any = false;
        while (input >> token) {
            int id = -1;
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), id);
            if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || id < 0 || static_cast<size_t>(id) >= count) {
                return OpResult::Err("BAD_PARTICLE", "A particle index is invalid. No changes were applied.");
            }
            selected[id] = true;
            any = true;
        }
        const bool beforeOverride = cloth->overridePins;
        const auto before = cloth->pinnedParticles;
        if (beforeOverride) {
            for (int id : before) {
                if (id < 0 || static_cast<size_t>(id) >= count) {
                    return OpResult::Err("BAD_PINS", "Fix the existing pin indices.");
                }
                fixed[id] = true;
            }
        } else {
            for (uint32_t id : cloth->runtime.pins) {
                if (id >= count) {
                    return OpResult::Err("BAD_PINS", "Wait for the cloth to reinitialize.");
                }
                fixed[id] = true;
            }
        }
        const auto original = fixed;
        for (size_t i = 0; i < count; ++i) if (selected[i]) fixed[i] = args.GetBool("pin", true);
        if (!any || fixed == original) {
            OpResult result;
            result.noChange = true;
            return result;
        }
        std::vector<int> after;
        for (size_t i = 0; i < count; ++i) if (fixed[i]) after.push_back(static_cast<int>(i));
        EditorContext* context = &c.ctx;
        const std::string guid = go->instanceId;
        auto* owner = c.ctx.activeScene;
        const auto apply = [context, owner, guid](bool overridePins, const std::vector<int>& values) {
            if (context->activeScene != owner) {
                return;
            }
            auto* target = owner->FindByGuid(guid);
            auto* component = target ? target->GetComponent<scene::ClothComponent>() : nullptr;
            if (!component) {
                return;
            }
            component->overridePins = overridePins;
            component->pinnedParticles = values;
            if (context->markSceneDirty) {
                context->markSceneDirty();
            }
        };
        apply(true, after);
        OpResult result;
        result.command = std::make_unique<LambdaCommand>("Paint Cloth Pins", [apply, after] { apply(true, after); }, [apply, beforeOverride, before] { apply(beforeOverride, before); });
        return result;
    };
    registry.Register(std::move(paint));

    EditorOperator distancePaint;
    distancePaint.id = "cloth.paint_max_distance";
    distancePaint.label = "Apply Cloth Max Distance Stroke";
    distancePaint.category = "Cloth";
    distancePaint.desc = "Sets the maximum travel distance [m] per particle. inherit=true clears the override. Pins and explicit attachments take priority.";
    distancePaint.kind = OpKind::Mutation;
    distancePaint.undoLabel = "Paint Cloth Max Distance";
    OpParam distance;
    distance.name = "distance";
    distance.type = OpParamType::Float;
    distance.required = false;
    distance.defaultValue = 0.1f;
    OpParam inherit;
    inherit.name = "inherit";
    inherit.type = OpParamType::Bool;
    inherit.required = false;
    inherit.defaultValue = false;
    distancePaint.params = {node,particles,distance,inherit};
    distancePaint.poll = [](const OpContext& c, const OpArgs&) {
        return c.ctx.activeScene && (!c.ctx.playMode || c.ctx.playMode->IsInEditor());
    };
    distancePaint.exec = [](OpContext& c, const OpArgs& args) {
        auto* go = args.GetString("node").empty() ? c.ctx.GetSelectedGO() : c.ctx.activeScene->FindByGuid(args.GetString("node"));
        auto* cloth = go ? go->GetComponent<scene::ClothComponent>() : nullptr;
        if (!cloth || !cloth->enabled || !cloth->runtime.initialized || cloth->runtime.failed
            || cloth->runtime.appliedAsset != cloth->clothAssetPath
            || (cloth->clothAssetPath.empty() && cloth->runtime.shape[2] != static_cast<float>(cloth->segments))) {
            return OpResult::Err("NOT_READY", "Select a cloth whose shape initialization has completed.");
        }
        const float value = args.GetFloat("distance",0.1f);
        if (!std::isfinite(value) || value < 0 || value > 100.0f) {
            return OpResult::Err("BAD_DISTANCE", "The distance must be a finite value between 0 and 100 m.");
        }
        const size_t count = cloth->runtime.restLocal.size();
        std::map<int,float> values;
        for (const auto& entry : cloth->maxDistances) {
            if (entry.particle < 0 || static_cast<size_t>(entry.particle) >= count || !std::isfinite(entry.distance)
                || entry.distance < 0 || !values.emplace(entry.particle,entry.distance).second) {
                return OpResult::Err("BAD_DISTANCES", "Fix the existing particle indices, distances and duplicates.");
            }
        }
        const auto original = values;
        std::istringstream input(args.GetString("particles"));
        std::string token;
        while (input >> token) {
            int id = -1;
            const auto parsed = std::from_chars(token.data(),token.data()+token.size(),id);
            if (parsed.ec != std::errc{} || parsed.ptr != token.data()+token.size() || id < 0 || static_cast<size_t>(id) >= count) {
                return OpResult::Err("BAD_PARTICLE", "A particle index is invalid. No changes were applied.");
            }
            if (args.GetBool("inherit",false)) {
                values.erase(id);
            } else {
                values[id] = value;
            }
        }
        if (values == original) {
            OpResult result;
            result.noChange = true;
            return result;
        }
        const auto before = cloth->maxDistances;
        std::vector<scene::ClothMaxDistance> after;
        for (const auto& [id,radius] : values) {
            after.push_back({id,radius});
        }
        EditorContext* context = &c.ctx;
        auto* owner = c.ctx.activeScene;
        const std::string guid = go->instanceId;
        const auto apply = [context,owner,guid](const std::vector<scene::ClothMaxDistance>& entries) {
            if (context->activeScene != owner) {
                return;
            }
            auto* target = owner->FindByGuid(guid);
            auto* component = target ? target->GetComponent<scene::ClothComponent>() : nullptr;
            if (!component) {
                return;
            }
            component->maxDistances = entries;
            if (context->markSceneDirty) {
                context->markSceneDirty();
            }
        };
        apply(after);
        OpResult result;
        result.command = std::make_unique<LambdaCommand>("Paint Cloth Max Distance", [apply, after] { apply(after); }, [apply, before] { apply(before); });
        return result;
    };
    registry.Register(std::move(distancePaint));

    EditorOperator motion;
    motion.id = "cloth.set_motion";
    motion.label = "Adjust Cloth Motion";
    motion.category = "Cloth";
    motion.desc = "Applies bending, stretching, damping and world wind speed as a single Undo entry.";
    motion.kind = OpKind::Mutation;
    motion.undoLabel = "Adjust Cloth Motion";
    motion.params = {node};
    for (const char* name : {"bendCompliance", "stretchCompliance", "damping"}) {
        OpParam parameter;
        parameter.name = name;
        parameter.type = OpParamType::Float;
        parameter.required = false;
        motion.params.push_back(std::move(parameter));
    }
    OpParam windParameter;
    windParameter.name = "windVelocity";
    windParameter.type = OpParamType::Vec3;
    windParameter.required = false;
    motion.params.push_back(std::move(windParameter));
    motion.poll = [](const OpContext& c, const OpArgs&) { return IsControlPointAuthoringAllowed(c.ctx); };
    motion.exec = [](OpContext& c, const OpArgs& args) {
        auto* object = c.ctx.ResolveEditable(args.GetString("node").empty() ? c.ctx.GetSelectedGO() : c.ctx.activeScene->FindByGuid(args.GetString("node")));
        auto* cloth = object ? object->GetComponent<scene::ClothComponent>() : nullptr;
        if (!cloth) {
            return OpResult::Err("NO_CLOTH", "Select a cloth that can be edited.");
        }
        const auto before = cloth->settings;
        auto after = before;
        const bool bend = args.Has("bendCompliance"), stretch = args.Has("stretchCompliance");
        const bool damping = args.Has("damping"), wind = args.Has("windVelocity");
        if (bend) {
            after.bendCompliance = args.GetFloat("bendCompliance");
        }
        if (stretch) {
            after.stretchCompliance = args.GetFloat("stretchCompliance");
        }
        if (damping) {
            after.damping = args.GetFloat("damping");
        }
        if (wind) {
            after.windVelocity = args.GetVec3("windVelocity");
        }
        // 今回指定された布の係数と風速だけを検査する。
        constexpr char INVALID_MOTION[] = "Bending, stretching and damping must be 0 or more, and wind must be a finite value.";
        const auto nonnegative = [](float value) {
            return std::isfinite(value) && value >= 0.0f;
        };
        const bool invalidClothResponse = (bend && !nonnegative(after.bendCompliance))
            || (stretch && !nonnegative(after.stretchCompliance)) || (damping && !nonnegative(after.damping));
        if (invalidClothResponse) {
            return OpResult::Err("BAD_MOTION", INVALID_MOTION);
        }
        if (wind) {
            const auto& velocity = after.windVelocity;
            if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z)) {
                return OpResult::Err("BAD_MOTION", INVALID_MOTION);
            }
        }

        if ((!bend || before.bendCompliance == after.bendCompliance) && (!stretch || before.stretchCompliance == after.stretchCompliance)
            && (!damping || before.damping == after.damping) && (!wind || before.windVelocity == after.windVelocity)) {
            OpResult result;
            result.noChange = true;
            return result;
        }
        auto* context = &c.ctx;
        auto* owner = c.ctx.activeScene;
        const auto entity = object->GetID();
        const auto generation = owner->GetRenderSceneGeneration();
        const auto lifetime = owner->GetComponentLifetime<scene::ClothComponent>(entity);
        // Undo/Redoは要求された4項目だけを戻し、別の接触設定や再作成されたComponentを上書きしない。
        const auto apply = [context, owner, entity, generation, lifetime, bend, stretch, damping, wind](
                               const physics::ClothSettings& values, std::string& reason) {
            if (context->activeScene != owner || owner->GetRenderSceneGeneration() != generation
                || owner->GetComponentLifetime<scene::ClothComponent>(entity) != lifetime) {
                reason = "The cloth or Scene being edited has changed.";
                return false;
            }
            auto* target = owner->GetComponent<scene::ClothComponent>(entity);
            if (!target) {
                reason = "The cloth being edited was not found.";
                return false;
            }
            if (bend) {
                target->settings.bendCompliance = values.bendCompliance;
            }
            if (stretch) {
                target->settings.stretchCompliance = values.stretchCompliance;
            }
            if (damping) {
                target->settings.damping = values.damping;
            }
            if (wind) {
                target->settings.windVelocity = values.windVelocity;
            }
            if (context->markSceneDirty) {
                context->markSceneDirty();
            }
            return true;
        };
        auto command = std::make_unique<CheckedLambdaCommand>("Adjust Cloth Motion", [apply, after](std::string& reason) { return apply(after, reason); }, [apply, before](std::string& reason) { return apply(before, reason); });
        std::string reason;
        if (!command->TryExecute(reason)) {
            return OpResult::Err("CONFLICT", std::move(reason));
        }
        OpResult result;
        result.command = std::move(command);
        return result;
    };
    registry.Register(std::move(motion));
}
}
