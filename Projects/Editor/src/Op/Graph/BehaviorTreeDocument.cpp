/// @file    BehaviorTreeDocument.cpp
/// @brief   .behaviortree の読み込み・フィールド目録・修復ヒント・テンプレート探索と、Undo 付きの保存 command の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 目録と探索は旧 AI バスのハンドラー (BehaviorTreeHandlers.cpp) の中にあった。Operator と照会が同じ表を読むようここへ移した。
#include <Editor/Op/Graph/BehaviorTreeDocument.hpp>

#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include "Op/Asset/ProjectFileResolve.hpp"

#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>

namespace fbzz::editor::btdoc {

namespace {

const FieldSpec kFieldSpecs[] = {
    { "name", "string", "Display name. If empty, the node type name is used.", "", 0.0f, 0.0f },
    { "editorX", "float", "X coordinate on the editor Canvas (does not affect execution)", "", 0.0f, 0.0f },
    { "editorY", "float", "Y coordinate on the editor Canvas (does not affect execution)", "", 0.0f, 0.0f },
    { "abortMode", "enum",
      "Condition that aborts a Running branch. lowerPriority is the core of the BT abort mechanism.",
      "none|self|lowerPriority|both", 0.0f, 0.0f },
    { "duration", "float", "Wait / cooldown / time limit [s]", "", 0.0f, 600.0f },
    { "durationRandom", "float",
      "Random +/- width added to duration [s]. At 0, the waits of individuals spawned at the same time are perfectly synchronized.",
      "", 0.0f, 60.0f },
    { "repeatCount", "int", "Repeat count. 0 = infinite", "", 0.0f, 0.0f },
    { "repeatUntilFailure", "bool", "Repeat until Failure is returned", "", 0.0f, 0.0f },
    { "successPolicy", "enum", "Success condition of Parallel", "requireOne|requireAll", 0.0f, 0.0f },
    { "keyName", "string", "Name of the Blackboard key to reference (must exist in the blackboard of bt.tree)",
      "", 0.0f, 0.0f },
    { "compareOp", "enum", "Comparison operator", "==|!=|<|<=|>|>=", 0.0f, 0.0f },
    { "withinSeconds", "float", "Also adds the condition 'was the value written within N seconds'. 0 = no time condition",
      "", 0.0f, 60.0f },
    { "valueBool", "bool", "Value to compare / assign (Bool key)", "", 0.0f, 0.0f },
    { "valueInt", "int", "Value to compare / assign (Int key)", "", 0.0f, 0.0f },
    { "valueFloat", "float", "Value to compare / assign (Float key)", "", 0.0f, 0.0f },
    { "valueString", "string", "Value to compare / assign (String key)", "", 0.0f, 0.0f },
    { "moveTargetKey", "string", "Blackboard key holding the move target (Vector3 or Entity)",
      "", 0.0f, 0.0f },
    { "acceptanceRadius", "float", "Distance regarded as arrival [m]", "", 0.0f, 20.0f },
    { "chaseEntity", "bool",
      "If true, keeps chasing the Entity. If false, heads to the destination only once.", "", 0.0f, 0.0f },
    { "repathInterval", "float", "Path recalculation interval [s]", "", 0.0f, 5.0f },
    { "range", "float", "Distance regarded as in range [m]", "", 0.0f, 200.0f },
    { "turnSpeedDeg", "float", "Turn speed [deg/s]", "", 0.0f, 3600.0f },
    { "animatorTrigger", "string", "Trigger name sent to the Animator", "", 0.0f, 0.0f },
    { "waitForAnimation", "bool", "Stays Running until playback finishes (not supported in stage 3)",
      "", 0.0f, 0.0f },
    { "soundPath", "string", "Path of the audio asset to play", "", 0.0f, 0.0f },
    { "volume", "float", "Volume", "", 0.0f, 2.0f },
    { "scriptMethod", "string", "Method name of the script to call", "", 0.0f, 0.0f },
    { "threshold01", "float", "HP threshold [0,1]", "", 0.0f, 1.0f },
};

/// @brief 保存と取り消しの command。履歴へ載せたときに初めて書く。
std::unique_ptr<ICommand> MakeSaveCommand(EditorContext& ctx, std::string label, std::string target,
                                          fbzz::ai::BehaviorTreeAsset before, fbzz::ai::BehaviorTreeAsset after)
{
    EditorContext* context = &ctx;
    return std::make_unique<LambdaCommand>(std::move(label),
        [context, target, after]() {
            if (fbzz::ai::SaveBehaviorTreeAsset(target, after)) {
                context->requests.Post(request::RefreshAssetBrowser{});
            }
        },
        [context, target, before]() {
            if (fbzz::ai::SaveBehaviorTreeAsset(target, before)) {
                context->requests.Post(request::RefreshAssetBrowser{});
            }
        });
}

} // namespace

std::span<const FieldSpec> FieldSpecs()
{
    return kFieldSpecs;
}

const FieldSpec* FindFieldSpec(std::string_view field)
{
    for (const FieldSpec& spec : kFieldSpecs)
        if (field == spec.name) {
            return &spec;
        }
    return nullptr;
}

bool FieldAppliesTo(std::string_view field, fbzz::ai::BTNodeType type)
{
    using T = fbzz::ai::BTNodeType;
    if (field == "name" || field == "editorX" || field == "editorY") {
        return true;
    }
    if (field == "abortMode") {
        return fbzz::ai::BTNodeIsPureCondition(type) || type == T::BlackboardCondition;
    }
    if (field == "duration" || field == "durationRandom") {
        return type == T::Wait || type == T::Cooldown || type == T::TimeLimit;
    }
    if (field == "repeatCount" || field == "repeatUntilFailure") {
        return type == T::Repeat;
    }
    if (field == "successPolicy") {
        return type == T::Parallel;
    }
    if (field == "keyName" || field == "compareOp" || field == "withinSeconds"
        || field == "valueBool" || field == "valueInt" || field == "valueFloat"
        || field == "valueString")
        return type == T::BlackboardCondition || type == T::BlackboardCompare
            || type == T::SetBlackboard;
    if (field == "moveTargetKey" || field == "acceptanceRadius" || field == "chaseEntity"
        || field == "repathInterval") {
        return type == T::MoveTo;
    }
    if (field == "range") {
        return type == T::IsTargetInRange;
    }
    if (field == "turnSpeedDeg") {
        return type == T::LookAt;
    }
    if (field == "animatorTrigger" || field == "waitForAnimation") {
        return type == T::PlayAnimation;
    }
    if (field == "soundPath" || field == "volume") {
        return type == T::PlayAudio;
    }
    if (field == "scriptMethod") {
        return type == T::RunScript;
    }
    if (field == "threshold01") {
        return type == T::IsHealthBelow;
    }
    return false;
}

const FixHint* FindFixHint(std::string_view code)
{
    static constexpr FixHint kHints[] = {
        { "no-lower-priority-abort", "error", true,
          "Run bt_repair(fixAborts=true) to set the abortMode of that condition to lowerPriority. "
          "If you do not want that branch to interrupt on purpose, move the branch to the end of the Selector (bt_node_set_order). ",
          "With lowerPriority, the moment the condition becomes true it aborts lower branches even while they are Running. "
          "Do not give it to a branch containing an indivisible action that must not be interrupted (for example an attack motion in progress)." },
        { "unreachable-sibling", "error", false,
          "To keep the following branches alive, move the blocking child to the end with bt_node_set_order, or "
          "for an infinite Repeat make repeatCount finite / set repeatUntilFailure=true. "
          "If the blocking is intended, delete the following branches with bt_node_remove. ",
          "Which one is intended cannot be decided mechanically. A branch that stays in the tree but never executes "
          "keeps making the reader think that it must be working." },
        { "empty-composite", "error", false,
          "Add a child with bt_node_add(parentId=<this id>), or if you do not build it yet, "
          "plug it with AlwaysSucceed / AlwaysFail.", "" },
        { "empty-decorator", "error", false,
          "Add one child with bt_node_add(parentId=<this id>). A Decorator decorates nothing without a child.", "" },
        { "unresolved-key", "error", true,
          "Run bt_repair(fixKeys=true) to switch to the existing key with the closest spelling. "
          "If a new key is needed, create it first with bt_blackboard_add. ",
          "Automatic replacement chooses by name similarity only, so after replacing, check the key on the relevant node in bt_tree." },
        { "missing-key", "error", false,
          "Set the reference with bt_node_set_field(field=\"keyName\"). "
          "Candidates are only those in the blackboard of bt_tree.", "" },
        { "zero-cooldown", "warning", true,
          "Run bt_repair(fixDurations=true) to set duration to 1.0 s.", "" },
        { "zero-duration-wait", "warning", true,
          "Run bt_repair(fixDurations=true) to set duration to 1.0 s."
          "If you intend to 'yield for just one tick', use AlwaysSucceed instead of Wait.", "" },
        { "zero-weights", "warning", true,
          "Run bt_repair(fixWeights=true) to reset all weights to 1 (equal probability). ",
          "If a bias was intended, that intent cannot be restored." },
        { "empty-script-method", "warning", false,
          "Set the script method name with bt_node_set_field(field=\"scriptMethod\").", "" },
        { "empty-animator-trigger", "warning", false,
          "Set the trigger name with bt_node_set_field(field=\"animatorTrigger\"). "
          "Check existing trigger names in parameters of animation_get_graph.", "" },
        { "empty-sound-path", "warning", false,
          "Set the path of the audio asset with bt_node_set_field(field=\"soundPath\"). "
          "Look up existing paths with asset_list.", "" },
    };
    for (const auto& hint : kHints)
        if (code == hint.code) {
            return &hint;
        }
    return nullptr;
}

std::vector<std::filesystem::path> TemplateRoots(const EditorContext& ctx)
{
    namespace fs = std::filesystem;
    constexpr const char* kRelative = "Assets/AI/Templates";
    std::vector<fs::path> roots;
    if (!ctx.projectRoot.empty()) {
        roots.push_back(fs::path(ctx.projectRoot) / kRelative);
    }
    if (!ctx.engineRoot.empty()) {
        roots.push_back(fs::path(ctx.engineRoot) / kRelative);
    }
    const fs::path executableDirectory = util::dir_util::GetExecutableDirectory();
    roots.push_back(executableDirectory / "assets/AI/Templates");
    roots.push_back(executableDirectory / kRelative);
    return roots;
}

bool ResolveTemplate(const EditorContext& ctx, const std::string& requested,
                                 std::filesystem::path& outPath)
{
    namespace fs = std::filesystem;
    if (requested.empty()) {
        return false;
    }
    std::error_code errorCode;
    // パス指定ならそのまま (projectRoot 配下に限る)。
    if (requested.find('/') != std::string::npos || requested.find('\\') != std::string::npos) {
        std::string relative;
        if (ResolveProjectFile(ctx, requested, outPath, relative)
            && fs::is_regular_file(outPath, errorCode)) {
            return true;
        }
    }
    for (const fs::path& root : TemplateRoots(ctx)) {
        if (!fs::is_directory(root, errorCode)) {
            errorCode.clear();
            continue;
        }
        for (fs::recursive_directory_iterator iterator(root, errorCode), end;
             iterator != end; iterator.increment(errorCode)) {
            if (errorCode) {
                errorCode.clear();
                break;
            }
            const fs::directory_entry& file = *iterator;
            if (!file.is_regular_file(errorCode)) {
                continue;
            }
            if (asset::ClassifyAssetExtension(util::path_util::ToUtf8(file.path().extension())) != asset::AssetKind::BehaviorTree) {
                continue;
            }
            if (file.path().stem().generic_string() != requested) {
                continue;
            }
            outPath = file.path();
            return true;
        }
    }
    return false;
}

OpResult LoadTree(const EditorContext& ctx, const std::string& path, LoadedTree& out)
{
    std::string relative;
    if (!ResolveProjectFile(ctx, path, out.absolute, relative) || !std::filesystem::is_regular_file(out.absolute)) {
        return OpResult::Err("BT_NOT_FOUND", "Specify a .behaviortree under projectRoot.");
    }
    std::string error;
    if (!fbzz::ai::ParseBehaviorTreeAsset(out.absolute.generic_string(), out.tree, &error)) {
        return OpResult::Err("BT_PARSE_FAILED", error);
    }
    fbzz::ai::EnsureReservedBlackboardKeys(out.tree);
    return OpResult::Ok();
}

OpResult BuildTreeEdit(OpContext& context, const std::string& path, const char* label, const TreeEdit& edit)
{
    LoadedTree loaded;
    if (OpResult loadError = LoadTree(context.ctx, path, loaded); !loadError.ok) {
        return loadError;
    }
    fbzz::ai::BehaviorTreeAsset edited = loaded.tree;
    OpData detail = OpData::MakeObject();
    if (OpResult editError = edit(edited, detail); !editError.ok) {
        return editError;
    }

    // 保存前に検証する。壊れた木を書き出すと、次に開いたときに
    // 「AI が壊した」のか「元から壊れていた」のか区別できなくなる。
    std::string validateError;
    if (!fbzz::ai::ValidateBehaviorTreeAsset(edited, &validateError)) {
        return OpResult::Err("BT_INVALID", validateError);
    }

    OpResult result;
    result.command = MakeSaveCommand(context.ctx, HistoryLabel(context, label), loaded.absolute.generic_string(),
                                     std::move(loaded.tree), std::move(edited));
    result.commandApplied = false;
    if (!detail.AsObject().empty()) {
        result.data.Set("detail", std::move(detail));
    }
    return result;
}

} // namespace fbzz::editor::btdoc
