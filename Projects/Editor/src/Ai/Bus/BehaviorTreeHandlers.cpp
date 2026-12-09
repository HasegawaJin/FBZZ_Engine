/// @file    BehaviorTreeHandlers.cpp
/// @brief   .behaviortree の照会 (bt.*) と、Undo 可能な構造編集を Operator へ委ねる対応表。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 構造編集 (bt.node.* / bt.blackboard.* / bt.repair / bt.template.apply / bt.autoLayout) の実体は Op/Graph/BehaviorTreeEditOperators.cpp にある。ここは payload を Operator の引数へ写す表だけを持つ。
#include "BusInternal.hpp"
#include "PayloadArgs.hpp"
#include "Op/Asset/ProjectFileResolve.hpp"
#include "OperatorBacked.hpp"

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Op/Graph/BehaviorTreeDocument.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Engine/AI/BehaviorTreeAsset.hpp>
#include <Engine/AI/BehaviorTreeRuntime.hpp>
#include <Engine/AI/BehaviorTreeTypes.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Scene/Components/AI/BehaviorTreeComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

/// @name Behavior Tree
/// @note bt.* は vfx.* と同じ語彙 (読む→構造を知る→規約を読む→編集→検証) で揃える。

/// @brief ノードの現在値を JSON へ変換する。
/// @note bt.node.setField の value と同じ表現で返すので、読んで一部だけ変えて書き戻せる。
JsonValue BTFieldValueJson(const fbzz::ai::BTNodeDef& node, std::string_view field)
{
    if (field == "name") {
        return JsonValue(node.name);
    }
    if (field == "editorX") {
        return JsonValue(node.editorX);
    }
    if (field == "editorY") {
        return JsonValue(node.editorY);
    }
    if (field == "abortMode") {
        const char* names[] = { "none", "self", "lowerPriority", "both" };
        return JsonValue(std::string(names[static_cast<int>(node.abortMode)]));
    }
    if (field == "duration") {
        return JsonValue(node.duration);
    }
    if (field == "durationRandom") {
        return JsonValue(node.durationRandom);
    }
    if (field == "repeatCount") {
        return JsonValue(node.repeatCount);
    }
    if (field == "repeatUntilFailure") {
        return JsonValue(node.repeatUntilFailure);
    }
    if (field == "successPolicy")
        return JsonValue(std::string(node.successPolicy == fbzz::ai::BTParallelPolicy::RequireOne
                                     ? "requireOne" : "requireAll"));
    if (field == "keyName") {
        return JsonValue(node.keyName);
    }
    if (field == "compareOp") {
        return JsonValue(std::string(fbzz::ai::BTCompareOpName(node.compareOp)));
    }
    if (field == "withinSeconds") {
        return JsonValue(node.withinSeconds);
    }
    if (field == "valueBool") {
        return JsonValue(node.valueBool);
    }
    if (field == "valueInt") {
        return JsonValue(node.valueInt);
    }
    if (field == "valueFloat") {
        return JsonValue(node.valueFloat);
    }
    if (field == "valueString") {
        return JsonValue(node.valueString);
    }
    if (field == "moveTargetKey") {
        return JsonValue(node.moveTargetKey);
    }
    if (field == "acceptanceRadius") {
        return JsonValue(node.acceptanceRadius);
    }
    if (field == "chaseEntity") {
        return JsonValue(node.chaseEntity);
    }
    if (field == "repathInterval") {
        return JsonValue(node.repathInterval);
    }
    if (field == "range") {
        return JsonValue(node.range);
    }
    if (field == "turnSpeedDeg") {
        return JsonValue(node.turnSpeedDeg);
    }
    if (field == "animatorTrigger") {
        return JsonValue(node.animatorTrigger);
    }
    if (field == "waitForAnimation") {
        return JsonValue(node.waitForAnimation);
    }
    if (field == "soundPath") {
        return JsonValue(node.soundPath);
    }
    if (field == "volume") {
        return JsonValue(node.volume);
    }
    if (field == "scriptMethod") {
        return JsonValue(node.scriptMethod);
    }
    if (field == "threshold01") {
        return JsonValue(node.threshold01);
    }
    return JsonValue();
}

/// @brief .behaviortree を読む。
/// @note 壊れていても構造は返す (AI が直せなければ意味が無い)。
bool LoadBehaviorTreeForAi(editor::EditorContext& ctx, const JsonValue& payload,
                           fbzz::ai::BehaviorTreeAsset& outAsset, std::string& outRelative,
                           std::filesystem::path& outPath, OpResult& outError)
{
    if (!ResolveProjectFile(ctx, StringField(payload, "path"), outPath, outRelative)
        || !std::filesystem::is_regular_file(outPath)) {
        outError = OpResult::Err("BT_NOT_FOUND", "Specify a .behaviortree under projectRoot.");
        return false;
    }
    std::string error;
    if (!fbzz::ai::ParseBehaviorTreeAsset(outPath.generic_string(), outAsset, &error)) {
        outError = OpResult::Err("BT_PARSE_FAILED", error);
        return false;
    }
    fbzz::ai::EnsureReservedBlackboardKeys(outAsset);
    return true;
}

