/// @file    AnimatorOperatorSupport.cpp
/// @brief   Animator を編集する Operator 群が共有する、対象の解決・Undo command の組み立て・応答データ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include "Op/Animation/AnimatorOperatorSupport.hpp"

#include <Core/Util/FileSystem.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <algorithm>
#include <utility>

namespace fbzz::editor::animator_op {

std::string HistoryLabel(const OpContext& context, const char* label)
{
    if (context.source == OpInvocationSource::AUTOMATION) {
        return std::string("AI: ") + label;
    }
    return label;
}

OpParam MakeParam(const char* name, OpParamType type, const char* desc)
{
    OpParam param;
    param.name     = name;
    param.type     = type;
    param.desc     = desc;
    param.required = false;
    return param;
}

OpParam DryRunParam()
{
    return MakeParam("dryRun", OpParamType::Bool, "true なら検証だけ行い、状態を変えずに実行予定を返す (バスの dryRun 用)");
}

OpResult DryRunResult(const std::string& would)
{
    OpData data = OpData::MakeObject();
    data.Set("dryRun", OpData(true));
    data.Set("would", OpData(would));
    return OpResult::Data(std::move(data));
}

OpParam NodeParam()
{
    return MakeParam("node", OpParamType::NodeId, "対象の Animator を持つ GameObject。省略すると選択中のもの");
}

EditorOperator MakeDeferredMutation(const char* id, const char* label, const char* desc, const char* undoLabel)
{
    EditorOperator op;
    op.id            = id;
    op.label         = label;
    op.category      = "Animation";
    op.desc          = desc;
    op.kind          = OpKind::Mutation;
    op.undoLabel     = undoLabel;
    op.deferredApply = true;
    return op;
}

bool ResolveAnimatorTarget(const OpContext& context, const OpArgs& args, AnimatorTarget& target, OpResult& error)
{
    EditorContext& ctx = context.ctx;
    if (ctx.activeScene == nullptr) {
        error = OpResult::Err("NO_SCENE", "アクティブシーンがありません");
        return false;
    }
    const std::string id = args.GetString("node");
    scene::GameObject* owner = id.empty() ? ctx.GetSelectedGO() : ctx.activeScene->FindByGuid(id);
    if (owner == nullptr) {
        error = OpResult::Err("NODE_NOT_FOUND", "NodeId が見つかりません: " + id);
        return false;
    }
    scene::AnimatorComponent* animator = owner->GetComponent<scene::AnimatorComponent>();
    if (animator == nullptr) {
        error = OpResult::Err("NOT_PRESENT", "AnimatorComponent が装着されていません");
        return false;
    }
    target.animator   = animator;
    target.instanceId = owner->instanceId;
    return true;
}

bool FindGraph(scene::AnimatorComponent& animator, const std::string& layerName, GraphView& out)
{
    if (layerName.empty()) {
        out = { &animator.states, &animator.anyStateTransitions, &animator.defaultStateName };
        return true;
    }
    scene::AnimationLayer* layer = animator.FindLayer(layerName);
    if (layer == nullptr) {
        return false;
    }
    out = { &layer->states, &layer->anyStateTransitions, &layer->defaultStateName };
    return true;
}

GraphView ViewGraph(scene::AnimatorComponent& animator, const std::string& layerName)
{
    GraphView view;
    if (!FindGraph(animator, layerName, view)) {
        FindGraph(animator, std::string{}, view);
    }
    return view;
}

int FindStateIndex(const std::vector<scene::AnimationState>& states, const std::string& name)
{
    for (int index = 0; index < static_cast<int>(states.size()); ++index) {
        if (states[static_cast<size_t>(index)].name == name) {
            return index;
        }
    }
    return -1;
}

std::unique_ptr<ICommand> MakeAnimatorEditCommand(const OpContext& context, const std::string& instanceId,
                                                  std::string description,
                                                  std::function<void(scene::AnimatorComponent&)> edit)
{
    scene::Scene* scene = context.ctx.activeScene;
    const std::function<void()> markDirty = context.ctx.markSceneDirty;
    const auto findAnimator = [scene, instanceId]() -> scene::AnimatorComponent* {
        scene::GameObject* owner = scene->FindByGuid(instanceId);
        return owner != nullptr ? owner->GetComponent<scene::AnimatorComponent>() : nullptr;
    };

    auto beforeStates = std::make_shared<std::vector<scene::AnimationState>>();
    auto beforeAny    = std::make_shared<std::vector<scene::AnimationTransition>>();
    auto beforeParams = std::make_shared<std::vector<scene::AnimatorParameter>>();
    // layers もスナップショット対象に含める。レイヤーは独自のステートマシン・マスク参照・加算設定を持つ編集対象なので、含めないとレイヤー操作だけ Undo が効かなくなる。
    auto beforeLayers = std::make_shared<std::vector<scene::AnimationLayer>>();

    return std::make_unique<LambdaCommand>(std::move(description),
        [findAnimator, edit, beforeStates, beforeAny, beforeParams, beforeLayers, markDirty]() {
            scene::AnimatorComponent* animator = findAnimator();
            if (animator == nullptr) {
                return;
            }
            *beforeStates = animator->states;
            *beforeAny    = animator->anyStateTransitions;
            *beforeParams = animator->parameters;
            *beforeLayers = animator->layers;
            edit(*animator);
            if (markDirty) {
                markDirty();
            }
        },
        [findAnimator, beforeStates, beforeAny, beforeParams, beforeLayers, markDirty]() {
            scene::AnimatorComponent* animator = findAnimator();
            if (animator == nullptr) {
                return;
            }
            animator->states                = *beforeStates;
            animator->anyStateTransitions   = *beforeAny;
            animator->parameters            = *beforeParams;
            animator->layers                = *beforeLayers;
            animator->currentStateName.clear();
            animator->blendToState.clear();
            animator->stateTime   = 0.0f;
            animator->blendWeight = 0.0f;
            if (markDirty) {
                markDirty();
            }
        });
}

OpResult DeferredResult(std::unique_ptr<ICommand> command)
{
    OpResult result;
    result.command        = std::move(command);
    result.commandApplied = false;
    return result;
}

std::optional<std::string> ArgString(const OpArgs& args, const char* name)
{
    if (!args.Has(name)) {
        return std::nullopt;
    }
    return args.GetString(name);
}

std::optional<float> ArgFloat(const OpArgs& args, const char* name)
{
    if (!args.Has(name)) {
        return std::nullopt;
    }
    return args.GetFloat(name);
}

std::optional<int> ArgInt(const OpArgs& args, const char* name)
{
    if (!args.Has(name)) {
        return std::nullopt;
    }
    return args.GetInt(name);
}

std::optional<bool> ArgBool(const OpArgs& args, const char* name)
{
    if (!args.Has(name)) {
        return std::nullopt;
    }
    return args.GetBool(name);
}

bool ReadDataNumber(const OpData& data, double& out)
{
    if (data.IsInt()) {
        out = static_cast<double>(data.AsInt64());
        return true;
    }
    if (data.IsFloat()) {
        out = data.AsDouble();
        return true;
    }
    return false;
}

const char* AnimatorParamTypeName(scene::ParamType type)
{
    switch (type) {
    case scene::ParamType::Float:
        return "float";
    case scene::ParamType::Int:
        return "int";
    case scene::ParamType::Bool:
        return "bool";
    case scene::ParamType::Trigger:
        return "trigger";
    }
    return "unknown";
}

OpData AnimatorParamValueData(const scene::AnimatorParameter& param)
{
    switch (param.type) {
    case scene::ParamType::Float:
        return OpData(param.floatValue);
    case scene::ParamType::Int:
        return OpData(param.intValue);
    case scene::ParamType::Bool:
    case scene::ParamType::Trigger:
        return OpData(param.boolValue);
    }
    return OpData();
}

OpData BuildAnimatorStateData(const scene::AnimatorComponent& animator)
{
    OpData clips = OpData::MakeArray();
    for (size_t index = 0; index < animator.ClipCount(); ++index) {
        const auto& clip = animator.ClipAt(index);
        OpData entry = OpData::MakeObject();
        entry.Set("index", OpData(static_cast<int>(index)));
        entry.Set("name", OpData(clip.name));
        entry.Set("duration", OpData(clip.GetDurationSeconds()));
        entry.Set("frameRate", OpData(clip.frameRate));
        clips.Push(std::move(entry));
    }
    OpData result = OpData::MakeObject();
    result.Set("playing", OpData(animator.playing));
    result.Set("enabled", OpData(animator.enabled));
    result.Set("state", OpData(animator.currentStateName));
    result.Set("stateTime", OpData(animator.stateTime));
    result.Set("normalizedTime", OpData(animator.GetNormalizedTime()));
    result.Set("blendToState", OpData(animator.GetBlendToState()));
    result.Set("blendWeight", OpData(animator.blendWeight));
    result.Set("poseLodEnabled", OpData(animator.poseLodEnabled));
    result.Set("poseEvaluatedThisFrame", OpData(animator.poseEvaluatedThisFrame));
    result.Set("poseEvaluationCount", OpData(static_cast<double>(animator.poseEvaluationCount)));
    result.Set("boneBakeMode", OpData(animator.boneBakeMode));
    result.Set("boneBakeActive", OpData(animator.boneBake.active));
    result.Set("boneBakeFallback", OpData(scene::BoneBakeFallbackName(animator.boneBake.fallback)));
    result.Set("boneBakeStatus", OpData(static_cast<int>(animator.boneBake.bakeStatus)));
    result.Set("clips", std::move(clips));
    return result;
}

bool ResolveAvatarMaskPath(const EditorContext& ctx, const std::string& path, std::string& outAbsPath, OpResult& error)
{
    if (path.empty()) {
        error = OpResult::Err("BAD_ARG", "path が必要です");
        return false;
    }
    const std::string lower = util::StringUtils::ToLower(util::FileSystem::GetExtension(path));
    if (lower != ".mask") {
        error = OpResult::Err("BAD_ARG", "path は .mask である必要があります: " + path);
        return false;
    }
    // "Assets/..." 相対も絶対も受ける。projectRoot 配下へ閉じ込める。
    outAbsPath = util::FileSystem::IsChildPathText(path, ctx.projectRoot)
        ? path
        : util::FileSystem::PathToUtf8(
              util::FileSystem::PathFromUtf8(ctx.projectRoot) /
              util::FileSystem::PathFromUtf8(path));
    return true;
}

OpData AvatarMaskData(const asset::AvatarMaskAsset& mask, const std::string& path)
{
    OpData result = OpData::MakeObject();
    result.Set("path", OpData(path));
    result.Set("name", OpData(mask.name));
    result.Set("defaultInclude", OpData(mask.defaultInclude));
    result.Set("skeletonSourcePath", OpData(mask.skeletonSourcePath));
    OpData entries = OpData::MakeArray();
    for (const auto& boneEntry : mask.entries) {
        OpData entry = OpData::MakeObject();
        entry.Set("bone", OpData(boneEntry.bonePath));
        entry.Set("weight", OpData(boneEntry.weight));
        entry.Set("includeChildren", OpData(boneEntry.includeChildren));
        entry.Set("blendDepth", OpData(boneEntry.blendDepth));
        entries.Push(std::move(entry));
    }
    result.Set("entries", std::move(entries));
    return result;
}

} // namespace fbzz::editor::animator_op
