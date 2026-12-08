/// @file    NodeOperators.cpp
/// @brief   GameObject そのものを対象にする Operator (リネーム・生成)。
/// @author  Hasegawa Jin
/// @date    2026-08-22
/// @note Hierarchy・メニュー・AI は同じ Operator を呼び、生成と Undo は ObjectCreation.hpp に集約する。
/// @see Docs/design/editor-operator-model.md
#include "../Scene/SceneEditInternal.hpp"

#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Scene/Objects/ObjectCreation.hpp>
#include <Editor/Scene/Objects/ObjectPresets.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Util/Types/Uuid.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::editor {

void RegisterPlacementOperators(OperatorRegistry& registry);

namespace {

scene::GameObject* ResolveNode(const OpContext& c, const std::string& nodeId)
{
    if (c.ctx.activeScene == nullptr) {
        return nullptr;
    }
    if (nodeId.empty()) {
        return c.ctx.GetSelectedGO();
    }
    return c.ctx.activeScene->FindByGuid(nodeId);
}

} // namespace

void RegisterNodeRenameOperator(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id        = "node.rename";
    op.label     = "Rename Node";
    op.category  = "Edit";
    op.desc      = "GameObject の名前を変更する。node を省略すると選択中のものが対象。"
                   "Hierarchy のインライン編集と同じ実体を通る。";
    op.kind      = OpKind::Mutation;
    op.undoLabel = "Rename GameObject";
    op.deferredApply = true;

    OpParam nodeParam;
    nodeParam.name     = "node";
    nodeParam.type     = OpParamType::NodeId;
    nodeParam.desc     = "対象の GameObject。省略すると選択中のもの";
    nodeParam.required = false;

    OpParam nameParam;
    nameParam.name = "name";
    nameParam.type = OpParamType::String;
    nameParam.desc = "新しい名前 (空は不可)";
    op.params = { nodeParam, nameParam };

    // 名前が同じかは exec で見る。引数なしのメニュー問い合わせで常に無効化されないため。
    op.poll = [](const OpContext& c, const OpArgs& args) {
        return ResolveNode(c, args.GetString("node")) != nullptr;
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::GameObject* go = ResolveNode(c, args.GetString("node"));
        if (go == nullptr) {
            return OpResult::Err("NO_NODE", "対象の GameObject が見つかりません");
        }

        const std::string newName = args.GetString("name");
        if (newName.empty()) {
            return OpResult::Err("BAD_ARG", "name が空です");
        }

        // 適用は呼び出し側 (レジストリの Invoke か AI バスの UndoStack::Execute) が行う。
        // 履歴の名前だけ、AI 経由の編集を editor.undoHistory で見分けられるよう変える。
        const char* label = c.source == OpInvocationSource::AUTOMATION ? "AI: Rename Node" : "Rename GameObject";
        OpResult result;
        result.command = MakeRenameNodeCommand(c.ctx, go->GetID(), newName, label, false);
        result.commandApplied = false;
        if (!result.command) {
            result.noChange = true;
            result.message  = "名前は変わりませんでした";
        }
        return result;
    };

    registry.Register(std::move(op));
}