JsonValue BehaviorTreeNodeJson(const fbzz::ai::BTNodeDef& node)
{
    JsonValue item = JsonValue::MakeObject();
    item.Set("id", JsonValue(node.id));
    item.Set("parentId", JsonValue(node.parentId));
    // order は優先度そのもの。返さないと AI は木の形だけから優先順位を
    // 推測し、必ず取り違える。
    item.Set("order", JsonValue(node.order));
    item.Set("type", JsonValue(std::string(fbzz::ai::BTNodeTypeName(node.type))));
    item.Set("name", JsonValue(node.name));
    item.Set("category", JsonValue(std::string(
        fbzz::ai::BTNodeIsComposite(node.type) ? "composite"
        : fbzz::ai::BTNodeIsDecorator(node.type) ? "decorator"
        : fbzz::ai::BTNodeIsPureCondition(node.type) ? "condition" : "action")));
    item.Set("maxChildren", JsonValue(fbzz::ai::BTNodeMaxChildren(node.type)));
    if (node.abortMode != fbzz::ai::AbortMode::None) {
        const char* names[] = { "none", "self", "lowerPriority", "both" };
        item.Set("abortMode", JsonValue(std::string(names[static_cast<int>(node.abortMode)])));
    }
    if (!node.keyName.empty()) {
        item.Set("keyName", JsonValue(node.keyName));
    }
    if (!node.moveTargetKey.empty()) {
        item.Set("moveTargetKey", JsonValue(node.moveTargetKey));
    }
    if (!node.animatorTrigger.empty()) {
        item.Set("animatorTrigger", JsonValue(node.animatorTrigger));
    }
    if (!node.scriptMethod.empty()) {
        item.Set("scriptMethod", JsonValue(node.scriptMethod));
    }
    if (!node.soundPath.empty()) {
        item.Set("soundPath", JsonValue(node.soundPath));
    }
    item.Set("duration", JsonValue(node.duration));
    item.Set("editorX", JsonValue(node.editorX));
    item.Set("editorY", JsonValue(node.editorY));
    return item;
}

/// @brief bt.tree — 木の構造・Blackboard・検証結果をまとめて返す。
OpResult DoBehaviorTree(editor::EditorContext& ctx, const JsonValue& payload)
{
    fbzz::ai::BehaviorTreeAsset asset;
    std::string relative;
    std::filesystem::path absolute;
    OpResult error;
    if (!LoadBehaviorTreeForAi(ctx, payload, asset, relative, absolute, error)) {
        return error;
    }

    JsonValue nodes = JsonValue::MakeArray();
    // order 順に並べて返す。配列順序と優先度が一致しないと、
    // AI が「上から順=優先順位」と誤読する。
    std::vector<const fbzz::ai::BTNodeDef*> sorted;
    for (const auto& node : asset.nodes) {
        sorted.push_back(&node);
    }
    std::sort(sorted.begin(), sorted.end(),
        [](const fbzz::ai::BTNodeDef* a, const fbzz::ai::BTNodeDef* b) {
            if (a->parentId != b->parentId) {
                return a->parentId < b->parentId;
            }
            return a->order < b->order;
        });
    for (const fbzz::ai::BTNodeDef* node : sorted) {
        nodes.Push(BehaviorTreeNodeJson(*node));
    }

    JsonValue blackboard = JsonValue::MakeArray();
    for (const auto& def : asset.blackboard) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("name", JsonValue(def.name));
        item.Set("type", JsonValue(std::string(fbzz::ai::BlackboardTypeName(def.type))));
        // 予約キーは PerceptionSystem 等が固定添字で書く。改名も削除もできない。
        item.Set("reserved", JsonValue(def.reserved));
        blackboard.Push(std::move(item));
    }

    JsonValue roots = JsonValue::MakeArray();
    for (const int rootId : asset.FindRootIds()) {
        roots.Push(JsonValue(rootId));
    }

    std::string validateError;
    const bool valid = fbzz::ai::ValidateBehaviorTreeAsset(asset, &validateError);

    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    result.Set("name", JsonValue(asset.name));
    result.Set("description", JsonValue(asset.description));
    result.Set("nodes", std::move(nodes));
    result.Set("blackboard", std::move(blackboard));
    result.Set("roots", std::move(roots));
    result.Set("valid", JsonValue(valid));
    if (!valid) {
        result.Set("error", JsonValue(validateError));
    }
    result.Set("nextNodeId", JsonValue(asset.nextNodeId));
    result.Set("hint", JsonValue(std::string(
        "order is the priority itself. In a Selector, smaller values are tried first. "
        "abortMode=lowerPriority can be set only on pure condition nodes, "
        "and without it the AI does not react to an enemy spotted during a patrol until it arrives.")));
    return OkJson(std::move(result));
}

/// @brief bt.lint — 保存は通るが意図どおりに動かない構成を返す。
OpResult DoBehaviorTreeLint(editor::EditorContext& ctx, const JsonValue& payload)
{
    fbzz::ai::BehaviorTreeAsset asset;
    std::string relative;
    std::filesystem::path absolute;
    OpResult error;
    if (!LoadBehaviorTreeForAi(ctx, payload, asset, relative, absolute, error)) {
        return error;
    }

    JsonValue issues = JsonValue::MakeArray();
    int autoFixableCount = 0;
    for (const auto& warning : fbzz::ai::CollectBehaviorTreeWarnings(asset)) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("nodeId", JsonValue(warning.nodeId));
        item.Set("code", JsonValue(warning.code));
        item.Set("message", JsonValue(warning.message));
        if (const btdoc::FixHint* hint = btdoc::FindFixHint(warning.code); hint != nullptr) {
            item.Set("severity", JsonValue(std::string(hint->severity)));
            item.Set("autoFixable", JsonValue(hint->autoFixable));
            item.Set("fix", JsonValue(std::string(hint->action)));
            if (hint->caution[0] != '\0') {
                item.Set("caution", JsonValue(std::string(hint->caution)));
            }
            if (hint->autoFixable) {
                ++autoFixableCount;
            }
        } else {
            // 手順を用意していない code は「自動修復できない」と明示する
            // (fix 欠落を「直さなくてよい」と誤読させない)。
            item.Set("severity", JsonValue(std::string("warning")));
            item.Set("autoFixable", JsonValue(false));
        }
        issues.Push(std::move(item));
    }

    // コンパイル時にしか判らない不整合も併せて返す。Validate は構造しか見ないため、
    // 「保存も Validate も通るが実行時に効かない」層はここにしか現れない。
    JsonValue compileWarnings = JsonValue::MakeArray();
    fbzz::ai::BehaviorTreeRuntime compiled;
    std::string compileError;
    const bool compiles = fbzz::ai::CompileBehaviorTree(asset, compiled, &compileError);
    if (compiles)
        for (const std::string& warning : compiled.compileWarnings) {
            compileWarnings.Push(JsonValue(warning));
        }

    std::string validateError;
    const bool valid = fbzz::ai::ValidateBehaviorTreeAsset(asset, &validateError);

    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    result.Set("issues", std::move(issues));
    result.Set("autoFixableCount", JsonValue(autoFixableCount));
    result.Set("compileWarnings", std::move(compileWarnings));
    result.Set("compiles", JsonValue(compiles));
    if (!compiles) {
        result.Set("compileError", JsonValue(compileError));
    }
    result.Set("valid", JsonValue(valid));
    if (!valid) {
        result.Set("error", JsonValue(validateError));
    }
    result.Set("note", JsonValue(std::string(
        "valid=false is a fatal inconsistency that makes saving fail (0 or 2 roots, a cycle, too many children). "
        "issues are configurations that can be saved but do not work as intended; those with autoFixable=true can be fixed together by "
        "bt.repair. compileWarnings pass both saving and Validate, but "
        "have no effect at runtime (for example Blackboard keys that could not be resolved).")));
    return OkJson(std::move(result));
}

