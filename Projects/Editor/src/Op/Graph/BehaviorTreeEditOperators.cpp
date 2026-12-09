/// @file    BehaviorTreeEditOperators.cpp
/// @brief   .behaviortree の構造編集 (ノードの追加・削除・複製・親付け・順序・フィールド、Blackboard、修復、テンプレート取り込み) を行う Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの bt.node.* / bt.blackboard.* / bt.repair / bt.template.apply の編集の実体は、この Operator が持つ。バスは payload を写してここを呼ぶだけ。
/// @note すべて適用前の command を返す (deferredApply)。保存と取り消しは .behaviortree ファイルを丸ごと書き戻す方式で、バスの transaction が複数の編集を 1 つの履歴へ束ねる。
/// @note 引数を required にしないのは、省略したときの失敗の符号と文言が AI バスの応答の契約 (BT_NOT_FOUND / BT_NODE_NOT_FOUND / BAD_ARG) と同じでなければならないため。省略の判定は exec が持つ。
/// @see Docs/design/editor-operator-model.md
#include "BehaviorTreeEditOperatorsInternal.hpp"

#include <Core/Util/StringUtils.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/GraphEditor/BehaviorTreeOps.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/Graph/BehaviorTreeDocument.hpp>
#include <Engine/AI/BehaviorTreeAsset.hpp>
#include <Engine/AI/BehaviorTreeTypes.hpp>
#include "Op/Asset/ProjectFileResolve.hpp"
#include "Op/OperatorSupport.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

namespace bt = fbzz::ai;

OpParam PathParam()
{
    return MakeParam("path", OpParamType::String, "A .behaviortree under projectRoot (required)");
}

OpParam NodeIdParam(const char* desc = "Id of the target node (nodes[].id of bt.tree). Required.")
{
    return MakeParam("nodeId", OpParamType::Int, desc);
}

/// @brief 10 個の Operator に共通の宣言。
EditorOperator MakeTreeOperator(const char* id, const char* label, const char* desc, const char* undoLabel,
                                std::vector<OpParam> params)
{
    EditorOperator op;
    op.id            = id;
    op.label         = label;
    op.category      = "Behavior Tree";
    op.desc          = desc;
    op.kind          = OpKind::Mutation;
    op.undoLabel     = undoLabel;
    op.deferredApply = true;
    op.params        = std::move(params);
    return op;
}

/// @brief 数値の OpData を double として読む。数値でなければ 0。
double NumberOf(const OpData& value)
{
    return value.IsInt() ? static_cast<double>(value.AsInt64()) : value.AsDouble();
}

/// @brief 整数として読む。5.0 のような正確な整数の小数も受ける。それ以外は 0。
int IntegerOf(const OpData& value)
{
    int exact = 0;
    if (value.TryGetInt32(exact)) {
        return exact;
    }
    if (value.IsFloat()) {
        const double number = value.AsDouble();
        if (std::isfinite(number) && std::trunc(number) == number && number >= INT_MIN && number <= INT_MAX) {
            return static_cast<int>(number);
        }
    }
    return 0;
}

OpResult NodeNotFound()
{
    return OpResult::Err("BT_NODE_NOT_FOUND", "Node not found.");
}

