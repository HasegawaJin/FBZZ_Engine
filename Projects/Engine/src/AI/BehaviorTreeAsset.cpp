/// @file    BehaviorTreeAsset.cpp
/// @brief   .behaviortree のヘルパー・検証・TOML 入出力。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note TOML の規約:
/// @note - Save は EncodeGuidRefs → file_io::WriteText(AssetManager::ResolveAssetPath(path))
/// @note - Load は ReadText(ResolveAssetPath(path)) → toml::parse → DecodeGuidRefs
/// @note - int / enum は std::int64_t へキャストして書く
/// @note - 読み込みは全て value_or で既定値を持たせる (フィールド追加で既存アセットが壊れない)
#include <Engine/AI/BehaviorTreeAsset.hpp>

#include <Engine/Asset/References/AssetPath.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Core/Util/FileIO.hpp>

#include <toml++/toml.hpp>

#include <algorithm>
#include <numeric>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::ai {

namespace {

void SetError(std::string* outError, const std::string& message)
{
    if (outError) {
        *outError = message;
    }
}

/// @name Vector3 ⇔ TOML 配列

toml::array WriteVector3(const math::Vector3& value)
{
    return toml::array{ static_cast<double>(value.x),
                        static_cast<double>(value.y),
                        static_cast<double>(value.z) };
}

math::Vector3 ReadVector3(const toml::node* node, const math::Vector3& fallback)
{
    const auto* array = node ? node->as_array() : nullptr;
    if (!array || array->size() < 3) {
        return fallback;
    }
    return { static_cast<float>((*array)[0].value_or(static_cast<double>(fallback.x))),
             static_cast<float>((*array)[1].value_or(static_cast<double>(fallback.y))),
             static_cast<float>((*array)[2].value_or(static_cast<double>(fallback.z))) };
}

/// @name ノード

toml::table WriteNode(const BTNodeDef& node)
{
    toml::table table;
    table.insert("id",       static_cast<std::int64_t>(node.id));
    table.insert("parent",   static_cast<std::int64_t>(node.parentId));
    table.insert("order",    static_cast<std::int64_t>(node.order));
    table.insert("type",     static_cast<std::int64_t>(node.type));
    table.insert("name",     node.name);
    table.insert("editorX",  static_cast<double>(node.editorX));
    table.insert("editorY",  static_cast<double>(node.editorY));

    table.insert("abortMode", static_cast<std::int64_t>(node.abortMode));

    table.insert("repeatCount",        static_cast<std::int64_t>(node.repeatCount));
    table.insert("repeatUntilFailure", node.repeatUntilFailure);
    table.insert("duration",           static_cast<double>(node.duration));
    table.insert("durationRandom",     static_cast<double>(node.durationRandom));
    table.insert("successPolicy",      static_cast<std::int64_t>(node.successPolicy));

    toml::array weights;
    for (const float weight : node.childWeights) {
        weights.push_back(static_cast<double>(weight));
    }
    table.insert("childWeights", std::move(weights));

    table.insert("keyName",       node.keyName);
    table.insert("compareOp",     static_cast<std::int64_t>(node.compareOp));
    table.insert("valueType",     static_cast<std::int64_t>(node.valueType));
    table.insert("valueBool",     node.valueBool);
    table.insert("valueInt",      static_cast<std::int64_t>(node.valueInt));
    table.insert("valueFloat",    static_cast<double>(node.valueFloat));
    table.insert("valueVector3",  WriteVector3(node.valueVector3));
    table.insert("valueString",   node.valueString);
    table.insert("withinSeconds", static_cast<double>(node.withinSeconds));

    table.insert("moveTargetKey",    node.moveTargetKey);
    table.insert("acceptanceRadius", static_cast<double>(node.acceptanceRadius));
    table.insert("chaseEntity",      node.chaseEntity);
    table.insert("repathInterval",   static_cast<double>(node.repathInterval));

    table.insert("range",        static_cast<double>(node.range));
    table.insert("turnSpeedDeg", static_cast<double>(node.turnSpeedDeg));

    table.insert("animatorTrigger",  node.animatorTrigger);
    table.insert("waitForAnimation", node.waitForAnimation);
    // soundPath はアセット参照。GuidRefCodec が保存直前に guid: へ変換する。
    table.insert("soundPath",        node.soundPath);
    table.insert("volume",           static_cast<double>(node.volume));
    table.insert("scriptMethod",     node.scriptMethod);
    table.insert("threshold01",      static_cast<double>(node.threshold01));

    return table;
}

BTNodeDef ReadNode(const toml::table& table)
{
    BTNodeDef node;
    node.id       = static_cast<int>(table["id"].value_or(std::int64_t{ 0 }));
    node.parentId = static_cast<int>(table["parent"].value_or(std::int64_t{ 0 }));
    node.order    = static_cast<int>(table["order"].value_or(std::int64_t{ 0 }));
    node.type     = static_cast<BTNodeType>(
        table["type"].value_or(static_cast<std::int64_t>(BTNodeType::Sequence)));
    node.name     = table["name"].value_or(std::string{});
    node.editorX  = static_cast<float>(table["editorX"].value_or(0.0));
    node.editorY  = static_cast<float>(table["editorY"].value_or(0.0));

    node.abortMode = static_cast<AbortMode>(
        table["abortMode"].value_or(static_cast<std::int64_t>(AbortMode::None)));

    node.repeatCount        = static_cast<int>(table["repeatCount"].value_or(std::int64_t{ 0 }));
    node.repeatUntilFailure = table["repeatUntilFailure"].value_or(false);
    node.duration           = static_cast<float>(table["duration"].value_or(1.0));
    node.durationRandom     = static_cast<float>(table["durationRandom"].value_or(0.0));
    node.successPolicy      = static_cast<BTParallelPolicy>(
        table["successPolicy"].value_or(static_cast<std::int64_t>(BTParallelPolicy::RequireAll)));

    if (const auto* weights = table["childWeights"].as_array()) {
        node.childWeights.reserve(weights->size());
        for (const auto& element : *weights) {
            node.childWeights.push_back(static_cast<float>(element.value_or(1.0)));
        }
    }

    node.keyName       = table["keyName"].value_or(std::string{});
    node.compareOp     = static_cast<BTCompareOp>(
        table["compareOp"].value_or(static_cast<std::int64_t>(BTCompareOp::Equal)));
    node.valueType     = static_cast<BlackboardType>(
        table["valueType"].value_or(static_cast<std::int64_t>(BlackboardType::Bool)));
    node.valueBool     = table["valueBool"].value_or(false);
    node.valueInt      = static_cast<int>(table["valueInt"].value_or(std::int64_t{ 0 }));
    node.valueFloat    = static_cast<float>(table["valueFloat"].value_or(0.0));
    node.valueVector3  = ReadVector3(table["valueVector3"].node(), math::Vector3::ZERO);
    node.valueString   = table["valueString"].value_or(std::string{});
    node.withinSeconds = static_cast<float>(table["withinSeconds"].value_or(0.0));

    node.moveTargetKey    = table["moveTargetKey"].value_or(std::string{});
    node.acceptanceRadius = static_cast<float>(table["acceptanceRadius"].value_or(0.5));
    node.chaseEntity      = table["chaseEntity"].value_or(false);
    node.repathInterval   = static_cast<float>(table["repathInterval"].value_or(0.4));

    node.range        = static_cast<float>(table["range"].value_or(5.0));
    node.turnSpeedDeg = static_cast<float>(table["turnSpeedDeg"].value_or(360.0));

    node.animatorTrigger  = table["animatorTrigger"].value_or(std::string{});
    node.waitForAnimation = table["waitForAnimation"].value_or(false);
    node.soundPath        = table["soundPath"].value_or(std::string{});
    node.volume           = static_cast<float>(table["volume"].value_or(1.0));
    node.scriptMethod     = table["scriptMethod"].value_or(std::string{});
    node.threshold01      = static_cast<float>(table["threshold01"].value_or(0.3));

    return node;
}

/// @name Blackboard 定義

toml::table WriteBlackboardDef(const BlackboardDef& def)
{
    toml::table table;
    table.insert("name",     def.name);
    table.insert("type",     static_cast<std::int64_t>(def.type));
    table.insert("reserved", def.reserved);
    table.insert("defaultBool",    def.defaultBool);
    table.insert("defaultInt",     static_cast<std::int64_t>(def.defaultInt));
    table.insert("defaultFloat",   static_cast<double>(def.defaultFloat));
    table.insert("defaultVector3", WriteVector3(def.defaultVector3));
    table.insert("defaultString",  def.defaultString);
    return table;
}

BlackboardDef ReadBlackboardDef(const toml::table& table)
{
    BlackboardDef def;
    def.name     = table["name"].value_or(std::string{});
    def.type     = static_cast<BlackboardType>(
        table["type"].value_or(static_cast<std::int64_t>(BlackboardType::Bool)));
    def.reserved = table["reserved"].value_or(false);
    def.defaultBool    = table["defaultBool"].value_or(false);
    def.defaultInt     = static_cast<int>(table["defaultInt"].value_or(std::int64_t{ 0 }));
    def.defaultFloat   = static_cast<float>(table["defaultFloat"].value_or(0.0));
    def.defaultVector3 = ReadVector3(table["defaultVector3"].node(), math::Vector3::ZERO);
    def.defaultString  = table["defaultString"].value_or(std::string{});
    return def;
}

} // namespace