/// @brief bt.guide — 木を組む前に読む規約 (VFX の vfx.guide と同じ位置づけ)。
OpResult DoBehaviorTreeGuide()
{
    // lintCode は bt.lint の issue code。空文字は「検査できないが守るべき
    // 設計原則」で、AI 側の判断に委ねる部分を明示する。
    struct Rule {
        const char* topic; ///< 規約の話題。
        const char* rule; ///< 規約の本文。
        const char* why; ///< 規約が必要な理由。
        const char* lintCode; ///< 対応する bt.lint の issue code。空なら検査できない設計原則。
    };
    static constexpr Rule kRules[] = {
        { "structure",
          "Order the children of a Selector by priority of intent. Smaller order values are tried first. "
          "Always put the most urgent branch on the left (smallest order), as in combat > chase > patrol > idle. ",
          "BT behavior is determined by order, not by the shape of the tree. If you neglect to reorder, "
          "it breaks silently as 'patrol succeeds first and combat never starts'.", "" },
        { "structure",
          "Sequence is AND and Selector is OR. 'Check a condition, then act' is written as "
          "Sequence(condition, action). ",
          "Written as a Selector, the action runs even when the condition fails, and the condition loses its meaning.", "" },
        { "abort",
          "Give abortMode=lowerPriority to conditions that should interrupt. "
          "It can be given only to pure condition nodes (HasTarget / IsTargetInRange / BlackboardCondition, etc.). ",
          "This is the main reason BT has an edge over FSM. Without it you get a dull AI that does not react even after 'spotting the player "
          "during a patrol until it reaches the current waypoint'. "
          "On a node with side effects it makes the world change on every abort check and the tree non-deterministic, so "
          "Validate rejects it.", "no-lower-priority-abort" },
        { "structure",
          "Do not place a child in the middle that never passes control to the following siblings. An infinite Repeat and AlwaysRunning end a "
          "Sequence, and AlwaysSucceed and Succeeder end a Selector, at that point. ",
          "This leaves a branch that is visible in the tree but never executes. To a reader "
          "it keeps looking as if it works, so reading the tree does not reveal it.", "unreachable-sibling" },
        { "blackboard",
          "Use only keys listed in the blackboard of bt.tree. Even a nonexistent name "
          "passes saving, cannot be resolved at Compile time, and is silently ignored at runtime. ",
          "It only looks like 'changing the value does not change the behavior', and the typo goes unnoticed to the end.",
          "unresolved-key" },
        { "blackboard",
          "Keys with reserved=true are written by PerceptionSystem etc. at fixed indices. "
          "Never rename or delete them. ",
          "They depend on fixed indices, so a changed order makes writes land on a different key.", "" },
        { "timing",
          "Give Wait / Cooldown a durationRandom. ",
          "If enemies spawned at the same time wait in perfect sync, the group looks mechanical.", "" },
        { "structure",
          "Plug unimplemented branches with AlwaysSucceed / AlwaysFail before assembling the tree. ",
          "An empty Composite has zero children, so its result is decided immediately, "
          "and a tree under construction returns an unintended result.", "empty-composite" },
        { "fields",
          "Before writing a field, check with bt.schema what that node type reads. "
          "Even if the name exists, it has no effect when the type does not read it (the range of Wait, the duration of HasTarget). ",
          "It passes both saving and Validate, so it only looks like 'I set it but the behavior does not change'.", "" },
        { "debug",
          "When it does not work, look at bt.runtime rather than the tree. status=notEvaluated means it was not reached, "
          "and written=false on a Blackboard key means the perception side has not written it. ",
          "'The condition is false', 'it cannot interrupt' and 'it is not reached' cannot be told apart from the tree or the screen, "
          "and fixing by guesswork breaks another place.", "" },
    };

    // 代表的な骨格。ゼロから積むより、この形に沿わせたほうが確実に動く。
    struct Recipe {
        const char* name; ///< 骨格の名前。
        const char* layers; ///< 骨格のレイヤー構成。
    };
    static constexpr Recipe kRecipes[] = {
        { "Guard",
          "Selector[ Sequence(HasTarget[abort=lowerPriority], Selector(Sequence(IsTargetInRange, LookAt, PlayAnimation), MoveTo)), "
          "Sequence(Patrol, Wait) ]" },
        { "Chaser",
          "Selector[ Sequence(IsHealthBelow[abort=lowerPriority], MoveTo(escape point)), "
          "Sequence(HasLineOfSight[abort=lowerPriority], MoveTo(chase=true)), Wait ]" },
        { "Turret",
          "Selector[ Sequence(IsTargetInRange[abort=lowerPriority], LookAt, Cooldown(PlayAnimation)), LookAt(initial direction) ]" },
    };

    JsonValue rules = JsonValue::MakeArray();
    for (const Rule& item : kRules) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("topic", JsonValue(std::string(item.topic)));
        entry.Set("rule", JsonValue(std::string(item.rule)));
        entry.Set("why", JsonValue(std::string(item.why)));
        // 検査できる規約は code を添える。bt.lint の同じ code がその規約の実装。
        if (item.lintCode[0] != '\0') {
            entry.Set("lintCode", JsonValue(std::string(item.lintCode)));
        }
        rules.Push(std::move(entry));
    }
    JsonValue recipes = JsonValue::MakeArray();
    for (const Recipe& item : kRecipes) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("name", JsonValue(std::string(item.name)));
        entry.Set("layers", JsonValue(std::string(item.layers)));
        recipes.Push(std::move(entry));
    }
    JsonValue nodeTypes = JsonValue::MakeArray();
    for (int index = 0; index < static_cast<int>(fbzz::ai::BTNodeType::Count); ++index) {
        const auto type = static_cast<fbzz::ai::BTNodeType>(index);
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("type", JsonValue(std::string(fbzz::ai::BTNodeTypeName(type))));
        entry.Set("maxChildren", JsonValue(fbzz::ai::BTNodeMaxChildren(type)));
        // abortMode を付けられるかを型ごとに返す。付けられない型へ付けると
        // Validate が保存を拒否するため、試行錯誤ではなく参照で決められるようにする。
        entry.Set("canAbort", JsonValue(fbzz::ai::BTNodeIsPureCondition(type)
                                        || type == fbzz::ai::BTNodeType::BlackboardCondition));
        nodeTypes.Push(std::move(entry));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("rules", std::move(rules));
    result.Set("recipes", std::move(recipes));
    result.Set("nodeTypes", std::move(nodeTypes));
    // どの順で呼ぶかを規約と一緒に返す。BT は「木としては正しいが意図どおり
    // 動かない」壊れ方をするため、静的検査と実行状態の両方で挟む必要がある。
    result.Set("workflow", JsonValue(std::string(
        "1. Import a working skeleton with bt.templateCatalog / bt.template.apply "
        "(more reliable than stacking from scratch, and it brings abortMode and keys along). "
        "2. Check with bt.schema which fields the type reads, then use bt.node.setField. "
        "3. bt.lint; fix autoFixable=true items together with bt.repair. "
        "4. play_control(start), then check with bt.runtime whether each node is reached and whether each condition is true. "
        "5. Use bt.diff to confirm how the meaning of the tree changed before and after the edit.")));
    return OkJson(std::move(result));
}

