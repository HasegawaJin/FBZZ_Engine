/// @file    AnimatorLayerOperators.cpp
/// @brief   Animator のレイヤー (追加・削除・設定) と Slot 再生 (上半身 / 下半身の出し分け) を編集する Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの animation.addLayer などの編集の実体は、型ごとに分けたこの Operator が持つ。バスは引数を読んでここを呼ぶだけ。
/// @note レイヤーを作れないと animation.add_state 等の layer 指定が使えない。レイヤー CRUD と Slot 再生を揃え、MCP から一連の操作を完結させる。
/// @note Slot はランタイム状態だが、他の編集と同じ Undo 可能な command に載せる。dryRun 判定と履歴への積み込みを呼び出し側へ任せられるため。
/// @note 検証の順序と符号は AI バスの応答の契約として固定する。引数はすべて required = false で宣言し、必須かどうかは exec が固定の符号で返す。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include "Op/Animation/AnimationOperatorsInternal.hpp"
#include "Op/Animation/AnimatorOperatorSupport.hpp"

#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

using namespace animator_op;

/// @brief mode 引数の文字列からレイヤーの合成方式を引く。未知文字列は false。
bool ParseLayerMode(const std::string& name, scene::AnimationLayerMode& out)
{
    if (name == "override") {
        out = scene::AnimationLayerMode::Override;
        return true;
    }
    if (name == "additive") {
        out = scene::AnimationLayerMode::Additive;
        return true;
    }
    return false;
}

/// @brief 既存レイヤーを対象にする Operator の共通の前半。Animator を解決し、layer 引数が実在することを確かめる。
/// @param[out] layerName layer 引数。
/// @param[out] error 失敗時のエラー。符号は NO_SCENE / NODE_NOT_FOUND / NOT_PRESENT / BAD_ARG / LAYER_NOT_FOUND。
bool ResolveExistingLayer(const OpContext& context, const OpArgs& args, AnimatorTarget& target, std::string& layerName, OpResult& error)
{
    if (!ResolveAnimatorTarget(context, args, target, error)) {
        return false;
    }
    layerName = args.GetString("layer");
    if (layerName.empty()) {
        error = OpResult::Err("BAD_ARG", "The target layer name is required.");
        return false;
    }
    if (target.animator->FindLayer(layerName) == nullptr) {
        error = OpResult::Err("LAYER_NOT_FOUND", "Layer not found: " + layerName);
        return false;
    }
    return true;
}

OpParam LayerParam()
{
    return MakeParam("layer", OpParamType::String, "Target layer name (required)");
}

OpResult ExecAddLayer(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    OpResult error;
    if (!ResolveAnimatorTarget(context, args, target, error)) {
        return error;
    }
    const std::string name = args.GetString("name");
    if (name.empty()) {
        return OpResult::Err("BAD_ARG", "Layer name is required.");
    }
    if (target.animator->FindLayer(name) != nullptr) {
        return OpResult::Err("DUPLICATE_LAYER", "A layer with the same name already exists: " + name);
    }

    scene::AnimationLayer prototype;
    prototype.name = name;
    if (const auto weight = ArgFloat(args, "weight")) {
        prototype.weight = std::clamp(*weight, 0.0f, 1.0f);
    }
    if (const auto mode = ArgString(args, "mode")) {
        if (!ParseLayerMode(*mode, prototype.mode)) {
            return OpResult::Err("BAD_ARG", "mode must be one of override/additive.");
        }
    }
    if (const auto enabled = ArgBool(args, "enabled")) {
        prototype.enabled = *enabled;
    }
    if (const auto maskPath = ArgString(args, "maskPath")) {
        prototype.mask.path = *maskPath;
    }
    if (const auto source = ArgString(args, "additiveSourcePath")) {
        prototype.additiveReference.sourcePath = *source;
    }
    if (const auto clip = ArgString(args, "additiveClipName")) {
        prototype.additiveReference.clipName = *clip;
    }
    if (const auto time = ArgFloat(args, "additiveTime")) {
        prototype.additiveReference.time = *time;
    }

    return DeferredResult(MakeAnimatorEditCommand(context, target.instanceId,
        HistoryLabel(context, "Add Animator Layer"),
        [prototype](scene::AnimatorComponent& a) { a.layers.push_back(prototype); }));
}

OpResult ExecRemoveLayer(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    std::string layerName;
    OpResult error;
    if (!ResolveExistingLayer(context, args, target, layerName, error)) {
        return error;
    }
    return DeferredResult(MakeAnimatorEditCommand(context, target.instanceId,
        HistoryLabel(context, "Remove Animator Layer"),
        [layerName](scene::AnimatorComponent& a) {
            a.layers.erase(
                std::remove_if(a.layers.begin(), a.layers.end(),
                    [&](const scene::AnimationLayer& l) { return l.name == layerName; }),
                a.layers.end());
        }));
}