const BTNodeDef* BehaviorTreeAsset::FindNode(int id) const
{
    for (const BTNodeDef& node : nodes)
        if (node.id == id) {
            return &node;
        }
    return nullptr;
}

BTNodeDef* BehaviorTreeAsset::FindNode(int id)
{
    for (BTNodeDef& node : nodes)
        if (node.id == id) {
            return &node;
        }
    return nullptr;
}

std::vector<int> BehaviorTreeAsset::FindRootIds() const
{
    std::vector<int> roots;
    for (const BTNodeDef& node : nodes)
        if (node.parentId == 0) {
            roots.push_back(node.id);
        }
    return roots;
}

void EnsureReservedBlackboardKeys(BehaviorTreeAsset& asset)
{
    const std::vector<BlackboardDef>& reserved = ReservedBlackboardDefs();

    // 予約キーと同名のユーザー定義は上書きせず取り除く。予約キーの型は PerceptionSystem の
    // 書き込む型と一致している必要があり、型を変えた定義を残すと書き込みが
    // 静かに失敗し続ける (Set*() は false を返すだけ)。
    std::vector<BlackboardDef> userDefs;
    userDefs.reserve(asset.blackboard.size());
    for (const BlackboardDef& def : asset.blackboard) {
        if (def.name.empty()) {
            continue;
        }
        const bool clashes = std::any_of(reserved.begin(), reserved.end(),
            [&def](const BlackboardDef& r) { return r.name == def.name; });
        if (clashes) {
            continue;
        }
        userDefs.push_back(def);
    }

    asset.blackboard = reserved;
    asset.blackboard.insert(asset.blackboard.end(), userDefs.begin(), userDefs.end());
}

