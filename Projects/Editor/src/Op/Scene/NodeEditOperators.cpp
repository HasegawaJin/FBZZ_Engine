/// @file    NodeEditOperators.cpp
/// @brief   GameObject の削除・複製・親子付け替えと Transform 設定の Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの node.delete / node.duplicate / node.reparent / transform.set が持っていた編集の実体をここへ寄せた。バスは引数を写して呼ぶだけ。
/// @note どれも適用前の command を返す (deferredApply)。複製は作る GameObject の instanceId を適用前に決めて data["createdId"] へ載せる。
/// @see Docs/design/editor-operator-model.md
#include "SceneEditInternal.hpp"
#include "ComponentReflection.hpp"

#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/Scalar/MathUtils.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

using scene::EntityID;
using scene::GameObject;
using scene_edit::DirtyNotifier;
using scene_edit::NodeNotFound;
using scene_edit::NoScene;
using scene_edit::Param;

void RegisterNodeDelete(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("node.delete", "Delete Node", "GameObject",
        "Deletes one GameObject. Undo restores the Transform, attributes and components of the single node, but not its child hierarchy.", "Delete Node");
    op.params = { Param("node", OpParamType::NodeId, "GameObject to delete", true) };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }

        // Undo は単一ノードの状態を撮って再生成する (子階層は対象外)。NodeId を保つので後続の参照は切れない。
        auto snapshot = std::make_shared<ai::JsonValue>(component_reflection::Snapshot(*go));
        auto name = std::make_shared<std::string>(go->name);
        auto tag = std::make_shared<std::string>(go->tag);
        const int  layer  = go->layer;
        const bool active = go->activeSelf();
        const math::Vector3    pos = go->transform.position;
        const math::Quaternion rot = go->transform.rotation;
        const math::Vector3    scl = go->transform.scale;
        GameObject* parent = go->GetParent();
        auto parentGuid = std::make_shared<std::string>(parent ? parent->instanceId : std::string{});
        const int sibling = go->GetSiblingIndex();
        const auto markDirty = DirtyNotifier(c.ctx);

        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Delete Node"),
            [scene, id, markDirty]() {
                if (GameObject* g = scene->FindByGuid(id)) {
                    scene->DestroyGameObject(g->GetID());
                }
                markDirty();
            },
            [scene, id, name, tag, layer, active, pos, rot, scl, parentGuid, sibling, snapshot, markDirty]() {
                GameObject* created = scene->TryCreateGameObject(*name);
                if (!created) {
                    return;
                }
                GameObject& restored = *created;
                restored.instanceId = id;
                restored.tag = *tag;
                restored.layer = layer;
                restored.transform.position = pos;
                restored.transform.rotation = rot;
                restored.transform.scale = scl;
                if (!parentGuid->empty()) {
                    if (GameObject* p = scene->FindByGuid(*parentGuid)) {
                        restored.SetParent(*p);
                    }
                }
                restored.SetSiblingIndex(sibling);
                component_reflection::Restore(restored, *snapshot);
                // active は SetParent 後に適用し、activeInHierarchy の再計算を正しく行う。
                restored.SetActive(active);
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

void RegisterNodeDuplicate(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("node.duplicate", "Duplicate Node", "GameObject",
        "Duplicates a GameObject with its children and selects it. When parent is omitted, it is placed under the same parent as the original.", "Duplicate Node");
    op.params = {
        Param("node", OpParamType::NodeId, "GameObject to duplicate", true),
        Param("parent", OpParamType::String, "instanceId of the destination parent. Defaults to the same parent as the original", false),
        Param("name", OpParamType::String, "Name of the duplicate. Defaults to the name inherited from the original", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string sourceId = args.GetString("node");
        const std::string requestedParentId = args.GetString("parent");
        const std::string requestedName = args.GetString("name");
        GameObject* source = scene->FindByGuid(sourceId);
        if (source == nullptr) {
            return NodeNotFound(sourceId);
        }
        if (!requestedParentId.empty()) {
            GameObject* requestedParent = scene->FindByGuid(requestedParentId);
            if (requestedParent == nullptr) {
                return OpResult::Err("NODE_NOT_FOUND", "parent was not found: " + requestedParentId);
            }
            // 元ノード配下へ複製すると、コピー中に生成物を再帰走査へ取り込み得るため禁止する。
            if (requestedParent == source || requestedParent->IsDescendantOf(*source)) {
                return OpResult::Err("BAD_DUPLICATE_PARENT", "The original node itself or its descendants cannot be the duplicate destination");
            }
        }

        // 複製の instanceId は適用前に決める。応答の id を適用前に返せ、Redo も同じ ID を名乗る。
        auto duplicateGuid = std::make_shared<std::string>(util::GenerateUUID());
        auto previousSelection = std::make_shared<std::vector<EntityID>>(c.ctx.selectedEntities);
        EditorContext* context = &c.ctx;
        const auto markDirty = DirtyNotifier(c.ctx);

        OpResult result = DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Duplicate Node"),
            [context, scene, sourceId, requestedParentId, requestedName, duplicateGuid, markDirty]() {
                GameObject* sourceObject = scene->FindByGuid(sourceId);
                if (sourceObject == nullptr) {
                    return;
                }
                EntityID parentId{};
                if (!requestedParentId.empty()) {
                    if (GameObject* parent = scene->FindByGuid(requestedParentId)) {
                        parentId = parent->GetID();
                    }
                } else if (GameObject* parent = sourceObject->GetParent()) {
                    parentId = parent->GetID();
                }

                const EntityID duplicateId = DuplicateHierarchyRecursive(*context, sourceObject->GetID(), parentId, true);
                GameObject* duplicate = scene->GetGameObject(duplicateId);
                if (duplicate == nullptr) {
                    return;
                }
                duplicate->instanceId = *duplicateGuid;
                if (!requestedName.empty()) {
                    duplicate->name = requestedName;
                }
                SelectEntity(*context, duplicateId);
                markDirty();
            },
            [context, scene, duplicateGuid, previousSelection, markDirty]() {
                if (GameObject* duplicate = scene->FindByGuid(*duplicateGuid)) {
                    scene->DestroyGameObject(duplicate->GetID());
                }
                SelectEntities(*context, *previousSelection, SelectionReveal::Skip);
                PruneSelection(*context);
                markDirty();
            }));
        result.data.Set("createdId", *duplicateGuid);
        return result;
    };
    registry.Register(std::move(op));
}

