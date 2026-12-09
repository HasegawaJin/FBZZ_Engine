/// @file    ComponentEditOperators.cpp
/// @brief   コンポーネントの追加・削除・反射フィールド設定の Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの component.add / component.remove / component.set が持っていた編集の実体をここへ寄せた。Inspector の Add Component / Remove と同じ既定値・依存規則を通す。
/// @note どれも適用前の command を返す (deferredApply)。
/// @see Docs/design/editor-operator-model.md
#include "SceneEditInternal.hpp"
#include "ComponentReflection.hpp"

#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Inspector/Authoring/ComponentDefaults.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

using scene::GameObject;
using scene_edit::DirtyNotifier;
using scene_edit::NodeNotFound;
using scene_edit::NoScene;
using scene_edit::Param;

void RegisterComponentAdd(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("component.add", "Add Component", "Component",
        "Adds a component to a GameObject by name. Attached with the same defaults and dependencies as Add Component in the Inspector.", "Add Component");
    op.params = {
        Param("node", OpParamType::NodeId, "Target GameObject", true),
        Param("comp", OpParamType::String, "Registered component name (serializedName)", true),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        const std::string comp = args.GetString("comp");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        const component_reflection::TypeState state = component_reflection::Inspect(*go, comp);
        if (!state.known) {
            return OpResult::Err("UNKNOWN_COMPONENT", "Unknown component: " + comp);
        }
        if (!state.addable) {
            return OpResult::Err("NOT_ADDABLE", "Component that cannot be added: " + comp);
        }

        // Undo は依存も含めて増えた型だけを外す (元から在ったものは消さない)。
        auto added = std::make_shared<std::vector<std::string>>();
        const auto markDirty = DirtyNotifier(c.ctx);
        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Add Component"),
            [scene, id, comp, added, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                if (!g) {
                    return;
                }
                *added = AddRegisteredComponentByNameTracked(*g, comp);
                markDirty();
            },
            [scene, id, added, markDirty]() {
                if (GameObject* g = scene->FindByGuid(id))
                    for (auto it = added->rbegin(); it != added->rend(); ++it) {
                        component_reflection::RemoveByName(*g, *it);
                    }
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

void RegisterComponentRemove(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("component.remove", "Remove Component", "Component",
        "Removes a component from a GameObject by name. Follows the same dependency rules as Remove in the Inspector, so types required by others cannot be removed.", "Remove Component");
    op.params = {
        Param("node", OpParamType::NodeId, "Target GameObject", true),
        Param("comp", OpParamType::String, "Registered component name (serializedName)", true),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        const std::string comp = args.GetString("comp");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        const component_reflection::TypeState state = component_reflection::Inspect(*go, comp);
        if (!state.known) {
            return OpResult::Err("UNKNOWN_COMPONENT", "Unknown component: " + comp);
        }
        if (!state.present) {
            return OpResult::Err("NOT_PRESENT", "That component is not attached: " + comp);
        }

        // Inspector の Remove と同じ依存規則で止める。AI 経路だけ壊れた組み合わせを作れないようにする。
        std::string blocker;
        scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
            if (std::string_view(Reg::serializedName) == comp) {
                blocker = FindComponentRemovalBlocker(*go, typeid(T));
            }
        });
        if (!blocker.empty()) {
            return OpResult::Err("REQUIRED_BY", comp + " cannot be removed because " + blocker + " requires it");
        }

        // Undo 用に単一エントリのスナップショットを作る (Restore で再構築する)。
        ai::JsonValue entry = ai::JsonValue::MakeObject();
        entry.Set("type", ai::JsonValue(comp));
        if (auto fields = component_reflection::ReadFields(*go, comp)) {
            entry.Set("fields", *fields);
        }
        auto snapshot = std::make_shared<ai::JsonValue>(ai::JsonValue::MakeArray());
        snapshot->Push(std::move(entry));
        const auto markDirty = DirtyNotifier(c.ctx);

        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Remove Component"),
            [scene, id, comp, markDirty]() {
                if (GameObject* g = scene->FindByGuid(id)) {
                    component_reflection::RemoveByName(*g, comp);
                }
                markDirty();
            },
            [scene, id, snapshot, markDirty]() {
                if (GameObject* g = scene->FindByGuid(id)) {
                    component_reflection::Restore(*g, *snapshot);
                }
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

void RegisterComponentSetField(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("component.set_field", "Set Component Field", "Component",
        "Sets one reflected field of a component. The value type must be in the same broad category as the current value (number, boolean, string, array, object).",
        "Set Component Field");
    op.params = {
        Param("node", OpParamType::NodeId, "Target GameObject", true),
        Param("comp", OpParamType::String, "Registered component name (serializedName)", true),
        Param("field", OpParamType::String, "Reflected field name", true),
        Param("value", OpParamType::Data, "Value to write (JSON value, required; BAD_ARG if missing)", false),
    };

    op.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        scene::Scene* scene = c.ctx.activeScene;
        if (scene == nullptr) {
            return NoScene();
        }
        const std::string id = args.GetString("node");
        const std::string comp = args.GetString("comp");
        const std::string field = args.GetString("field");
        const OpData* valueData = args.GetData("value");
        GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return NodeNotFound(id);
        }
        if (field.empty() || valueData == nullptr) {
            return OpResult::Err("BAD_ARG", "field / value is required");
        }
        const component_reflection::TypeState state = component_reflection::Inspect(*go, comp);
        if (!state.known) {
            return OpResult::Err("UNKNOWN_COMPONENT", "Unknown component: " + comp);
        }
        if (!state.present) {
            return OpResult::Err("NOT_PRESENT", "That component is not attached: " + comp);
        }
        if (!state.reflectable) {
            return OpResult::Err("NOT_REFLECTABLE", "Component that cannot be reflected: " + comp);
        }

        const ai::JsonValue newValue = ai::OpDataToJson(*valueData);
        auto oldFields = component_reflection::ReadFields(*go, comp);
        const ai::JsonValue* oldValue = oldFields ? oldFields->Find(field) : nullptr;
        if (oldValue == nullptr) {
            return OpResult::Err("UNKNOWN_FIELD", "Unknown field: " + field);
        }
        if (!component_reflection::SameJsonCategory(*oldValue, newValue)) {
            return OpResult::Err("TYPE_MISMATCH", "field '" + field + "' has a mismatched type");
        }
        // Sprite 参照は解決できないと静かにアトラス全面になる。書き込む前にここで検証する。
        if (newValue.IsString() && component_reflection::IsUnresolvedSpriteReference(newValue.AsString())) {
            return OpResult::Err("SPRITE_NOT_FOUND",
                "This Sprite reference cannot be resolved: " + newValue.AsString()
                + " (check the ID / name with sprite_list)");
        }

        auto newVal = std::make_shared<ai::JsonValue>(newValue);
        auto oldVal = std::make_shared<ai::JsonValue>(*oldValue);
        const auto markDirty = DirtyNotifier(c.ctx);
        return DeferredResult(std::make_unique<LambdaCommand>(HistoryLabel(c, "Set Component Field"),
            [scene, id, comp, field, newVal, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                if (!g) {
                    return;
                }
                std::string ignored;
                component_reflection::WriteField(*g, comp, field, *newVal, ignored);
                markDirty();
            },
            [scene, id, comp, field, oldVal, markDirty]() {
                GameObject* g = scene->FindByGuid(id);
                if (!g) {
                    return;
                }
                std::string ignored;
                component_reflection::WriteField(*g, comp, field, *oldVal, ignored);
                markDirty();
            }));
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterComponentEditOperators(OperatorRegistry& registry)
{
    RegisterComponentAdd(registry);
    RegisterComponentRemove(registry);
    RegisterComponentSetField(registry);
}

} // namespace fbzz::editor
