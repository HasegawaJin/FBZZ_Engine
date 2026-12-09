/// @file    AudioControlOperators.cpp
/// @brief   AudioSourceComponent の再生制御 (play / stop / pause / resume) を Undo 可能な操作として公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AudioSource は pending フラグを立てると AudioSystem が次フレームに実行する。Undo 可能にするのは、transaction で束ねたときも戻せるようにするため。
/// @note 適用前の command を返す (deferredApply)。適用・dryRun・transaction は呼び出し側が行う。
/// @note エフェクトの再生制御 (effects.control) は Undo に載らない Action。こちらは AI の操作列を Undo で戻せるよう Mutation にしている。
#include "AudioControlOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

void RegisterAudioControlOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id            = "audio.control";
    op.label         = "Control Audio Source";
    op.category      = "Audio";
    op.desc          = "Plays, stops, pauses or resumes an AudioSourceComponent (play / stop / pause / resume). AudioSystem performs playback on the next frame.";
    op.kind          = OpKind::Mutation;
    op.undoLabel     = "Audio Control";
    op.deferredApply = true;

    OpParam nodeParam;
    nodeParam.name     = "node";
    nodeParam.type     = OpParamType::NodeId;
    nodeParam.desc     = "GameObject that has an AudioSourceComponent";
    nodeParam.required = true;

    OpParam actionParam;
    actionParam.name     = "action";
    actionParam.type     = OpParamType::String;
    actionParam.desc     = "play / stop / pause / resume";
    actionParam.required = false;
    op.params = { nodeParam, actionParam };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::Scene* scene = context.ctx.activeScene;
        if (scene == nullptr) {
            return OpResult::Err("NO_SCENE", "There is no active scene.");
        }
        const std::string id = args.GetString("node");
        scene::GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + id);
        }
        auto* source = go->GetComponent<scene::AudioSourceComponent>();
        if (source == nullptr) {
            return OpResult::Err("NOT_PRESENT", "No AudioSourceComponent is attached.");
        }
        const std::string action = util::StringUtils::ToLowerCopy(args.GetString("action"));
        if (action != "play" && action != "stop" && action != "pause" && action != "resume") {
            return OpResult::Err("BAD_ARG", "action must be play / stop / pause / resume.");
        }
        if (action == "play" && source->clipPath.empty()) {
            return OpResult::Err("NO_CLIP", "clipPath is empty (set it with component_set).");
        }
        const auto request = [scene, id](const std::string& requestedAction) {
            scene::GameObject* g = scene->FindByGuid(id);
            if (g == nullptr) {
                return;
            }
            auto* audio = g->GetComponent<scene::AudioSourceComponent>();
            if (audio == nullptr) {
                return;
            }
            if (requestedAction == "play") {
                audio->m_pendingPlay = true;
            } else if (requestedAction == "stop") {
                audio->m_pendingStop = true;
            } else if (requestedAction == "pause") {
                audio->m_pendingPause = true;
            } else if (requestedAction == "resume") {
                audio->m_pendingPlay = true;
            }
        };
        // 取り消し方向は再生なら停止・それ以外は再生。元の再生状態へ戻す。
        const std::string undoAction = (action == "play" || action == "resume") ? "stop"
            : (source->m_isPlaying ? "play" : "stop");
        OpResult result;
        result.command = std::make_unique<LambdaCommand>(
            HistoryLabel(context, "Audio Control"),
            [request, action]() { request(action); },
            [request, undoAction]() { request(undoAction); });
        result.commandApplied = false;
        return result;
    };
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