void RegisterNodeReparent(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("node.reparent", "Reparent Node", "GameObject",
        "Reparents a GameObject under another parent and places it at index among its siblings. It cannot be parented to itself or its descendants.", "Reparent Node");
    op.params = {
        Param("node", OpParamType::NodeId, "GameObject to reparent", true),
        Param("parent", OpParamType::String, "instanceId of the new parent", true),
        Param("index", OpParamType::Int, "Position among siblings. Defaults to 0", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        const std::string parent = args.GetString("parent");
        const int index = args.GetInt("index", 0);
        GameObject* go = scene->FindByGuid(id);
        GameObject* parentGo = scene->FindByGuid(parent);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        if (parentGo == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "parent was not found: " + parent);
        }
        if (go == parentGo || parentGo->IsDescendantOf(*go)) {
            return OpResult::Err("BAD_REPARENT", "This would create a circular parent-child relationship");
        }

        GameObject* oldParent = go->GetParent();
        auto oldParentGuid = std::make_shared<std::string>(oldParent ? oldParent->instanceId : std::string{});
        const int oldSibling = go->GetSiblingIndex();
        const auto markDirty = DirtyNotifier(c.ctx);

        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Reparent Node"),
            [scene, id, parent, index, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                GameObject* p = scene->FindByGuid(parent);
                if (g && p) {
                    g->SetParent(*p);
                    g->SetSiblingIndex(index);
                }
                markDirty();
            },
            [scene, id, oldParentGuid, oldSibling, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                if (!g) {
                    return;
                }
                if (oldParentGuid->empty()) {
                    g->ClearParent();
                } else if (GameObject* p = scene->FindByGuid(*oldParentGuid)) {
                    g->SetParent(*p);
                }
                g->SetSiblingIndex(oldSibling);
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

void RegisterTransformSet(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("transform.set", "Set Transform", "GameObject",
        "Sets the position, rotation and scale of a GameObject. Only the specified components are overwritten.", "Set Transform");
    op.params = {
        Param("node", OpParamType::NodeId, "Target GameObject", true),
        Param("pos", OpParamType::Vec3, "Local position", false),
        Param("rot", OpParamType::Vec3, "Local rotation. Euler angles [degrees] (same representation as the Inspector)", false),
        Param("scale", OpParamType::Vec3, "Local scale", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        const bool hasPos   = args.Has("pos");
        const bool hasRot   = args.Has("rot");
        const bool hasScale = args.Has("scale");
        if (!hasPos && !hasRot && !hasScale) {
            return OpResult::Err("BAD_ARG", "One of pos/rot/scale is required");
        }
        const math::Vector3 pos = args.GetVec3("pos");
        const math::Vector3 rotDeg = args.GetVec3("rot");
        const math::Vector3 scl = args.GetVec3("scale");

        const math::Vector3    oldPos = go->transform.position;
        const math::Quaternion oldRot = go->transform.rotation;
        const math::Vector3    oldScale = go->transform.scale;
        const math::Quaternion newRot = hasRot
            ? math::Quaternion::FromEuler({ math::ToRad(rotDeg.x), math::ToRad(rotDeg.y), math::ToRad(rotDeg.z) })
            : oldRot;
        const auto markDirty = DirtyNotifier(c.ctx);

        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Set Transform"),
            [scene, id, hasPos, hasRot, hasScale, pos, newRot, scl, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                if (!g) {
                    return;
                }
                if (hasPos) {
                    g->transform.position = pos;
                }
                if (hasRot) {
                    g->transform.rotation = newRot;
                }
                if (hasScale) {
                    g->transform.scale = scl;
                }
                markDirty();
            },
            [scene, id, hasPos, hasRot, hasScale, oldPos, oldRot, oldScale, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                if (!g) {
                    return;
                }
                if (hasPos) {
                    g->transform.position = oldPos;
                }
                if (hasRot) {
                    g->transform.rotation = oldRot;
                }
                if (hasScale) {
                    g->transform.scale = oldScale;
                }
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterNodeEditOperators(OperatorRegistry& registry)
{
    RegisterNodeDelete(registry);
    RegisterNodeDuplicate(registry);
    RegisterNodeReparent(registry);
    RegisterTransformSet(registry);
}

} // namespace fbzz::editor