namespace {

int ReorderDestination(const scene::Scene& scene, const scene::GameObject& node, std::string_view direction)
{
    int index;
    int count;
    if (const auto* parent = node.GetParent()) {
        index = node.GetSiblingIndex();
        count = parent->GetChildCount();
    } else {
        const auto roots = scene.GetRootGameObjects();
        const auto found = std::find(roots.begin(), roots.end(), &node);
        if (found == roots.end()) {
            return -1;
        }
        index = static_cast<int>(found - roots.begin());
        count = static_cast<int>(roots.size());
    }
    if (direction == "up" && index > 0) {
        return index - 1;
    }
    if (direction == "down" && index + 1 < count) {
        return index + 1;
    }
    if (direction == "first" && index > 0) {
        return 0;
    }
    if (direction == "last" && index + 1 < count) {
        return count - 1;
    }
    return -1;
}

void RegisterHierarchyNodeOperators(OperatorRegistry& registry)
{
    EditorOperator reorder;
    reorder.id = "node.reorder";
    reorder.label = "Reorder GameObject";
    reorder.category = "Hierarchy";
    reorder.desc = "親を保ったまま同じ階層内で並べ替える。ルートは他のルートとの順序を使う。";
    reorder.kind = OpKind::Mutation;
    reorder.undoLabel = "Reorder GameObject";
    reorder.params = {
        {"node", OpParamType::NodeId, "GameObject to reorder", true, {}},
        {"direction", OpParamType::String, "Direction within the sibling list", true, {}}
    };
    reorder.params.back().enumValues = {"up", "down", "first", "last"};
    reorder.poll = [](const OpContext& context, const OpArgs& args) {
        const auto* node = ResolveNode(context, args.GetString("node"));
        return node && ReorderDestination(*context.ctx.activeScene, *node, args.GetString("direction")) >= 0;
    };
    reorder.exec = [](OpContext& context, const OpArgs& args) {
        auto* node = ResolveNode(context, args.GetString("node"));
        const int destination = ReorderDestination(*context.ctx.activeScene, *node, args.GetString("direction"));
        OpResult result;
        result.command = MakeSceneEditCommand(context.ctx, "Reorder GameObject", [node, destination] {
            node->SetSiblingIndex(destination);
        });
        return result;
    };
    registry.Register(std::move(reorder));

    EditorOperator group;
    group.id = "node.group_selection";
    group.label = "Group Selection";
    group.category = "Hierarchy";
    group.desc = "選択したオブジェクトを新しい Group の子にする。選択内の親子関係は維持する。";
    group.kind = OpKind::Mutation;
    group.undoLabel = "Group Selection";
    group.poll = [](const OpContext& context, const OpArgs&) {
        return context.ctx.activeScene && context.ctx.selectedEntities.size() > 1;
    };
    group.exec = [](OpContext& context, const OpArgs&) {
        auto& world = *context.ctx.activeScene;
        const auto roots = CollectHierarchyRoots(world, context.ctx.selectedEntities);
        if (roots.empty() || !world.CanCreateGameObjects(1)) {
            return OpResult::Err("GROUP_UNAVAILABLE", "選択したオブジェクトのグループを作成できません。");
        }
        const auto* commonParent = world.GetGameObject(roots.front())->GetParent();
        for (const auto root : roots) {
            if (world.GetGameObject(root)->GetParent() == commonParent) {
                continue;
            }
            commonParent = nullptr;
            break;
        }
        const auto parentId = commonParent ? commonParent->GetID() : scene::EntityID{};
        OpResult result;
        result.command = MakeSceneEditCommand(context.ctx, "Group Selection", [&] {
            auto* created = world.TryCreateGameObject("Group");
            if (!created) {
                return;
            }
            if (auto* parent = world.GetGameObject(parentId)) {
                created->SetParent(parent);
            }
            for (const auto root : roots)
                if (auto* child = world.GetGameObject(root)) {
                    child->SetParent(created);
                }
            SelectEntity(context.ctx, created->GetID(), SelectionReveal::Skip);
        });
        return result;
    };
    registry.Register(std::move(group));
}

/// @brief 生成系 Operator に共通の引数 (parent / name / position / placeInView)。
std::vector<OpParam> CreateCommonParams()
{
    OpParam parent;
    parent.name     = "parent";
    parent.type     = OpParamType::NodeId;
    parent.desc     = "親の GameObject。省略するとルート。Prefab インスタンスの下へ足した子は override として追跡されない";
    parent.required = false;

    OpParam name;
    name.name     = "name";
    name.type     = OpParamType::String;
    name.desc     = "名前。省略すると既定名を兄弟の中で一意化する (\"Cube (1)\")";
    name.required = false;

    OpParam position;
    position.name     = "position";
    position.type     = OpParamType::Vec3;
    position.desc     = "ローカル座標。省略時、子は親の原点、ルートは placeInView に従う";
    position.required = false;

    OpParam placeInView;
    placeInView.name         = "placeInView";
    placeInView.type         = OpParamType::Bool;
    placeInView.desc         = "ルートに置くとき Scene View の注視点へ置く (既定 true)。false なら原点基準";
    placeInView.required     = false;
    placeInView.defaultValue = true;

    return { parent, name, position, placeInView };
}

CreateObjectRequest ReadCreateRequest(const OpArgs& args, CreateObjectSource source, std::string key)
{
    CreateObjectRequest request;
    request.source      = source;
    request.key         = std::move(key);
    request.parentGuid  = args.GetString("parent");
    request.name        = args.GetString("name");
    request.hasPosition = args.Has("position");
    request.position    = args.GetVec3("position");
    request.placeInView = args.GetBool("placeInView", true);
    return request;
}

/// @note 生成物の種類の誤りも親の不在も exec で診断し、poll の NOT_AVAILABLE による原因の隠蔽を避ける。
bool PollCreate(const OpContext& c, const OpArgs&)
{
    return c.ctx.activeScene != nullptr;
}

OpResult ExecCreate(OpContext& c, const CreateObjectRequest& request)
{
    std::string code;
    std::string message;
    if (!ValidateCreateObjectRequest(c.ctx, request, code, message)) {
        return OpResult::Err(std::move(code), std::move(message));
    }

    auto createdIds = std::make_shared<std::vector<std::string>>();
    OpResult result;
    result.command = MakeCreateObjectCommand(
        c.ctx, request, CreateObjectLabel(request), true,
        [createdIds](const std::vector<std::string>& ids) { *createdIds = ids; });
    if (!result.command) {
        return OpResult::Err("CREATE_FAILED", "生成に失敗しました: " + request.key);
    }

    OpData ids = OpData::MakeArray();
    for (const std::string& id : *createdIds) {
        ids.Push(id);
    }
    if (!createdIds->empty()) {
        result.data.Set("id", createdIds->front());
    }
    result.data.Set("ids", std::move(ids));

    const scene::GameObject* parent = request.parentGuid.empty()
        ? nullptr : c.ctx.activeScene->FindByGuid(request.parentGuid);
    if (IsInsidePrefabInstance(parent)) {
        result.message = PrefabInstanceChildWarning();
    }
    return result;
}

/// @brief 適用前の command を返す生成。AI バスの transaction・dryRun を受けるため、先頭のルートの instanceId を適用前に決めて data["createdId"] に載せる。
/// @note 履歴名は自動実行 (AI) のときだけ "AI: " を付ける。GameObject を作らないプリセット (シーン設定だけ変える) は id を返さない。
OpResult ExecCreateDeferred(OpContext& c, CreateObjectRequest request)
{
    std::string code;
    std::string message;
    if (!ValidateCreateObjectRequest(c.ctx, request, code, message)) {
        return OpResult::Err(std::move(code), std::move(message));
    }

    const ObjectPreset* preset = request.source == CreateObjectSource::Preset ? FindObjectPreset(request.key) : nullptr;
    const bool createsObject = preset == nullptr || preset->entityCount != 0;
    if (createsObject) {
        request.reservedPrimaryGuid = util::GenerateUUID();
    }

    OpResult result = scene_edit::Deferred(MakeCreateObjectCommand(
        c.ctx, request, scene_edit::HistoryLabel(c, CreateObjectLabel(request)), false));
    if (!result.command) {
        return OpResult::Err("CREATE_FAILED", "生成に失敗しました: " + request.key);
    }
    if (createsObject) {
        OpData ids = OpData::MakeArray();
        ids.Push(request.reservedPrimaryGuid);
        result.data.Set("id", request.reservedPrimaryGuid);
        result.data.Set("ids", std::move(ids));
        result.data.Set("createdId", request.reservedPrimaryGuid);
    }

    // 適用前に分かる情報 (どのプリセットか・Prefab インスタンスの下への注意) を応答の detail にする。
    OpData detail = OpData::MakeObject();
    if (preset != nullptr) {
        detail.Set("preset", std::string(preset->id));
        detail.Set("label", std::string(preset->label));
        detail.Set("contents", std::string(preset->description));
    }
    const scene::GameObject* parent = request.parentGuid.empty()
        ? nullptr : c.ctx.activeScene->FindByGuid(request.parentGuid);
    if (IsInsidePrefabInstance(parent)) {
        detail.Set("warning", std::string(PrefabInstanceChildWarning()));
        result.message = PrefabInstanceChildWarning();
    }
    if (!detail.AsObject().empty()) {
        result.data.Set("detail", std::move(detail));
    }
    return result;
}

EditorOperator MakeCreateOperatorBase(const char* id, const char* label, const char* desc)
{
    EditorOperator op;
    op.id        = id;
    op.label     = label;
    op.category  = "GameObject";
    op.desc      = desc;
    op.caution   = PrefabInstanceChildWarning();
    op.kind      = OpKind::Mutation;
    op.undoLabel = "Create <name>";
    op.poll      = &PollCreate;
    return op;
}

void RegisterCreateOperators(OperatorRegistry& registry)
{
    {
        EditorOperator op = MakeCreateOperatorBase(
            "node.create_empty", "Create Empty",
            "コンポーネントを持たない GameObject を作って選択する (プリセット empty と同じ実体)。");
        op.undoLabel = "Create Empty";
        op.deferredApply = true;
        op.params    = CreateCommonParams();
        op.exec = [](OpContext& c, const OpArgs& args) {
            return ExecCreateDeferred(c, ReadCreateRequest(args, CreateObjectSource::Preset, "empty"));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeCreateOperatorBase(
            "node.create_preset", "Create From Preset",
            "Create メニューのプリセット (preset.catalog) から GameObject を作って選択する。");
        OpParam preset;
        preset.name = "preset";
        preset.type = OpParamType::String;
        // 未知の id は enum 検証ではなく生成の検証 (UNKNOWN_PRESET) で診断し、AI バスの応答コードを保つ。
        preset.desc = "プリセット id (\"3d.cube\" 等。preset.catalog で一覧)";
        op.params = { preset };
        for (OpParam& common : CreateCommonParams()) {
            op.params.push_back(std::move(common));
        }
        op.deferredApply = true;
        op.exec = [](OpContext& c, const OpArgs& args) {
            return ExecCreateDeferred(c, ReadCreateRequest(args, CreateObjectSource::Preset, args.GetString("preset")));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeCreateOperatorBase(
            "prefab.instantiate", "Instantiate Prefab",
            ".prefab / .vfx をシーンへ実体化して選択する。");
        OpParam path;
        path.name = "path";
        path.type = OpParamType::String;
        path.desc = ".prefab / .vfx のパス (projectRoot 相対か絶対)";
        op.params = { path };
        for (OpParam& common : CreateCommonParams()) {
            op.params.push_back(std::move(common));
        }
        op.exec = [](OpContext& c, const OpArgs& args) {
            return ExecCreate(c, ReadCreateRequest(args, CreateObjectSource::Prefab, args.GetString("path")));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op = MakeCreateOperatorBase(
            "node.create_script_object", "Create Script Object",
            "スクリプトと、それが FBZZ_REQUIRE_COMPONENT で要求するコンポーネント一式を持つ GameObject を作る。");
        OpParam script;
        script.name = "script";
        script.type = OpParamType::String;
        script.desc = "完全クラス名または一意な短いクラス名 (\"EnemyComponent\" 等)";
        op.params = { script };
        for (OpParam& common : CreateCommonParams()) {
            op.params.push_back(std::move(common));
        }
        op.exec = [](OpContext& c, const OpArgs& args) {
            const std::string requestedType = args.GetString("script");
            std::string typeKey;
            if (!scene::ScriptFactory::ResolveTypeName(requestedType, typeKey)) {
                return OpResult::Err("TYPE_NOT_FOUND_OR_AMBIGUOUS", "スクリプト型が未登録または曖昧です。完全クラス名を指定してください: " + requestedType);
            }
            return ExecCreate(c, ReadCreateRequest(args, CreateObjectSource::Script, typeKey));
        };
        registry.Register(std::move(op));
    }
}

} // namespace

void RegisterNodeOperators(OperatorRegistry& registry)
{
    RegisterPlacementOperators(registry);
    RegisterNodeRenameOperator(registry);
    RegisterNodePropertyOperators(registry);
    RegisterCreateOperators(registry);
    RegisterHierarchyNodeOperators(registry);
    RegisterNodeEditOperators(registry);
    RegisterPrefabEditOperators(registry);
}

} // namespace fbzz::editor