/// @brief bt.schema — ノード種別ごとに「何を書けるか」を返す (bt.node.setField の対)。
/// @note 実在するが種別が読まないフィールド (Wait への range 等) は保存まで通ってしまうため、
///       受理集合そのものを公開する。
OpResult DoBehaviorTreeSchema(const JsonValue& payload)
{
    // nodeType 指定があればその種別だけに絞る。全種別ぶんの目録を毎回返すと、
    // 応答の大半が読まれないまま context を食う。
    const std::string filter = StringField(payload, "nodeType");

    JsonValue fields = JsonValue::MakeArray();
    for (const btdoc::FieldSpec& spec : btdoc::FieldSpecs()) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("field", JsonValue(std::string(spec.name)));
        entry.Set("type", JsonValue(std::string(spec.type)));
        entry.Set("description", JsonValue(std::string(spec.description)));
        if (spec.enumValues[0] != '\0') {
            JsonValue values = JsonValue::MakeArray();
            std::string current;
            for (const char* cursor = spec.enumValues; ; ++cursor) {
                if (*cursor == '|' || *cursor == '\0') {
                    values.Push(JsonValue(current));
                    current.clear();
                    if (*cursor == '\0') {
                        break;
                    }
                } else {
                    current.push_back(*cursor);
                }
            }
            entry.Set("enumValues", std::move(values));
        }
        if (spec.minValue != spec.maxValue) {
            entry.Set("min", JsonValue(spec.minValue));
            entry.Set("max", JsonValue(spec.maxValue));
        }
        // そのフィールドを読む種別。ここに無い種別へ書くと BT_FIELD_NOT_APPLICABLE。
        JsonValue appliesTo = JsonValue::MakeArray();
        for (int index = 0; index < static_cast<int>(fbzz::ai::BTNodeType::Count); ++index) {
            const auto type = static_cast<fbzz::ai::BTNodeType>(index);
            if (btdoc::FieldAppliesTo(spec.name, type)) {
                appliesTo.Push(JsonValue(std::string(fbzz::ai::BTNodeTypeName(type))));
            }
        }
        entry.Set("appliesTo", std::move(appliesTo));
        fields.Push(std::move(entry));
    }

    JsonValue nodeTypes = JsonValue::MakeArray();
    for (int index = 0; index < static_cast<int>(fbzz::ai::BTNodeType::Count); ++index) {
        const auto type = static_cast<fbzz::ai::BTNodeType>(index);
        const std::string typeName = fbzz::ai::BTNodeTypeName(type);
        if (!filter.empty() && filter != typeName) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("nodeType", JsonValue(typeName));
        entry.Set("category", JsonValue(std::string(
            fbzz::ai::BTNodeIsComposite(type) ? "composite"
            : fbzz::ai::BTNodeIsDecorator(type) ? "decorator"
            : fbzz::ai::BTNodeIsPureCondition(type) ? "condition" : "action")));
        entry.Set("maxChildren", JsonValue(fbzz::ai::BTNodeMaxChildren(type)));
        entry.Set("canAbort", JsonValue(fbzz::ai::BTNodeIsPureCondition(type)
                                        || type == fbzz::ai::BTNodeType::BlackboardCondition));
        JsonValue own = JsonValue::MakeArray();
        for (const btdoc::FieldSpec& spec : btdoc::FieldSpecs())
            if (btdoc::FieldAppliesTo(spec.name, type)) {
                own.Push(JsonValue(std::string(spec.name)));
            }
        entry.Set("fields", std::move(own));
        nodeTypes.Push(std::move(entry));
    }
    if (!filter.empty() && nodeTypes.AsArray().empty()) {
        return OpResult::Err("BAD_ARG", "Unknown BT nodeType: " + filter);
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("fields", std::move(fields));
    result.Set("nodeTypes", std::move(nodeTypes));
    result.Set("note", JsonValue(std::string(
        "appliesTo is decided by whether the runtime actually reads the field (not by how the Inspector looks). "
        "Passing a combination that is not listed here to bt.node.setField is "
        "rejected with BT_FIELD_NOT_APPLICABLE.")));
    return OkJson(std::move(result));
}