/// @brief set_layer が書き換える項目。指定されたキーだけを書き換える部分更新。
struct LayerFields {
    std::optional<float>                    weight; ///< レイヤーの重み。未指定なら変更しない。
    std::optional<bool>                     enabled; ///< 有効状態。未指定なら変更しない。
    std::optional<scene::AnimationLayerMode> mode; ///< ブレンド方式。未指定なら変更しない。
    std::optional<std::string>              maskPath; ///< アバターマスクのパス。未指定なら変更しない。
    std::optional<std::string>              defaultStateName; ///< 既定の状態名。未指定なら変更しない。
    std::optional<std::string>              additiveSourcePath; ///< 加算元のアセットのパス。未指定なら変更しない。
    std::optional<std::string>              additiveClipName; ///< 加算元のクリップ名。未指定なら変更しない。
    std::optional<float>                    additiveTime; ///< 加算元の時刻。未指定なら変更しない。
    std::string                             newName; ///< 空なら改名しない。
};

OpResult ExecSetLayer(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    std::string layerName;
    OpResult error;
    if (!ResolveExistingLayer(context, args, target, layerName, error)) {
        return error;
    }

    LayerFields fields;
    // rename 検証: 空不可・他レイヤーと衝突不可。
    if (const auto requested = ArgString(args, "name")) {
        fields.newName = *requested;
        if (fields.newName.empty()) {
            return OpResult::Err("BAD_ARG", "name cannot be empty.");
        }
        if (fields.newName != layerName && target.animator->FindLayer(fields.newName) != nullptr) {
            return OpResult::Err("DUPLICATE_LAYER", "A layer with the same name already exists: " + fields.newName);
        }
    }
    if (const auto requested = ArgString(args, "mode")) {
        scene::AnimationLayerMode mode{};
        if (!ParseLayerMode(*requested, mode)) {
            return OpResult::Err("BAD_ARG", "mode must be one of override/additive.");
        }
        fields.mode = mode;
    }
    if (const auto weight = ArgFloat(args, "weight")) {
        fields.weight = std::clamp(*weight, 0.0f, 1.0f);
    }
    fields.enabled            = ArgBool(args, "enabled");
    fields.maskPath           = ArgString(args, "maskPath");
    fields.defaultStateName   = ArgString(args, "defaultStateName");
    fields.additiveSourcePath = ArgString(args, "additiveSourcePath");
    fields.additiveClipName   = ArgString(args, "additiveClipName");
    fields.additiveTime       = ArgFloat(args, "additiveTime");

    return DeferredResult(MakeAnimatorEditCommand(context, target.instanceId,
        HistoryLabel(context, "Set Animator Layer"),
        [layerName, fields](scene::AnimatorComponent& a) {
            scene::AnimationLayer* layer = a.FindLayer(layerName);
            if (layer == nullptr) {
                return;
            }
            if (fields.weight) {
                layer->weight = *fields.weight;
            }
            if (fields.enabled) {
                layer->enabled = *fields.enabled;
            }
            if (fields.mode) {
                layer->mode = *fields.mode;
            }
            if (fields.maskPath) {
                layer->mask.path = *fields.maskPath;
                // 次フレームの AnimatorSystem に読み直させる。
                layer->mask.Invalidate();
            }
            if (fields.defaultStateName) {
                layer->defaultStateName = *fields.defaultStateName;
            }
            if (fields.additiveSourcePath) {
                layer->additiveReference.sourcePath = *fields.additiveSourcePath;
            }
            if (fields.additiveClipName) {
                layer->additiveReference.clipName = *fields.additiveClipName;
            }
            if (fields.additiveTime) {
                layer->additiveReference.time = *fields.additiveTime;
            }
            if (!fields.newName.empty()) {
                layer->name = fields.newName;
            }
        }));
}

OpResult ExecPlaySlot(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    std::string layerName;
    OpResult error;
    if (!ResolveExistingLayer(context, args, target, layerName, error)) {
        return error;
    }
    const std::string sourcePath = args.GetString("sourcePath");
    const std::string clipName   = args.GetString("clipName");
    if (sourcePath.empty() && clipName.empty()) {
        return OpResult::Err("BAD_ARG", "sourcePath or clipName is required.");
    }
    const float fadeIn    = ArgFloat(args, "fadeIn").value_or(0.15f);
    const float fadeOut   = ArgFloat(args, "fadeOut").value_or(0.15f);
    const float slotSpeed = ArgFloat(args, "speed").value_or(1.0f);
    const bool  slotLoop  = ArgBool(args, "loop").value_or(false);
    return DeferredResult(MakeAnimatorEditCommand(context, target.instanceId,
        HistoryLabel(context, "Play Animator Slot"),
        [layerName, sourcePath, clipName, fadeIn, fadeOut, slotSpeed, slotLoop](scene::AnimatorComponent& a) {
            a.PlaySlot(layerName, sourcePath, clipName, fadeIn, fadeOut, slotSpeed, slotLoop);
        }));
}