bool ValidateBehaviorTreeAsset(const BehaviorTreeAsset& asset, std::string* outError)
{
    if (asset.nodes.empty()) {
        SetError(outError, "The tree has no nodes.");
        return false;
    }

    // id の一意性
    std::unordered_map<int, std::size_t> indexOfId;
    indexOfId.reserve(asset.nodes.size());
    for (std::size_t i = 0; i < asset.nodes.size(); ++i) {
        const BTNodeDef& node = asset.nodes[i];
        if (node.id == 0) {
            SetError(outError, "A node has id = 0 (0 is reserved as the invalid value).");
            return false;
        }
        if (!indexOfId.emplace(node.id, i).second) {
            SetError(outError, "Duplicate node id: " + std::to_string(node.id));
            return false;
        }
    }

    // ルートは 1 個
    const std::vector<int> roots = asset.FindRootIds();
    if (roots.empty()) {
        SetError(outError, "There is no root node (0 nodes without a parent).");
        return false;
    }
    if (roots.size() > 1) {
        SetError(outError, "There are " + std::to_string(roots.size()) + " root nodes.");
        return false;
    }

    // 親の存在と子の個数
    std::unordered_map<int, int> childCount;
    childCount.reserve(asset.nodes.size());
    for (const BTNodeDef& node : asset.nodes) {
        if (node.parentId == 0) {
            continue;
        }
        if (!indexOfId.contains(node.parentId)) {
            SetError(outError, "Parent id " + std::to_string(node.parentId)
                               + " does not exist (node id " + std::to_string(node.id) + ")");
            return false;
        }
        ++childCount[node.parentId];
    }

    for (const BTNodeDef& node : asset.nodes) {
        const int maxChildren = BTNodeMaxChildren(node.type);
        // 無制限
        if (maxChildren < 0) {
            continue;
        }

        const auto it = childCount.find(node.id);
        const int actual = it == childCount.end() ? 0 : it->second;
        if (actual > maxChildren) {
            SetError(outError, std::string(BTNodeTypeName(node.type)) + " can have at most "
                               + std::to_string(maxChildren) + " children, but it has "
                               + std::to_string(actual) + " children (node id "
                               + std::to_string(node.id) + ")");
            return false;
        }
    }

    // 循環の検出
    // 各ノードから親を辿ってルートへ到達できることを確認する。
    for (const BTNodeDef& node : asset.nodes) {
        std::unordered_set<int> seen;
        int current = node.id;
        while (current != 0) {
            if (!seen.insert(current).second) {
                SetError(outError, "The parent-child relation contains a cycle (includes node id "
                                   + std::to_string(node.id) + ").");
                return false;
            }
            const auto it = indexOfId.find(current);
            if (it == indexOfId.end()) {
                break;
            }
            current = asset.nodes[it->second].parentId;
        }
    }

    // abortMode は純粋条件にのみ
    // observerAborts は Running 中に毎 tick 条件を再評価するため、副作用のあるノードを
    // 指定すると中断のたびに Blackboard 書き換えやアニメ再生が起きて木が非決定的になる。
    // 実行時に気付くのは困難なため保存時点で止める。
    for (const BTNodeDef& node : asset.nodes) {
        if (node.abortMode == AbortMode::None) {
            continue;
        }
        if (BTNodeIsPureCondition(node.type)) {
            continue;
        }

        SetError(outError, std::string(BTNodeTypeName(node.type))
                           + " has side effects, so abortMode cannot be set (node id "
                           + std::to_string(node.id) + ")");
        return false;
    }

    return true;
}

