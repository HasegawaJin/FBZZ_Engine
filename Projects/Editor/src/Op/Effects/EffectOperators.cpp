/// @file    EffectOperators.cpp
/// @brief   ParticleEmitter / VFXComponent の再生制御 Operator。
/// @author  Hasegawa Jin
/// @date    2026-08-22

/// @note Inspector にはエフェクト再生・停止・リセットの操作があるが、AI からはアセット編集しかできず
/// @note シーン上の実体を同じ手順で確認できなかった。コンポーネント共通 API を呼ぶ薄い Operator にまとめる。
/// @note 再生状態はランタイム操作なので Undo には載せない。
#include <Engine/Scene/Components/VFX/VFXElement.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include "AudioControlOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

scene::GameObject* ResolveEffectNode(const OpContext& context, const std::string& nodeId)
{
    if (context.ctx.activeScene == nullptr) {
        return nullptr;
    }
    if (nodeId.empty()) {
        return context.ctx.GetSelectedGO();
    }
    return context.ctx.activeScene->FindByGuid(nodeId);
}

bool IsParticleAction(const std::string& action)
{
    return action == "play" || action == "pause" || action == "restart"
        || action == "stop" || action == "clear" || action == "burst";
}

bool IsVFXAction(const std::string& action)
{
    return action == "play" || action == "pause" || action == "resume"
        || action == "restart" || action == "stop" || action == "trigger";
}

} // namespace

void RegisterEffectOperators(OperatorRegistry& registry)
{
    RegisterAudioControlOperators(registry);

    EditorOperator op;
    op.id        = "effects.control";
    op.label     = "Control Effect";
    op.category  = "Effects";
    op.desc      = "Controls a ParticleEmitter or VFXComponent in the scene."
                   "Particle supports play / pause / restart / stop / clear / burst,"
                   "and VFX supports play / pause / resume / restart / stop / trigger.";
    op.caution   = "Changes the playback state and runtime particles, but is not recorded in the scene-edit Undo history.";
    op.kind      = OpKind::Action;

    OpParam nodeParam;
    nodeParam.name = "node";
    nodeParam.type = OpParamType::NodeId;
    nodeParam.desc = "GameObject that has the target Effect Component. Defaults to the selected one";
    nodeParam.required = false;

    OpParam actionParam;
    actionParam.name = "action";
    actionParam.type = OpParamType::String;
    actionParam.desc = "play / pause / resume / restart / stop / clear / burst / trigger";

    OpParam countParam;
    countParam.name = "count";
    countParam.type = OpParamType::Int;
    countParam.desc = "Burst count for Particle (default 10, 1-100000)";
    countParam.required = false;
    countParam.defaultValue = 10;

    OpParam nameParam;
    nameParam.name = "name";
    nameParam.type = OpParamType::String;
    nameParam.desc = "Trigger name for VFX (must match VFXElement::trigger)";
    nameParam.required = false;

    op.params = { nodeParam, actionParam, countParam, nameParam };
    op.poll = [](const OpContext& context, const OpArgs& args) {
        scene::GameObject* go = ResolveEffectNode(context, args.GetString("node"));
        if (go == nullptr) {
            return false;
        }
        const std::string action = args.GetString("action");
        const bool hasParticle = go->GetComponent<scene::ParticleEmitter>() != nullptr;
        const bool hasVFX = go->GetComponent<scene::VFXComponent>() != nullptr;
        const bool validBurst = args.GetInt("count", 10) >= 1
            && args.GetInt("count", 10) <= 100000;
        const bool validTrigger = !args.GetString("name").empty();
        const bool particleAvailable = hasParticle && IsParticleAction(action)
            && (action != "burst" || validBurst);
        const bool vfxAvailable = hasVFX && IsVFXAction(action)
            && (action != "trigger" || validTrigger);
        return particleAvailable || vfxAvailable;
    };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::GameObject* go = ResolveEffectNode(context, args.GetString("node"));
        if (go == nullptr) {
            return OpResult::Err("NO_NODE", "The target GameObject was not found.");
        }

        const std::string action = args.GetString("action");
        bool applied = false;
        if (auto* particle = go->GetComponent<scene::ParticleEmitter>();
            particle != nullptr && IsParticleAction(action)) {
            if (action == "play") {
                particle->Play();
            } else if (action == "pause") {
                particle->Pause();
            } else if (action == "restart") {
                particle->Play(true);
            } else if (action == "stop") {
                particle->Stop();
            } else if (action == "clear") {
                particle->ClearParticles();
            } else {
                const int count = args.GetInt("count", 10);
                if (count < 1 || count > 100000) {
                    return OpResult::Err("BAD_ARG", "count must be 1-100000.");
                }
                particle->Burst(count);
            }
            applied = true;
        }

        if (auto* vfx = go->GetComponent<scene::VFXComponent>();
            vfx != nullptr && IsVFXAction(action)) {
            if (action == "play" || action == "resume") {
                vfx->Resume();
            } else if (action == "pause") {
                vfx->Pause();
            } else if (action == "restart") {
                vfx->Restart();
            } else if (action == "stop") {
                vfx->Stop();
            } else {
                const std::string name = args.GetString("name");
                if (name.empty()) {
                    return OpResult::Err("BAD_ARG", "trigger requires name.");
                }
                vfx->Trigger(name);
            }
            applied = true;
        }

        if (applied) {
            return OpResult::Ok();
        }
        if (go->GetComponent<scene::ParticleEmitter>() != nullptr
            || go->GetComponent<scene::VFXComponent>() != nullptr) {
            return OpResult::Err("BAD_ARG", "This action is not supported by the target component.");
        }
        return OpResult::Err("NOT_PRESENT", "There is no ParticleEmitter or VFXComponent.");
    };

    registry.Register(std::move(op));
}

} // namespace fbzz::editor