void RegisterNodeAdd(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.node_add", "Add Behavior Tree Node",
        "Adds one node to a Behavior Tree file. If there is no root, the first node becomes the root.", "Add Behavior Tree Node",
        { PathParam(),
          MakeParam("nodeType", OpParamType::String, "A type name listed in nodeTypes of bt_guide. Required."),
          MakeParam("parentId", OpParamType::Int, "Id of the parent node. If omitted (0), the root is created."),
          MakeParam("name", OpParamType::String, "Display name. If omitted, the type name.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Add Behavior Tree Node",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                bt::BTNodeType nodeType{};
                const std::string typeName = args.GetString("nodeType");
                if (!btops::FindNodeType(typeName, nodeType)) {
                    return OpResult::Err("BAD_ARG", "Unknown BT nodeType: " + typeName);
                }
                // orphanOnReject=false: API 経路なので、繋げないなら追加ごと取り消し、
                // 呼び出しを成否で完結させる (孤立ノードが黙って増えない)。
                const btops::AddNodeResult added = btops::AddNode(
                    tree, nodeType, args.GetString("name"), args.GetInt("parentId"), 0.0f, 0.0f, false);
                if (!added.rejectReason.empty()) {
                    const bool rootExists = added.rejectReason.rfind("A root already exists.", 0) == 0;
                    return OpResult::Err(rootExists ? "BT_ROOT_EXISTS" : "BT_REPARENT_REJECTED", added.rejectReason);
                }
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

void RegisterNodeRemove(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.node_remove", "Remove Behavior Tree Node",
        "Deletes a node and all its descendants together. ", "Remove Behavior Tree Node", { PathParam(), NodeIdParam() });
    op.caution = "All descendant nodes are also removed.";
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Remove Behavior Tree Node",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                if (btops::RemoveSubtree(tree, args.GetInt("nodeId")) == 0) {
                    return NodeNotFound();
                }
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

void RegisterNodeSetParent(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.node_set_parent", "Reparent Behavior Tree Node",
        "Reparents a node. On success, its order becomes the end of the new parent.", "Reparent Behavior Tree Node",
        { PathParam(), NodeIdParam(), MakeParam("parentId", OpParamType::Int, "Id of the new parent. Required.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Reparent Behavior Tree Node",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                const std::string reason = btops::TryReparentNode(tree, args.GetInt("nodeId"), args.GetInt("parentId"));
                if (!reason.empty()) {
                    return OpResult::Err("BT_REPARENT_REJECTED", reason);
                }
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

void RegisterNodeSetOrder(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.node_set_order", "Set Behavior Tree Priority",
        "Rewrites the order (priority among siblings under the same parent) of a node.", "Set Behavior Tree Priority",
        { PathParam(), NodeIdParam(), MakeParam("order", OpParamType::Int, "The new order. Required.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Set Behavior Tree Priority",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                bt::BTNodeDef* node = tree.FindNode(args.GetInt("nodeId"));
                if (node == nullptr) {
                    return NodeNotFound();
                }
                if (!args.Has("order")) {
                    return OpResult::Err("BAD_ARG", "order is required.");
                }
                node->order = args.GetInt("order");
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

void RegisterNodeDuplicate(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.node_duplicate", "Duplicate Behavior Tree Subtree",
        "Duplicates the subtree rooted at a node. Same implementation as Duplicate Subtree in the Editor.", "Duplicate Behavior Tree Subtree",
        { PathParam(), NodeIdParam("Id of the root of the subtree to duplicate. The root cannot be duplicated. Required."),
          MakeParam("parentId", OpParamType::Int, "Parent of the copy. If omitted, it is placed as a sibling at the end of the original's parent.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Duplicate Behavior Tree Subtree",
            [&args](bt::BehaviorTreeAsset& tree, OpData& detail) -> OpResult {
                // 部分木ごと複製する。Editor の Duplicate Subtree と同一実装なので、
                // 「AI が作った木を人間が触ると形が変わる」食い違いが起きない。
                const int nodeId = args.GetInt("nodeId");
                const bt::BTNodeDef* source = tree.FindNode(nodeId);
                if (source == nullptr) {
                    return NodeNotFound();
                }
                if (source->parentId == 0) {
                    return OpResult::Err("BT_ROOT_EXISTS", "The root cannot be duplicated (a tree has only one root).");
                }
                const btops::DuplicateResult duplicated =
                    btops::DuplicateSubtree(tree, nodeId, 40.0f, 40.0f, args.GetInt("parentId"));
                if (duplicated.newRootId == 0) {
                    return OpResult::Err("BT_NODE_NOT_FOUND",
                        duplicated.rejectReason.empty() ? "Duplication failed." : duplicated.rejectReason);
                }
                if (!duplicated.rejectReason.empty()) {
                    return OpResult::Err("BT_REPARENT_REJECTED", duplicated.rejectReason);
                }
                detail.Set("rootNodeId", OpData(duplicated.newRootId));
                detail.Set("copiedNodes", OpData(static_cast<int>(duplicated.idMap.size())));
                // 新しい id を返さないと、複製直後に中身を編集するために
                // もう一度 bt.tree を読み直すことになる。
                OpData mapping = OpData::MakeArray();
                for (const auto& entry : duplicated.idMap) {
                    OpData item = OpData::MakeObject();
                    item.Set("from", OpData(entry.first));
                    item.Set("to", OpData(entry.second));
                    mapping.Push(std::move(item));
                }
                detail.Set("idMap", std::move(mapping));
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

/// @brief node の field へ value を書く。弾く理由は OpResult で返す。
OpResult WriteNodeField(bt::BehaviorTreeAsset& tree, bt::BTNodeDef& node, const std::string& field, const OpData& value)
{
    const auto asFloat = [&value]() { return static_cast<float>(NumberOf(value)); };
    if (field == "name") {
        node.name = value.AsString();
    } else if (field == "duration") {
        node.duration = asFloat();
    } else if (field == "durationRandom") {
        node.durationRandom = asFloat();
    } else if (field == "repeatCount") {
        node.repeatCount = IntegerOf(value);
    } else if (field == "repeatUntilFailure") {
        node.repeatUntilFailure = value.AsBool();
    } else if (field == "range") {
        node.range = asFloat();
    } else if (field == "threshold01") {
        node.threshold01 = asFloat();
    } else if (field == "acceptanceRadius") {
        node.acceptanceRadius = asFloat();
    } else if (field == "chaseEntity") {
        node.chaseEntity = value.AsBool();
    } else if (field == "repathInterval") {
        node.repathInterval = asFloat();
    } else if (field == "turnSpeedDeg") {
        node.turnSpeedDeg = asFloat();
    } else if (field == "keyName") {
        node.keyName = value.AsString();
    } else if (field == "moveTargetKey") {
        node.moveTargetKey = value.AsString();
    } else if (field == "animatorTrigger") {
        node.animatorTrigger = value.AsString();
    } else if (field == "waitForAnimation") {
        node.waitForAnimation = value.AsBool();
    } else if (field == "scriptMethod") {
        node.scriptMethod = value.AsString();
    } else if (field == "soundPath") {
        node.soundPath = value.AsString();
    } else if (field == "volume") {
        node.volume = asFloat();
    } else if (field == "withinSeconds") {
        node.withinSeconds = asFloat();
    } else if (field == "valueBool") {
        node.valueBool = value.AsBool();
    } else if (field == "valueInt") {
        node.valueInt = IntegerOf(value);
    } else if (field == "valueFloat") {
        node.valueFloat = asFloat();
    } else if (field == "valueString") {
        node.valueString = value.AsString();
    } else if (field == "editorX") {
        node.editorX = asFloat();
    } else if (field == "editorY") {
        node.editorY = asFloat();
    } else if (field == "abortMode") {
        // 純粋条件以外へ付けると Validate が保存を拒否する。理由を先に返す。
        const std::string mode = util::StringUtils::ToLowerCopy(value.AsString());
        const bool canAbort = bt::BTNodeIsPureCondition(node.type) || node.type == bt::BTNodeType::BlackboardCondition;
        if (!canAbort && mode != "none") {
            return OpResult::Err("BT_ABORT_NOT_ALLOWED",
                std::string(bt::BTNodeTypeName(node.type))
                + " has side effects, so abortMode cannot be set "
                  "(the world would change on every abort check and the tree would become non-deterministic)");
        }
        if (mode == "none") {
            node.abortMode = bt::AbortMode::None;
        } else if (mode == "self") {
            node.abortMode = bt::AbortMode::Self;
        } else if (mode == "lowerpriority") {
            node.abortMode = bt::AbortMode::LowerPriority;
        } else if (mode == "both") {
            node.abortMode = bt::AbortMode::Both;
        } else {
            return OpResult::Err("BAD_ARG", "abortMode is none/self/lowerPriority/both");
        }
    } else if (field == "compareOp") {
        const std::string compare = value.AsString();
        const char* names[] = { "==", "!=", "<", "<=", ">", ">=" };
        int found = -1;
        for (int index = 0; index < 6; ++index) {
            if (compare == names[index]) {
                found = index;
            }
        }
        if (found < 0) {
            return OpResult::Err("BAD_ARG", "compareOp is == != < <= > >=");
        }
        node.compareOp = static_cast<bt::BTCompareOp>(found);
    } else if (field == "successPolicy") {
        // Parallel の成否。bt.schema が受理値として公開しているので、ここでも受ける。
        const std::string policy = util::StringUtils::ToLowerCopy(value.AsString());
        if (policy == "requireone") {
            node.successPolicy = bt::BTParallelPolicy::RequireOne;
        } else if (policy == "requireall") {
            node.successPolicy = bt::BTParallelPolicy::RequireAll;
        } else {
            return OpResult::Err("BAD_ARG", "successPolicy is requireOne / requireAll");
        }
    } else {
        return OpResult::Err("BT_UNKNOWN_FIELD", "Unknown field: " + field);
    }

    // Blackboard キーは実在するものだけ。存在しない名前は保存も Compile も通り、
    // 実行時に黙って無視される気づきにくい壊れ方をする。
    if ((field == "keyName" || field == "moveTargetKey") && !value.AsString().empty()) {
        const std::string key = value.AsString();
        const bool known = std::any_of(tree.blackboard.begin(), tree.blackboard.end(),
            [&key](const bt::BlackboardDef& def) { return def.name == key; });
        if (!known) {
            return OpResult::Err("BT_UNKNOWN_KEY",
                "Key does not exist in the Blackboard: " + key
                + " (check the blackboard of bt.tree, or create it first with bt.blackboard.add)");
        }
    }
    return OpResult::Ok();
}

void RegisterNodeSetField(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.node_set_field", "Set Behavior Tree Field",
        "Rewrites one field of a node. The fields and ranges it accepts are defined by fields of bt.schema.", "Set Behavior Tree Field",
        { PathParam(), NodeIdParam(),
          MakeParam("field", OpParamType::String, "A name listed in fields of bt.schema. Required."),
          MakeParam("value", OpParamType::Data, "The value to write (follows the type of the field). Required.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Set Behavior Tree Field",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                bt::BTNodeDef* node = tree.FindNode(args.GetInt("nodeId"));
                if (node == nullptr) {
                    return NodeNotFound();
                }
                const std::string field = args.GetString("field");
                const OpData* value = args.GetData("value");
                if (field.empty() || value == nullptr) {
                    return OpResult::Err("BAD_ARG", "field and value are required.");
                }
                // 目録に無い名前と、実在するが種別が読まないフィールドを分けて弾く。
                // 後者を拒否しないと保存も Validate も通り、「設定したのに行動が
                // 変わらない」という気づきにくい形でしか壊れが現れない。
                if (btdoc::FindFieldSpec(field) == nullptr) {
                    return OpResult::Err("BT_UNKNOWN_FIELD", "Unknown field: " + field
                        + " (see fields in bt.schema)");
                }
                if (!btdoc::FieldAppliesTo(field, node->type)) {
                    return OpResult::Err("BT_FIELD_NOT_APPLICABLE",
                        std::string(bt::BTNodeTypeName(node->type)) + " does not read " + field
                        + " (it can be saved but is ignored at runtime). Check with "
                          "bt.schema(nodeType=\"" + bt::BTNodeTypeName(node->type)
                        + "\") for the fields that node reads");
                }
                return WriteNodeField(tree, *node, field, *value);
            });
    };
    registry.Register(std::move(op));
}

void RegisterBlackboardAdd(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.blackboard_add", "Add Blackboard Key",
        "Adds one key to the Blackboard.", "Add Blackboard Key",
        { PathParam(), MakeParam("name", OpParamType::String, "Key name. Required."),
          MakeParam("type", OpParamType::String, "bool / int / float / vector3 / entity / string. If omitted or unknown, bool.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Add Blackboard Key",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                const std::string name = args.GetString("name");
                if (name.empty()) {
                    return OpResult::Err("BAD_ARG", "name is required.");
                }
                if (std::any_of(tree.blackboard.begin(), tree.blackboard.end(),
                        [&name](const bt::BlackboardDef& def) { return def.name == name; })) {
                    return OpResult::Err("BT_KEY_EXISTS", "A key with the same name already exists: " + name);
                }
                bt::BlackboardDef def;
                def.name = name;
                const std::string typeName = util::StringUtils::ToLowerCopy(args.GetString("type"));
                if (typeName == "int") {
                    def.type = bt::BlackboardType::Int;
                } else if (typeName == "float") {
                    def.type = bt::BlackboardType::Float;
                } else if (typeName == "vector3") {
                    def.type = bt::BlackboardType::Vector3;
                } else if (typeName == "entity") {
                    def.type = bt::BlackboardType::Entity;
                } else if (typeName == "string") {
                    def.type = bt::BlackboardType::String;
                } else {
                    def.type = bt::BlackboardType::Bool;
                }
                tree.blackboard.push_back(std::move(def));
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

void RegisterBlackboardRemove(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.blackboard_remove", "Remove Blackboard Key",
        "Removes one key from the Blackboard. Reserved keys cannot be removed.", "Remove Blackboard Key",
        { PathParam(), MakeParam("name", OpParamType::String, "Key name. Required.") });
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Remove Blackboard Key",
            [&args](bt::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                const std::string name = args.GetString("name");
                const auto found = std::find_if(tree.blackboard.begin(), tree.blackboard.end(),
                    [&name](const bt::BlackboardDef& def) { return def.name == name; });
                if (found == tree.blackboard.end()) {
                    return OpResult::Err("BT_KEY_NOT_FOUND", "Key not found: " + name);
                }
                if (found->reserved) {
                    return OpResult::Err("BT_KEY_RESERVED",
                        "Reserved keys cannot be deleted (PerceptionSystem etc. write to them at fixed indices): " + name);
                }
                tree.blackboard.erase(found);
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

/// @brief 綴り違いのキー名を、既存キーのうち最も近い名前へ寄せる。
/// @note 完全一致が無いので、大文字小文字を無視した前方一致 → 部分一致で選ぶ。同じくらい近いなら短い方 (余計な修飾が付いていない方) を採る。
std::string NearestBlackboardKey(const bt::BehaviorTreeAsset& tree, const std::string& wanted)
{
    if (wanted.empty()) {
        return {};
    }
    const std::string lowered = util::StringUtils::ToLowerCopy(wanted);
    std::string best;
    for (const auto& def : tree.blackboard) {
        const std::string candidate = util::StringUtils::ToLowerCopy(def.name);
        if (candidate == lowered) {
            return def.name;
        }
        const bool related = candidate.starts_with(lowered)
                          || lowered.starts_with(candidate)
                          || candidate.find(lowered) != std::string::npos
                          || lowered.find(candidate) != std::string::npos;
        if (related && (best.empty() || def.name.size() < best.size())) {
            best = def.name;
        }
    }
    return best;
}

void RegisterRepair(OperatorRegistry& registry)
{
    const char* flagDesc = "Fix when true. If omitted, true.";
    EditorOperator op = MakeTreeOperator("bt.repair", "Repair Behavior Tree",
        "Mechanically fixes only the defects that bt.lint reported as autoFixable=true. Does not touch design decisions (what the tree does).", "Repair Behavior Tree",
        { PathParam(),
          MakeParam("fixAborts", OpParamType::Bool, flagDesc),
          MakeParam("fixDurations", OpParamType::Bool, flagDesc),
          MakeParam("fixWeights", OpParamType::Bool, flagDesc),
          MakeParam("fixKeys", OpParamType::Bool, flagDesc) });
    op.caution = "Automatic replacement chooses keys by name similarity only. Fixing weights cannot restore an intended bias.";
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        return btdoc::BuildTreeEdit(context, args.GetString("path"), "Repair Behavior Tree",
            [&args](bt::BehaviorTreeAsset& tree, OpData& detail) -> OpResult {
                // 省略は true。明示された false だけが直す対象から外す。
                const auto flag = [&args](const char* name) { return !args.Has(name) || args.GetBool(name); };
                const bool fixAborts    = flag("fixAborts");
                const bool fixDurations = flag("fixDurations");
                const bool fixWeights   = flag("fixWeights");
                const bool fixKeys      = flag("fixKeys");

                OpData repaired = OpData::MakeArray();
                const auto record = [&repaired](const char* code, int nodeId, std::string text) {
                    OpData item = OpData::MakeObject();
                    item.Set("code", OpData(std::string(code)));
                    item.Set("nodeId", OpData(nodeId));
                    item.Set("detail", OpData(std::move(text)));
                    repaired.Push(std::move(item));
                };

                // 修復対象は lint が指した nodeId をそのまま使う。同じ判定を書き直すと、
                // lint が指摘した箇所と repair が直す箇所がずれていく。
                for (const auto& warning : bt::CollectBehaviorTreeWarnings(tree)) {
                    bt::BTNodeDef* node = tree.FindNode(warning.nodeId);
                    if (node == nullptr) {
                        continue;
                    }
                    if (fixAborts && warning.code == "no-lower-priority-abort") {
                        node->abortMode = bt::AbortMode::LowerPriority;
                        record("no-lower-priority-abort", node->id, "Set abortMode to lowerPriority.");
                    } else if (fixDurations && warning.code == "zero-cooldown") {
                        node->duration = 1.0f;
                        record("zero-cooldown", node->id, "Set duration to 1.0 s.");
                    } else if (fixDurations && warning.code == "zero-duration-wait") {
                        node->duration = 1.0f;
                        record("zero-duration-wait", node->id, "Set duration to 1.0 s.");
                    } else if (fixWeights && warning.code == "zero-weights") {
                        for (float& weight : node->childWeights) {
                            weight = 1.0f;
                        }
                        record("zero-weights", node->id, "Reset all weights to 1 (equal probability).");
                    } else if (fixKeys && warning.code == "unresolved-key") {
                        if (const std::string replacement = NearestBlackboardKey(tree, node->keyName);
                            !replacement.empty() && replacement != node->keyName) {
                            record("unresolved-key", node->id,
                                   "keyName \"" + node->keyName + "\" changed to \"" + replacement + "\"");
                            node->keyName = replacement;
                        }
                        if (const std::string replacement = NearestBlackboardKey(tree, node->moveTargetKey);
                            !replacement.empty() && replacement != node->moveTargetKey) {
                            record("unresolved-key", node->id,
                                   "moveTargetKey \"" + node->moveTargetKey + "\" changed to \""
                                   + replacement + "\"");
                            node->moveTargetKey = replacement;
                        }
                    }
                }
                detail.Set("repaired", std::move(repaired));
                // 直せなかったものを残す。空配列を返さないと「全部直った」と読まれる。
                OpData remaining = OpData::MakeArray();
                for (const auto& warning : bt::CollectBehaviorTreeWarnings(tree)) {
                    OpData item = OpData::MakeObject();
                    item.Set("nodeId", OpData(warning.nodeId));
                    item.Set("code", OpData(warning.code));
                    item.Set("message", OpData(warning.message));
                    const btdoc::FixHint* hint = btdoc::FindFixHint(warning.code);
                    item.Set("autoFixable", OpData(hint != nullptr && hint->autoFixable));
                    remaining.Push(std::move(item));
                }
                detail.Set("remaining", std::move(remaining));
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));
}

/// @brief テンプレートの木を path へ書き出す。既存ファイルがあれば取り消しで元へ戻す。
OpResult BuildTemplateApply(OpContext& context, const OpArgs& args)
{
    namespace fs = std::filesystem;
    fs::path absolute;
    std::string relative;
    if (!ResolveProjectFile(context.ctx, args.GetString("path"), absolute, relative)) {
        return OpResult::Err("BT_NOT_FOUND", "Specify a .behaviortree under projectRoot.");
    }

    // 取り込みだけは書き出し先が存在しなくてよい。他の編集は既存の木を読んで書き換えるが、
    // 取り込みは木そのものを差し替えるため、読み込みの成否条件が違う。
    fs::path templatePath;
    const std::string requested = args.GetString("template");
    if (!btdoc::ResolveTemplate(context.ctx, requested, templatePath)) {
        return OpResult::Err("BT_TEMPLATE_NOT_FOUND",
            "Template not found: " + requested
            + " (check the name with bt.templateCatalog)");
    }
    bt::BehaviorTreeAsset templateTree;
    std::string templateError;
    if (!bt::ParseBehaviorTreeAsset(templatePath.generic_string(), templateTree, &templateError)) {
        return OpResult::Err("BT_PARSE_FAILED", templateError);
    }
    bt::EnsureReservedBlackboardKeys(templateTree);
    templateTree.name = args.Has("name") ? args.GetString("name") : absolute.stem().generic_string();
    // 説明はテンプレートのもの。持ち越すと生成した全ての木が同じ説明を持つ。
    templateTree.description = args.Has("description") ? args.GetString("description") : std::string();

    std::string validateError;
    if (!bt::ValidateBehaviorTreeAsset(templateTree, &validateError)) {
        return OpResult::Err("BT_INVALID", validateError);
    }

    // 上書き先が既にあれば Undo で戻せるよう中身を控える。
    const bool existed = fs::is_regular_file(absolute);
    bt::BehaviorTreeAsset previous;
    if (existed) {
        (void)bt::ParseBehaviorTreeAsset(absolute.generic_string(), previous);
    }

    OpData detail = OpData::MakeObject();
    detail.Set("template", OpData(templatePath.generic_string()));
    detail.Set("overwrote", OpData(existed));
    detail.Set("nodeCount", OpData(static_cast<int>(templateTree.nodes.size())));
    // 取り込んだ直後に触る id が判らないと、必ず bt.tree を読み直すことになる。
    OpData roots = OpData::MakeArray();
    for (const int rootId : templateTree.FindRootIds()) {
        roots.Push(OpData(rootId));
    }
    detail.Set("roots", std::move(roots));

    EditorContext* editorContext = &context.ctx;
    const std::string target = absolute.generic_string();
    OpResult result;
    result.command = std::make_unique<LambdaCommand>(HistoryLabel(context, "Apply Behavior Tree Template"),
        [editorContext, target, templateTree]() {
            std::error_code createError;
            fs::create_directories(fs::path(target).parent_path(), createError);
            if (bt::SaveBehaviorTreeAsset(target, templateTree)) {
                editorContext->requests.Post(request::RefreshAssetBrowser{});
            }
        },
        [editorContext, target, existed, previous]() {
            std::error_code removeError;
            if (existed) {
                (void)bt::SaveBehaviorTreeAsset(target, previous);
            } else {
                fs::remove(target, removeError);
            }
            editorContext->requests.Post(request::RefreshAssetBrowser{});
        });
    result.commandApplied = false;
    result.data.Set("detail", std::move(detail));
    return result;
}

void RegisterTemplateApply(OperatorRegistry& registry)
{
    EditorOperator op = MakeTreeOperator("bt.template_apply", "Apply Behavior Tree Template",
        "Writes the template tree out as a .behaviortree. An existing file at the destination is overwritten, and undo restores it.", "Apply Behavior Tree Template",
        { PathParam(),
          MakeParam("template", OpParamType::String, "A name from bt.templateCatalog, or a .behaviortree path relative to projectRoot. Required."),
          MakeParam("name", OpParamType::String, "Name of the tree. If omitted, the file name of the destination."),
          MakeParam("description", OpParamType::String, "Description of the tree. If omitted, empty.") });
    op.caution = "Overwrites a file of the same name at the destination if there is one.";
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult { return BuildTemplateApply(context, args); };
    registry.Register(std::move(op));
}

} // namespace

void RegisterBehaviorTreeEditOperators(OperatorRegistry& registry)
{
    RegisterNodeAdd(registry);
    RegisterNodeRemove(registry);
    RegisterNodeSetParent(registry);
    RegisterNodeSetOrder(registry);
    RegisterNodeDuplicate(registry);
    RegisterNodeSetField(registry);
    RegisterBlackboardAdd(registry);
    RegisterBlackboardRemove(registry);
    RegisterRepair(registry);
    RegisterTemplateApply(registry);
}

} // namespace fbzz::editor