/// @name TOML 入出力

bool SaveBehaviorTreeAsset(const std::string& path, const BehaviorTreeAsset& asset,
                           std::string* outError)
{
    // 壊れた木をディスクへ書くと次にロードしたプロジェクトが起動時に落ちるため、
    // エディタ上で直せるうちに保存前検証で止める。
    if (!ValidateBehaviorTreeAsset(asset, outError)) {
        return false;
    }

    toml::table root;
    root.insert("version",     static_cast<std::int64_t>(asset.version));
    root.insert("name",        asset.name);
    root.insert("description", asset.description);
    root.insert("nextNodeId",  static_cast<std::int64_t>(asset.nextNodeId));

    toml::array nodes;
    for (const BTNodeDef& node : asset.nodes) {
        nodes.push_back(WriteNode(node));
    }
    root.insert("nodes", std::move(nodes));

    toml::array blackboard;
    for (const BlackboardDef& def : asset.blackboard) {
        blackboard.push_back(WriteBlackboardDef(def));
    }
    root.insert("blackboard", std::move(blackboard));

    // アセット参照 (soundPath 等) を guid: へ変換する。リネーム・移動しても参照が切れない
    // ようにするためで、ディスク上だけが guid、メモリ上は常に "Assets/..." パス (GuidRefCodec の規約)。
    asset::EncodeGuidRefs(root);

    std::ostringstream stream;
    stream << "# FBZZ Engine — Behavior Tree\n";
    stream << "# The tree structure is held by parent / order. A lower order has higher priority (left to right).\n\n";
    stream << root;
    stream << '\n';

    if (!util::file_io::WriteText(asset::ResolveAssetPath(path), stream.str())) {
        SetError(outError, "Failed to write the Behavior Tree: " + path);
        return false;
    }
    return true;
}