/// @brief bt.nodeField — ノードの現在値を読む (bt.node.setField の対になる読み出し)。
/// @note bt.tree は要約で全フィールドを返さないため、現在値を知らずに書くと
///       変更が効いたか判断できない。
OpResult DoBehaviorTreeNodeField(editor::EditorContext& ctx, const JsonValue& payload)
{
    fbzz::ai::BehaviorTreeAsset asset;
    std::string relative;
    std::filesystem::path absolute;
    OpResult error;
    if (!LoadBehaviorTreeForAi(ctx, payload, asset, relative, absolute, error)) {
        return error;
    }

    const int nodeId = payload.Find("nodeId") != nullptr ? payload.Find("nodeId")->AsInt() : 0;
    const fbzz::ai::BTNodeDef* node = asset.FindNode(nodeId);
    if (node == nullptr) {
        return OpResult::Err("BT_NODE_NOT_FOUND", "Node not found.");
    }

    const std::string field = StringField(payload, "field");
    JsonValue values = JsonValue::MakeArray();
    if (!field.empty()) {
        if (btdoc::FindFieldSpec(field) == nullptr)
            return OpResult::Err("BT_UNKNOWN_FIELD", "Unknown field: " + field
                                + " (see fields in bt.schema)");
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("field", JsonValue(field));
        entry.Set("value", BTFieldValueJson(*node, field));
        entry.Set("appliesToType", JsonValue(btdoc::FieldAppliesTo(field, node->type)));
        values.Push(std::move(entry));
    } else {
        // field 省略時は「その種別が実際に読むフィールド」だけを返す。
        // 全フィールドを返すと、大半が既定値のまま意味を持たない行になる。
        for (const btdoc::FieldSpec& spec : btdoc::FieldSpecs()) {
            if (!btdoc::FieldAppliesTo(spec.name, node->type)) {
                continue;
            }
            JsonValue entry = JsonValue::MakeObject();
            entry.Set("field", JsonValue(std::string(spec.name)));
            entry.Set("value", BTFieldValueJson(*node, spec.name));
            entry.Set("appliesToType", JsonValue(true));
            values.Push(std::move(entry));
        }
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    result.Set("nodeId", JsonValue(nodeId));
    result.Set("nodeType", JsonValue(std::string(fbzz::ai::BTNodeTypeName(node->type))));
    result.Set("values", std::move(values));
    result.Set("note", JsonValue(std::string(
        "value has the same representation as the value of bt.node.setField, so you can read it, change only part of it, and write it back. "
        "appliesToType=false marks a field the runtime of that type does not read (it is saved but has no effect).")));
    return OkJson(std::move(result));
}

/// @brief bt.runtime — Play 中に「今どの枝が走っているか」と Blackboard の実値を返す。
/// @note BT が動かない原因は「条件が偽/割り込めていない/到達していない」の 3 通りで、
///       木や lint だけでは区別できず、実値と最終 status の突き合わせで決まる。
OpResult DoBehaviorTreeRuntime(editor::EditorContext& ctx, const JsonValue& payload)
{
    if (ctx.activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }

    // path 省略時は「今走っている BT を 1 体」。指定時はその木を使う
    // エージェントに絞る。
    const std::string requested = NormalizeAssetPath(StringField(payload, "path"));
    const std::string requestedGuid = StringField(payload, "id");

    const scene::GameObject* owner = nullptr;
    const scene::BehaviorTreeComponent* component = nullptr;
    JsonValue agents = JsonValue::MakeArray();
    for (scene::GameObject* gameObject :
         ctx.activeScene->FindObjectsOfType<scene::BehaviorTreeComponent>()) {
        if (gameObject == nullptr) {
            continue;
        }
        const auto* candidate = gameObject->GetComponent<scene::BehaviorTreeComponent>();
        if (candidate == nullptr) {
            continue;
        }
        // 候補の一覧は常に返す。1 体しか返さないと「他にも居るのか」が判らず、
        // 別のエージェントを見るときに Hierarchy を手で探す羽目になる。
        JsonValue item = JsonValue::MakeObject();
        item.Set("id", JsonValue(gameObject->instanceId));
        item.Set("name", JsonValue(gameObject->name));
        item.Set("treePath", JsonValue(candidate->treePath));
        item.Set("running", JsonValue(candidate->runtime != nullptr));
        agents.Push(std::move(item));

        if (component != nullptr) {
            continue;
        }
        if (!requestedGuid.empty() && gameObject->instanceId != requestedGuid) {
            continue;
        }
        if (!requested.empty() && NormalizeAssetPath(candidate->treePath) != requested) {
            continue;
        }
        if (candidate->runtime == nullptr) {
            continue;
        }
        owner = gameObject;
        component = candidate;
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("agents", std::move(agents));
    if (component == nullptr) {
        // 「木が悪い」のか「そもそも走っていない」のかを取り違えさせない。
        result.Set("active", JsonValue(false));
        result.Set("reason", JsonValue(std::string(
            "No running BehaviorTreeComponent matches the condition. "
            "Enter Play with play_control(start), or choose an id again from agents.")));
        return OkJson(std::move(result));
    }

    const fbzz::ai::BehaviorTreeRuntime& runtime = *component->runtime;
    JsonValue nodes = JsonValue::MakeArray();
    // runtime は DFS pre-order の配列 (index が小さいほど高優先度)。
    // この順のまま返すと「上から順=優先順位」の読み方がそのまま通る。
    for (std::size_t index = 0; index < runtime.nodes.size(); ++index) {
        const std::uint8_t status = index < component->lastNodeStatus.size()
            ? component->lastNodeStatus[index] : 0;
        JsonValue item = JsonValue::MakeObject();
        item.Set("nodeId", JsonValue(index < runtime.authoringIdOf.size()
                                     ? runtime.authoringIdOf[index] : 0));
        item.Set("nodeType", JsonValue(std::string(
            fbzz::ai::BTNodeTypeName(runtime.nodes[index].type))));
        static const char* kStatusNames[] = { "notEvaluated", "success", "failure", "running" };
        item.Set("status", JsonValue(std::string(kStatusNames[status < 4 ? status : 0])));
        nodes.Push(std::move(item));
    }

    // Blackboard の実値。「条件が偽のまま」なのかを判断する唯一の材料。
    JsonValue blackboard = JsonValue::MakeArray();
    for (std::size_t index = 0; index < runtime.blackboard.size(); ++index) {
        const auto key = static_cast<fbzz::ai::BlackboardKey>(index);
        const fbzz::ai::BlackboardDef& def = runtime.blackboard[index];
        JsonValue item = JsonValue::MakeObject();
        item.Set("name", JsonValue(def.name));
        item.Set("type", JsonValue(std::string(fbzz::ai::BlackboardTypeName(def.type))));
        item.Set("reserved", JsonValue(def.reserved));
        // 一度も書かれていないキーは既定値のまま。既定値と「書かれた結果
        // たまたま既定値と同じ」を区別しないと、知覚システムの稼働が判らない。
        item.Set("written", JsonValue(component->blackboard.IsSet(key)));
        item.Set("lastWriteTime", JsonValue(component->blackboard.GetLastWriteTime(key)));
        switch (def.type) {
        case fbzz::ai::BlackboardType::Bool: {
            bool value = false;
            if (component->blackboard.GetBool(key, value)) {
                item.Set("value", JsonValue(value));
            }
            break;
        }
        case fbzz::ai::BlackboardType::Int: {
            int value = 0;
            if (component->blackboard.GetInt(key, value)) {
                item.Set("value", JsonValue(value));
            }
            break;
        }
        case fbzz::ai::BlackboardType::Float: {
            float value = 0.0f;
            if (component->blackboard.GetFloat(key, value)) {
                item.Set("value", JsonValue(value));
            }
            break;
        }
        case fbzz::ai::BlackboardType::Vector3: {
            math::Vector3 value = math::Vector3::ZERO;
            if (component->blackboard.GetVector3(key, value)) {
                JsonValue vector = JsonValue::MakeArray();
                vector.Push(JsonValue(value.x));
                vector.Push(JsonValue(value.y));
                vector.Push(JsonValue(value.z));
                item.Set("value", std::move(vector));
            }
            break;
        }
        case fbzz::ai::BlackboardType::Entity: {
            scene::EntityID value = scene::EntityID::INVALID;
            if (component->blackboard.GetEntity(key, value)) {
                item.Set("value", JsonValue(static_cast<int>(value.index)));
            }
            break;
        }
        default: {
            std::string value;
            if (component->blackboard.GetString(key, value)) {
                item.Set("value", JsonValue(value));
            }
            break;
        }
        }
        blackboard.Push(std::move(item));
    }

    JsonValue compileWarnings = JsonValue::MakeArray();
    for (const std::string& warning : runtime.compileWarnings) {
        compileWarnings.Push(JsonValue(warning));
    }

    result.Set("active", JsonValue(true));
    result.Set("id", JsonValue(owner->instanceId));
    result.Set("name", JsonValue(owner->name));
    result.Set("treePath", JsonValue(component->loadedTreePath.empty()
                                     ? component->treePath : component->loadedTreePath));
    result.Set("rootStatus", JsonValue(std::string(
        fbzz::ai::BTStatusName(component->lastRootStatus))));
    result.Set("tickCount", JsonValue(static_cast<int>(component->tickCount)));
    result.Set("elapsedTime", JsonValue(component->elapsedTime));
    result.Set("nodes", std::move(nodes));
    result.Set("blackboard", std::move(blackboard));
    result.Set("compileWarnings", std::move(compileWarnings));
    result.Set("note", JsonValue(std::string(
        "nodes are in DFS pre-order (smaller index means higher priority). status=notEvaluated means "
        "'not reached on this tick', that is, it was settled by a higher branch. "
        "A key with written=false has never been written, so a false condition "
        "is a problem on the perception side (PerceptionSystem / script), not in the tree.")));
    return OkJson(std::move(result));
}

/// @brief bt.diff — 2 つの .behaviortree の構造差分を返す。
/// @note bt.tree の目視比較はノードが 20 を超えると追えず、別案を作って比べる用途に必要。
OpResult DoBehaviorTreeDiff(editor::EditorContext& ctx, const JsonValue& payload)
{
    const auto load = [&ctx](const std::string& key, const JsonValue& source,
                             fbzz::ai::BehaviorTreeAsset& out, OpResult& error) {
        JsonValue wrapper = JsonValue::MakeObject();
        wrapper.Set("path", JsonValue(StringField(source, key.c_str())));
        std::string relative;
        std::filesystem::path absolute;
        return LoadBehaviorTreeForAi(ctx, wrapper, out, relative, absolute, error);
    };
    fbzz::ai::BehaviorTreeAsset base;
    fbzz::ai::BehaviorTreeAsset target;
    OpResult error;
    if (StringField(payload, "base").empty() || StringField(payload, "target").empty()) {
        return OpResult::Err("BAD_ARG", "base and target are required.");
    }
    if (!load("base", payload, base, error)) {
        return error;
    }
    if (!load("target", payload, target, error)) {
        return error;
    }

    JsonValue added = JsonValue::MakeArray();
    JsonValue removed = JsonValue::MakeArray();
    JsonValue changed = JsonValue::MakeArray();

    for (const auto& node : target.nodes) {
        const fbzz::ai::BTNodeDef* previous = base.FindNode(node.id);
        if (previous == nullptr) {
            JsonValue item = JsonValue::MakeObject();
            item.Set("nodeId", JsonValue(node.id));
            item.Set("nodeType", JsonValue(std::string(fbzz::ai::BTNodeTypeName(node.type))));
            item.Set("name", JsonValue(node.name));
            item.Set("parentId", JsonValue(node.parentId));
            added.Push(std::move(item));
            continue;
        }
        JsonValue fields = JsonValue::MakeArray();
        const auto pushChange = [&fields](const std::string& name, JsonValue before, JsonValue after) {
            JsonValue field = JsonValue::MakeObject();
            field.Set("field", JsonValue(name));
            field.Set("before", std::move(before));
            field.Set("after", std::move(after));
            fields.Push(std::move(field));
        };
        // 種別変更は「別のノードになった」に等しいので、フィールド差分より先に出す。
        if (previous->type != node.type)
            pushChange("nodeType",
                       JsonValue(std::string(fbzz::ai::BTNodeTypeName(previous->type))),
                       JsonValue(std::string(fbzz::ai::BTNodeTypeName(node.type))));
        // 木の形 (親・優先度) は BT の挙動そのものなので必ず差分に出す。
        if (previous->parentId != node.parentId) {
            pushChange("parentId", JsonValue(previous->parentId), JsonValue(node.parentId));
        }
        if (previous->order != node.order) {
            pushChange("order", JsonValue(previous->order), JsonValue(node.order));
        }
        // 値の差分は「変更後の種別が読むフィールド」だけ見る。読まれない
        // フィールドの差分を並べても挙動は変わらず、差分の意味が薄まる。
        for (const btdoc::FieldSpec& spec : btdoc::FieldSpecs()) {
            // 座標 (editorX/editorY) は挙動に無関係。
            if (spec.name == std::string_view("editorX")
                || spec.name == std::string_view("editorY")) {
                continue;
            }
            if (!btdoc::FieldAppliesTo(spec.name, node.type)) {
                continue;
            }
            const JsonValue before = BTFieldValueJson(*previous, spec.name);
            const JsonValue after = BTFieldValueJson(node, spec.name);
            if (SerializeJson(before) == SerializeJson(after)) {
                continue;
            }
            pushChange(spec.name, before, after);
        }
        if (fields.AsArray().empty()) {
            continue;
        }
        JsonValue item = JsonValue::MakeObject();
        item.Set("nodeId", JsonValue(node.id));
        item.Set("nodeType", JsonValue(std::string(fbzz::ai::BTNodeTypeName(node.type))));
        item.Set("name", JsonValue(node.name));
        item.Set("fields", std::move(fields));
        changed.Push(std::move(item));
    }
    for (const auto& node : base.nodes) {
        if (target.FindNode(node.id) != nullptr) {
            continue;
        }
        JsonValue item = JsonValue::MakeObject();
        item.Set("nodeId", JsonValue(node.id));
        item.Set("nodeType", JsonValue(std::string(fbzz::ai::BTNodeTypeName(node.type))));
        item.Set("name", JsonValue(node.name));
        removed.Push(std::move(item));
    }

    // Blackboard の増減も出す。キーが消えると、参照するノードが実行時に無言で死ぬ。
    JsonValue keysAdded = JsonValue::MakeArray();
    JsonValue keysRemoved = JsonValue::MakeArray();
    const auto hasKey = [](const fbzz::ai::BehaviorTreeAsset& asset, const std::string& name) {
        return std::any_of(asset.blackboard.begin(), asset.blackboard.end(),
                           [&name](const fbzz::ai::BlackboardDef& def) { return def.name == name; });
    };
    for (const auto& def : target.blackboard)
        if (!hasKey(base, def.name)) {
            keysAdded.Push(JsonValue(def.name));
        }
    for (const auto& def : base.blackboard)
        if (!hasKey(target, def.name)) {
            keysRemoved.Push(JsonValue(def.name));
        }

    JsonValue result = JsonValue::MakeObject();
    result.Set("base", JsonValue(StringField(payload, "base")));
    result.Set("target", JsonValue(StringField(payload, "target")));
    result.Set("addedNodes", std::move(added));
    result.Set("removedNodes", std::move(removed));
    result.Set("changedNodes", std::move(changed));
    result.Set("addedKeys", std::move(keysAdded));
    result.Set("removedKeys", std::move(keysRemoved));
    result.Set("note", JsonValue(std::string(
        "editorX / editorY are unrelated to behavior, so they are not included in the diff. "
        "A change in parentId or order indicates that the meaning of the tree itself has changed.")));
    return OkJson(std::move(result));
}

/// @brief bt.templateCatalog — 取り込める骨格の目録。
/// @note bt.guide の recipes は文章で実体を持たないため、動く木があれば
///       取り込んで直すほうがゼロから積むより確実に速い。
OpResult DoBehaviorTreeTemplateCatalog(editor::EditorContext& ctx)
{
    namespace fs = std::filesystem;
    JsonValue templates = JsonValue::MakeArray();
    std::vector<std::string> seen;
    std::error_code errorCode;
    for (const fs::path& root : btdoc::TemplateRoots(ctx)) {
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
            const std::string name = file.path().stem().generic_string();
            // 先に見つかった root (優先度が高い) の同名を勝たせる。
            if (std::find(seen.begin(), seen.end(), name) != seen.end()) {
                continue;
            }
            seen.push_back(name);

            fbzz::ai::BehaviorTreeAsset asset;
            if (!fbzz::ai::ParseBehaviorTreeAsset(file.path().generic_string(), asset)) {
                continue;
            }
            JsonValue item = JsonValue::MakeObject();
            item.Set("name", JsonValue(name));
            item.Set("path", JsonValue(file.path().generic_string()));
            item.Set("treeName", JsonValue(asset.name));
            item.Set("description", JsonValue(asset.description));
            item.Set("nodeCount", JsonValue(static_cast<int>(asset.nodes.size())));
            templates.Push(std::move(item));
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("templates", std::move(templates));
    result.Set("usage", JsonValue(std::string(
        "Import with bt.template.apply(template=<name>, path=<output .behaviortree>). "
        "After importing, adjust it for your purpose with bt.lint and bt.node.setField.")));
    return OkJson(std::move(result));
}

/// @brief payload を bt.* 編集 Operator の引数へ写す。Operator の引数名は payload のキーと同じ。
/// @note 型の読み替えは寛容にする (数値でない nodeId は 0、文字列でない name は空)。省略の判定と失敗の符号は Operator が持つ。
/// @note バスは path を必ず明示させる。Operator の「path を省略すると開いているパネルの木」をバスから暗黙に使わせない。
bool ReadBehaviorTreeArguments(const editor::EditorContext&, const EditorOperator& op, const JsonValue& payload,
                               OpArgs& args, OpResult& err)
{
    if (StringField(payload, "path").empty()) {
        err = OpResult::Err("BT_NOT_FOUND", "Specify a .behaviortree under projectRoot.");
        return false;
    }
    CopyDeclaredArguments(op, payload, args, DeclaredArgumentMode::CoerceIntAndBool);
    return true;
}

constexpr OperatorBinding BindBehaviorTreeEdit(std::string_view busType, std::string_view operatorId)
{
    return { busType, operatorId, {}, &RegisterBehaviorTreeOperators, nullptr, nullptr, &ReadBehaviorTreeArguments };
}

/// @brief .behaviortree の構造編集。登録の順は固定。
constexpr OperatorBinding BEHAVIOR_TREE_BINDINGS[] = {
    BindBehaviorTreeEdit("bt.autoLayout",        "bt.auto_layout"),
    BindBehaviorTreeEdit("bt.blackboard.add",    "bt.blackboard_add"),
    BindBehaviorTreeEdit("bt.blackboard.remove", "bt.blackboard_remove"),
    BindBehaviorTreeEdit("bt.node.add",          "bt.node_add"),
    BindBehaviorTreeEdit("bt.node.duplicate",    "bt.node_duplicate"),
    BindBehaviorTreeEdit("bt.node.remove",       "bt.node_remove"),
    BindBehaviorTreeEdit("bt.node.setField",     "bt.node_set_field"),
    BindBehaviorTreeEdit("bt.node.setOrder",     "bt.node_set_order"),
    BindBehaviorTreeEdit("bt.node.setParent",    "bt.node_set_parent"),
    BindBehaviorTreeEdit("bt.repair",            "bt.repair"),
    BindBehaviorTreeEdit("bt.template.apply",    "bt.template_apply"),
};
} // namespace

void RegisterBehaviorTreeHandlers(BusHandlerTable& table)
{
    table.AddQuery("bt.tree", [](BusCall& call) { return DoBehaviorTree(call.ctx, call.payload); });
    table.AddQuery("bt.lint", [](BusCall& call) { return DoBehaviorTreeLint(call.ctx, call.payload); });
    table.AddQuery("bt.guide", [](BusCall&) { return DoBehaviorTreeGuide(); });
    table.AddQuery("bt.schema", [](BusCall& call) { return DoBehaviorTreeSchema(call.payload); });
    table.AddQuery("bt.nodeField", [](BusCall& call) { return DoBehaviorTreeNodeField(call.ctx, call.payload); });
    table.AddQuery("bt.runtime", [](BusCall& call) { return DoBehaviorTreeRuntime(call.ctx, call.payload); });
    table.AddQuery("bt.diff", [](BusCall& call) { return DoBehaviorTreeDiff(call.ctx, call.payload); });
    table.AddQuery("bt.templateCatalog", [](BusCall& call) { return DoBehaviorTreeTemplateCatalog(call.ctx); });

    // .behaviortree の編集はアセット単体で完結し Scene を要らない。実体は Operator (Op/Graph/BehaviorTreeEditOperators.cpp)。
    AddOperatorBuilders(table, BEHAVIOR_TREE_BINDINGS);
}

} // namespace fbzz::editor::ai::bus
