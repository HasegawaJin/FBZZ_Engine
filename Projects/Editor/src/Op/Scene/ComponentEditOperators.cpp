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
using scene_edit::Deferred;
using scene_edit::DirtyNotifier;
using scene_edit::HistoryLabel;
using scene_edit::NodeNotFound;
using scene_edit::NoScene;
using scene_edit::Param;

void RegisterComponentAdd(OperatorRegistry& registry)
{
    EditorOperator op = scene_edit::MakeMutationOperator("component.add", "Add Component", "Component",
        "GameObject へコンポーネントを名前で追加する。Inspector の Add Component と同じ既定値と依存で付ける。", "Add Component");
    op.params = {
        Param("node", OpParamType::NodeId, "対象の GameObject", true),
        Param("comp", OpParamType::String, "登録済みのコンポーネント名 (serializedName)", true),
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
            return OpResult::Err("UNKNOWN_COMPONENT", "未知のコンポーネント: " + comp);
        }
        if (!state.addable) {
            return OpResult::Err("NOT_ADDABLE", "追加できないコンポーネント: " + comp);
        }

        // Undo は依存も含めて増えた型だけを外す (元から在ったものは消さない)。
        auto added = std::make_shared<std::vector<std::string>>();
        const auto markDirty = DirtyNotifier(c.ctx);
        return Deferred(std::make_unique<LambdaCommand>(HistoryLabel(c, "Add Component"),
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
        "GameObject からコンポーネントを名前で外す。Inspector の Remove と同じ依存規則で、他が必要とする型は外せない。", "Remove Component");
    op.params = {
        Param("node", OpParamType::NodeId, "対象の GameObject", true),
        Param("comp", OpParamType::String, "登録済みのコンポーネント名 (serializedName)", true),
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
            return OpResult::Err("UNKNOWN_COMPONENT", "未知のコンポーネント: " + comp);
        }
        if (!state.present) {
            return OpResult::Err("NOT_PRESENT", "そのコンポーネントは装着されていません: " + comp);
        }

        // Inspector の Remove と同じ依存規則で止める。AI 経路だけ壊れた組み合わせを作れないようにする。
        std::string blocker;
        scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
            if (std::string_view(Reg::serializedName) == comp) {
                blocker = FindComponentRemovalBlocker(*go, typeid(T));
            }
        });
        if (!blocker.empty()) {
            return OpResult::Err("REQUIRED_BY", comp + " は " + blocker + " が必要としているため外せません");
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

        return Deferred(std::make_unique<LambdaCommand>(HistoryLabel(c, "Remove Component"),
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
        "コンポーネントの反射フィールド 1 つを設定する。値の型は現在値と同じ大分類 (数値・真偽・文字列・配列・オブジェクト) でなければならない。",
        "Set Component Field");
    op.params = {
        Param("node", OpParamType::NodeId, "対象の GameObject", true),
        Param("comp", OpParamType::String, "登録済みのコンポーネント名 (serializedName)", true),
        Param("field", OpParamType::String, "反射フィールド名", true),
        Param("value", OpParamType::Data, "書き込む値 (JSON 値。必須。無いと BAD_ARG)", false),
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
            return OpResult::Err("BAD_ARG", "field / value が必要です");
        }
        const component_reflection::TypeState state = component_reflection::Inspect(*go, comp);
        if (!state.known) {
            return OpResult::Err("UNKNOWN_COMPONENT", "未知のコンポーネント: " + comp);
        }
        if (!state.present) {
            return OpResult::Err("NOT_PRESENT", "そのコンポーネントは装着されていません: " + comp);
        }
        if (!state.reflectable) {
            return OpResult::Err("NOT_REFLECTABLE", "反射できないコンポーネント: " + comp);
        }

        const ai::JsonValue newValue = ai::OpDataToJson(*valueData);
        auto oldFields = component_reflection::ReadFields(*go, comp);
        const ai::JsonValue* oldValue = oldFields ? oldFields->Find(field) : nullptr;
        if (oldValue == nullptr) {
            return OpResult::Err("UNKNOWN_FIELD", "未知のフィールド: " + field);
        }
        if (!component_reflection::SameJsonCategory(*oldValue, newValue)) {
            return OpResult::Err("TYPE_MISMATCH", "field '" + field + "' の型が一致しません");
        }
        // Sprite 参照は解決できないと静かにアトラス全面になる。書き込む前にここで検証する。
        if (newValue.IsString() && component_reflection::IsUnresolvedSpriteReference(newValue.AsString())) {
            return OpResult::Err("SPRITE_NOT_FOUND",
                "この Sprite 参照は解決できません: " + newValue.AsString()
                + " (sprite_list で ID / 名前を確認してください)");
        }

        auto newVal = std::make_shared<ai::JsonValue>(newValue);
        auto oldVal = std::make_shared<ai::JsonValue>(*oldValue);
        const auto markDirty = DirtyNotifier(c.ctx);
        return Deferred(std::make_unique<LambdaCommand>(HistoryLabel(c, "Set Component Field"),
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