bool ParseBehaviorTreeAsset(const std::string& path, BehaviorTreeAsset& out,
                            std::string* outError)
{
    std::string text;
    if (!util::file_io::ReadText(asset::ResolveAssetPath(path), text)) {
        SetError(outError, "Failed to read the Behavior Tree: " + path);
        return false;
    }

    toml::parse_result result = toml::parse(text);
    if (!result) {
        SetError(outError, "The Behavior Tree TOML is invalid: "
                           + std::string(result.error().description()));
        return false;
    }
    asset::DecodeGuidRefs(result.table());

    BehaviorTreeAsset loaded;
    loaded.version     = static_cast<int>(result["version"].value_or(std::int64_t{ 1 }));
    loaded.name        = result["name"].value_or(std::string{ "Behavior Tree" });
    loaded.description = result["description"].value_or(std::string{});
    loaded.nextNodeId  = static_cast<int>(result["nextNodeId"].value_or(std::int64_t{ 1 }));

    if (const auto* nodes = result["nodes"].as_array()) {
        loaded.nodes.reserve(nodes->size());
        for (const auto& element : *nodes)
            if (const auto* table = element.as_table()) {
                loaded.nodes.push_back(ReadNode(*table));
            }
    }

    if (const auto* blackboard = result["blackboard"].as_array()) {
        loaded.blackboard.reserve(blackboard->size());
        for (const auto& element : *blackboard)
            if (const auto* table = element.as_table()) {
                loaded.blackboard.push_back(ReadBlackboardDef(*table));
            }
    }

    // nextNodeId が既存 id と衝突していたら押し上げる。手書きの .behaviortree や
    // クラッシュ中保存で id が重複すると、次に追加したノードが既存を上書きする。
    for (const BTNodeDef& node : loaded.nodes) {
        loaded.nextNodeId = std::max(loaded.nextNodeId, node.id + 1);
    }

    // 予約キーの並びを正す (旧アセット / 手書きアセットの自動移行)。
    EnsureReservedBlackboardKeys(loaded);

    out = std::move(loaded);
    return true;
}

bool LoadBehaviorTreeAsset(const std::string& path, BehaviorTreeAsset& out,
                           std::string* outError)
{
    BehaviorTreeAsset loaded;
    if (!ParseBehaviorTreeAsset(path, loaded, outError)) {
        return false;
    }
    if (!ValidateBehaviorTreeAsset(loaded, outError)) {
        return false;
    }
    out = std::move(loaded);
    return true;
}