OpResult ExecStopSlot(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    std::string layerName;
    OpResult error;
    if (!ResolveExistingLayer(context, args, target, layerName, error)) {
        return error;
    }
    const float fadeOut = ArgFloat(args, "fadeOut").value_or(-1.0f);
    return DeferredResult(MakeAnimatorEditCommand(context, target.instanceId,
        HistoryLabel(context, "Stop Animator Slot"),
        [layerName, fadeOut](scene::AnimatorComponent& a) { a.StopSlot(layerName, fadeOut); }));
}

} // namespace

void RegisterAnimatorLayerOperators(OperatorRegistry& registry)
{
    {
        EditorOperator op = MakeDeferredMutation("animation.add_layer", "Add Animator Layer",
            "Adds a layer to an Animator.", "Add Animator Layer");
        op.params = {
            NodeParam(),
            MakeParam("name", OpParamType::String, "Layer name (required)"),
            MakeParam("weight", OpParamType::Float, "Weight. Clamped to 0 - 1"),
            MakeParam("mode", OpParamType::String, "override / additive"),
            MakeParam("enabled", OpParamType::Bool, "Whether enabled"),
            MakeParam("maskPath", OpParamType::String, "Path of the Avatar Mask (.mask)"),
            MakeParam("additiveSourcePath", OpParamType::String, "Import source of the additive reference clip"),
            MakeParam("additiveClipName", OpParamType::String, "Name of the additive reference clip"),
            MakeParam("additiveTime", OpParamType::Float, "Reference time of the additive"),
        };
        op.exec = ExecAddLayer;
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeDeferredMutation("animation.remove_layer", "Remove Animator Layer",
            "Removes a layer from an Animator.", "Remove Animator Layer");
        op.params = { NodeParam(), LayerParam() };
        op.exec = ExecRemoveLayer;
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeDeferredMutation("animation.set_layer", "Set Animator Layer",
            "Partially updates a layer's settings. It can be renamed with name.", "Set Animator Layer");
        op.params = {
            NodeParam(),
            LayerParam(),
            MakeParam("name", OpParamType::String, "New layer name"),
            MakeParam("weight", OpParamType::Float, "Weight. Clamped to 0 - 1"),
            MakeParam("mode", OpParamType::String, "override / additive"),
            MakeParam("enabled", OpParamType::Bool, "Whether enabled"),
            MakeParam("maskPath", OpParamType::String, "Path of the Avatar Mask (.mask)"),
            MakeParam("defaultStateName", OpParamType::String, "Default state name of the layer"),
            MakeParam("additiveSourcePath", OpParamType::String, "Import source of the additive reference clip"),
            MakeParam("additiveClipName", OpParamType::String, "Name of the additive reference clip"),
            MakeParam("additiveTime", OpParamType::Float, "Reference time of the additive"),
        };
        op.exec = ExecSetLayer;
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeDeferredMutation("animation.play_slot", "Play Animator Slot",
            "Plays a clip once in the layer's Slot. Either sourcePath or clipName is required.", "Play Animator Slot");
        op.params = {
            NodeParam(),
            LayerParam(),
            MakeParam("sourcePath", OpParamType::String, "Path of the source asset the clip is imported from"),
            MakeParam("clipName", OpParamType::String, "Clip name"),
            MakeParam("fadeIn", OpParamType::Float, "Fade-in seconds. Default 0.15"),
            MakeParam("fadeOut", OpParamType::Float, "Fade-out seconds. Default 0.15"),
            MakeParam("speed", OpParamType::Float, "Playback speed. Default 1"),
            MakeParam("loop", OpParamType::Bool, "Whether to loop. Default false"),
        };
        op.exec = ExecPlaySlot;
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeDeferredMutation("animation.stop_slot", "Stop Animator Slot",
            "Stops playback in the layer's Slot.", "Stop Animator Slot");
        op.params = {
            NodeParam(),
            LayerParam(),
            MakeParam("fadeOut", OpParamType::Float, "Fade-out seconds. If omitted, the slot's setting is used"),
        };
        op.exec = ExecStopSlot;
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
