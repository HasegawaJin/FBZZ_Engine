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
    op.desc      = "Renames a GameObject. If node is omitted, the selection is the target."
                   "Goes through the same entity as inline editing in the Hierarchy.";
    op.kind      = OpKind::Mutation;
    op.undoLabel = "Rename GameObject";
    op.deferredApply = true;

    OpParam nodeParam;
    nodeParam.name     = "node";
    nodeParam.type     = OpParamType::NodeId;
    nodeParam.desc     = "The target GameObject. If omitted, the selection.";
    nodeParam.required = false;

    OpParam nameParam;
    nameParam.name = "name";
    nameParam.type = OpParamType::String;
    nameParam.desc = "The new name (must not be empty).";
    op.params = { nodeParam, nameParam };

    // 名前が同じかは exec で見る。引数なしのメニュー問い合わせで常に無効化されないため。
    op.poll = [](const OpContext& c, const OpArgs& args) {
        return ResolveNode(c, args.GetString("node")) != nullptr;
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::GameObject* go = ResolveNode(c, args.GetString("node"));
        if (go == nullptr) {
            return OpResult::Err("NO_NODE", "The target GameObject was not found.");
        }

        const std::string newName = args.GetString("name");
        if (newName.empty()) {
            return OpResult::Err("BAD_ARG", "name is empty.");
        }

        // 適用は呼び出し側 (レジストリの Invoke か AI バスの UndoStack::Execute) が行う。
        // 履歴の名前だけ、AI 経由の編集を editor.undoHistory で見分けられるよう変える。
        const char* label = c.source == OpInvocationSource::AUTOMATION ? "AI: Rename Node" : "Rename GameObject";
        OpResult result;
        result.command = MakeRenameNodeCommand(c.ctx, go->GetID(), newName, label, false);
        result.commandApplied = false;
        if (!result.command) {
            result.noChange = true;
            result.message  = "The name did not change.";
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
    reorder.desc = "Reorders within the same hierarchy level while keeping the parent. A root uses the order among other roots.";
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
    group.desc = "Makes the selected objects children of a new Group. Parent-child relations within the selection are kept.";
    group.kind = OpKind::Mutation;
    group.undoLabel = "Group Selection";
    group.poll = [](const OpContext& context, const OpArgs&) {
        return context.ctx.activeScene && context.ctx.selectedEntities.size() > 1;
    };
    group.exec = [](OpContext& context, const OpArgs&) {
        auto& world = *context.ctx.activeScene;
        const auto roots = CollectHierarchyRoots(world, context.ctx.selectedEntities);
        if (roots.empty() || !world.CanCreateGameObjects(1)) {
            return OpResult::Err("GROUP_UNAVAILABLE", "Cannot create a group of the selected objects.");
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
    parent.desc     = "Parent GameObject. If omitted, the root. Children added under a Prefab instance are not tracked as overrides.";
    parent.required = false;

    OpParam name;
    name.name     = "name";
    name.type     = OpParamType::String;
    name.desc     = "Name. If omitted, the default name is made unique among siblings (\"Cube (1)\").";
    name.required = false;

    OpParam position;
    position.name     = "position";
    position.type     = OpParamType::Vec3;
    position.desc     = "Local coordinates. If omitted, a child goes to the parent's origin and a root follows placeInView.";
    position.required = false;

    OpParam placeInView;
    placeInView.name         = "placeInView";
    placeInView.type         = OpParamType::Bool;
    placeInView.desc         = "When placed at the root, places it at the Scene View focus point (default true). If false, relative to the origin.";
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
        return OpResult::Err("CREATE_FAILED", "Creation failed: " + request.key);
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

    OpResult result = DeferredResult(MakeCreateObjectCommand(
        c.ctx, request, HistoryLabel(c, CreateObjectLabel(request)), false));
    if (!result.command) {
        return OpResult::Err("CREATE_FAILED", "Creation failed: " + request.key);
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
            "Creates and selects a GameObject with no components (same entity as the empty preset).");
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
            "Creates and selects a GameObject from a preset of the Create menu (preset.catalog).");
        OpParam preset;
        preset.name = "preset";
        preset.type = OpParamType::String;
        // 未知の id は enum 検証ではなく生成の検証 (UNKNOWN_PRESET) で診断し、AI バスの応答コードを保つ。
        preset.desc = "Preset id (e.g. \"3d.cube\"; list them with preset.catalog)";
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
            "Instantiates a .prefab / .vfx into the scene and selects it.");
        OpParam path;
        path.name = "path";
        path.type = OpParamType::String;
        path.desc = "Path of the .prefab / .vfx (relative to projectRoot, or absolute)";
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
            "Creates a GameObject with a script and the set of components it requires through FBZZ_REQUIRE_COMPONENT.");
        OpParam script;
        script.name = "script";
        script.type = OpParamType::String;
        script.desc = "Full class name or a unique short class name (e.g. \"EnemyComponent\")";
        op.params = { script };
        for (OpParam& common : CreateCommonParams()) {
            op.params.push_back(std::move(common));
        }
        op.exec = [](OpContext& c, const OpArgs& args) {
            const std::string requestedType = args.GetString("script");
            std::string typeKey;
            if (!scene::ScriptFactory::ResolveTypeName(requestedType, typeKey)) {
                return OpResult::Err("TYPE_NOT_FOUND_OR_AMBIGUOUS", "The script type is unregistered or ambiguous. Specify the full class name: " + requestedType);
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