std::vector<BTWarning> CollectBehaviorTreeWarnings(const BehaviorTreeAsset& asset)
{
    std::vector<BTWarning> warnings;

    std::unordered_map<int, int> childCount;
    for (const BTNodeDef& node : asset.nodes)
        if (node.parentId != 0) {
            ++childCount[node.parentId];
        }

    const auto hasKey = [&asset](const std::string& name) {
        // 未指定は警告しない
        if (name.empty()) {
            return true;
        }
        return std::any_of(asset.blackboard.begin(), asset.blackboard.end(),
                           [&name](const BlackboardDef& def) { return def.name == name; });
    };

    // 親ごとの子を order 順に持つ。BT の挙動は order で決まるため、木の形だけでは足りず、
    // 「どの枝が先に試されるか」を復元しないと中断も到達性も判定できない。
    std::unordered_map<int, std::vector<const BTNodeDef*>> childrenOf;
    for (const BTNodeDef& node : asset.nodes)
        if (node.parentId != 0) {
            childrenOf[node.parentId].push_back(&node);
        }
    for (auto& entry : childrenOf) {
        std::sort(entry.second.begin(), entry.second.end(),
                  [](const BTNodeDef* a, const BTNodeDef* b) { return a->order < b->order; });
    }
    const auto displayName = [](const BTNodeDef& node) {
        return node.name.empty() ? std::string(BTNodeTypeName(node.type)) : node.name;
    };

    // 「この枝を守っている条件」を返す。枝そのものが条件のことも、
    // Sequence(条件, 行動...) の先頭が条件のこともある。無ければ nullptr。
    const auto guardConditionOf = [&childrenOf](const BTNodeDef& branch) -> const BTNodeDef* {
        const auto isGuard = [](const BTNodeDef& node) {
            return BTNodeIsPureCondition(node.type)
                || node.type == BTNodeType::BlackboardCondition;
        };
        if (isGuard(branch)) {
            return &branch;
        }
        if (branch.type != BTNodeType::Sequence) {
            return nullptr;
        }
        const auto found = childrenOf.find(branch.id);
        if (found == childrenOf.end() || found->second.empty()) {
            return nullptr;
        }
        const BTNodeDef* first = found->second.front();
        return isGuard(*first) ? first : nullptr;
    };

    // その子が「後続の兄弟へ制御を渡さない」種別か。
    // Sequence では Running を返し続ける子、Selector では必ず Success する子が該当する。
    const auto blocksFollowingSiblings = [](const BTNodeDef& parent, const BTNodeDef& child) {
        if (parent.type == BTNodeType::Sequence || parent.type == BTNodeType::Selector) {
            if (child.type == BTNodeType::AlwaysRunning) {
                return true;
            }
            // 無限 Repeat は Failure でも抜けない設定のときだけ永久に Running。
            if (child.type == BTNodeType::Repeat && child.repeatCount == 0
                && !child.repeatUntilFailure) {
                return true;
            }
        }
        if (parent.type == BTNodeType::Selector) {
            // Selector は最初に Success した子で打ち切る。
            if (child.type == BTNodeType::AlwaysSucceed || child.type == BTNodeType::Succeeder) {
                return true;
            }
        }
        return false;
    };

    for (const BTNodeDef& node : asset.nodes) {
        const auto it = childCount.find(node.id);
        const int actual = it == childCount.end() ? 0 : it->second;

        if (BTNodeIsComposite(node.type) && actual == 0) {
            warnings.push_back({ node.id, "empty-composite",
                std::string(BTNodeTypeName(node.type)) + " has no children (it always fails)." });
        }
        if (BTNodeIsDecorator(node.type) && actual == 0) {
            warnings.push_back({ node.id, "empty-decorator",
                std::string(BTNodeTypeName(node.type)) + " has no children." });
        }
        if (!hasKey(node.keyName)) {
            warnings.push_back({ node.id, "unresolved-key",
                "Blackboard key \"" + node.keyName + "\" is not defined." });
        }
        if (!hasKey(node.moveTargetKey)) {
            warnings.push_back({ node.id, "unresolved-key",
                "Blackboard key \"" + node.moveTargetKey + "\" is not defined." });
        }
        if (node.type == BTNodeType::Cooldown && node.duration <= 0.0f) {
            warnings.push_back({ node.id, "zero-cooldown",
                "Cooldown duration is 0 (it does not work as a cooldown)." });
        }
        if (node.type == BTNodeType::RandomSelector && !node.childWeights.empty()) {
            const float total = std::accumulate(node.childWeights.begin(),
                                                node.childWeights.end(), 0.0f);
            if (total <= 0.0f) {
                warnings.push_back({ node.id, "zero-weights",
                    "Random Selector total weight is 0 (no child is chosen)." });
            }
        }
        if (node.type == BTNodeType::RunScript && node.scriptMethod.empty()) {
            warnings.push_back({ node.id, "empty-script-method",
                "Run Script method name is empty." });
        }
        if (node.type == BTNodeType::PlayAnimation && node.animatorTrigger.empty()) {
            warnings.push_back({ node.id, "empty-animator-trigger",
                "Play Animation trigger name is empty (nothing is sent to the Animator)." });
        }
        if (node.type == BTNodeType::PlayAudio && node.soundPath.empty()) {
            warnings.push_back({ node.id, "empty-sound-path",
                "Play Audio soundPath is empty (no sound is played)." });
        }
        // Wait は 0 秒だと 1 tick で Success する。「待つ」意図が消えているのに
        // 木としては成立するので、実行しても待たない理由が最後まで判らない。
        if (node.type == BTNodeType::Wait && node.duration <= 0.0f && node.durationRandom <= 0.0f) {
            warnings.push_back({ node.id, "zero-duration-wait",
                "Wait duration is 0 (it does not wait)." });
        }
        // キーを引く種別で keyName が空 = 参照先が無い。unresolved-key (綴り違い) と
        // 区別して出す。直し方が違う (片方は改名、片方は設定) ため。
        const bool needsKey = node.type == BTNodeType::BlackboardCondition
                           || node.type == BTNodeType::BlackboardCompare
                           || node.type == BTNodeType::SetBlackboard;
        if (needsKey && node.keyName.empty()) {
            warnings.push_back({ node.id, "missing-key",
                std::string(BTNodeTypeName(node.type)) + " has an empty keyName "
                "(there is no Blackboard key to refer to)." });
        }

        // 優先度に依存する検査
        const auto children = childrenOf.find(node.id);
        if (children == childrenOf.end()) {
            continue;
        }
        const std::vector<const BTNodeDef*>& list = children->second;

        // 最も重要な検査。Selector の高優先枝を守る条件に lowerPriority 中断が無いと、
        // 「巡回中にプレイヤーを発見しても、現在のウェイポイントに着くまで反応しない」
        // という BT を採用する意味の大半を失った木になる。木の形は正しいので、
        // 実行して観察する以外に気づく手段が無い類の壊れ方。
        if (node.type == BTNodeType::Selector) {
            for (std::size_t index = 0; index + 1 < list.size(); ++index) {
                const BTNodeDef* guard = guardConditionOf(*list[index]);
                if (guard == nullptr) {
                    continue;
                }
                if (guard->abortMode == AbortMode::LowerPriority
                    || guard->abortMode == AbortMode::Both) {
                    continue;
                }
                warnings.push_back({ guard->id, "no-lower-priority-abort",
                    "\"" + displayName(*guard) + "\" guards Selector \"" + displayName(node)
                    + "\" high-priority branch (order " + std::to_string(list[index]->order)
                    + "), but its abortMode is not lowerPriority "
                      "(it cannot interrupt while a lower branch is Running, so it does not react even when the condition becomes true)." });
            }
        }
        // 後続の兄弟へ制御が渡らない子。木には見えているのに絶対に実行されない枝は、
        // 「書いたのに効かない」形でしか現れず、木を読んでも気づけない。
        for (std::size_t index = 0; index + 1 < list.size(); ++index) {
            if (!blocksFollowingSiblings(node, *list[index])) {
                continue;
            }
            warnings.push_back({ list[index]->id, "unreachable-sibling",
                "\"" + displayName(*list[index]) + "\" is followed by "
                + std::to_string(list.size() - index - 1)
                + " branches that never run ("
                + (node.type == BTNodeType::Selector
                       ? "Selector stops at the first child that succeeds"
                       : "Sequence does not advance while this child stays Running")
                + ")" });
        }
    }

    return warnings;
}

} // namespace fbzz::ai
