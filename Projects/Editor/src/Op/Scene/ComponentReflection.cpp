/// @file    ComponentReflection.cpp
/// @brief   登録コンポーネントの名前引きと、反射フィールドの JSON 読み書き。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include "ComponentReflection.hpp"

#include "../Asset/SpriteMetaOperatorsInternal.hpp"

#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/GameObject.hpp>

#include <string_view>
#include <type_traits>

namespace fbzz::editor::component_reflection {

using ai::JsonReadReflector;
using ai::JsonValue;
using ai::JsonWriteReflector;
using scene::GameObject;

TypeState Inspect(GameObject& go, const std::string& componentName)
{
    TypeState state;
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if (state.known || std::string_view(Reg::serializedName) != componentName) {
            return;
        }
        state.known   = true;
        state.present = (go.GetComponent<T>() != nullptr);
        // AddComponent は値渡し (move) するため、既定構築かつ move 可能な型だけを追加可能とみなす。
        if constexpr (Reg::addable && std::is_default_constructible_v<T> && std::is_move_constructible_v<T>) {
            state.addable = true;
        }
        if constexpr (requires(T& c, scene::IReflector& r) { c.Reflect(r); }) {
            state.reflectable = true;
        }
    });
    return state;
}

void AddByName(GameObject& go, const std::string& componentName)
{
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if (std::string_view(Reg::serializedName) != componentName) {
            return;
        }
        if constexpr (std::is_default_constructible_v<T> && std::is_move_constructible_v<T>) {
            if (go.GetComponent<T>() == nullptr) {
                go.AddComponent<T>(T{});
            }
        }
    });
}

void RemoveByName(GameObject& go, const std::string& componentName)
{
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if (std::string_view(Reg::serializedName) == componentName) {
            go.RemoveComponent<T>();
        }
    });
}

std::optional<JsonValue> ReadFields(GameObject& go, const std::string& componentName)
{
    std::optional<JsonValue> result;
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if (result.has_value() || std::string_view(Reg::serializedName) != componentName) {
            return;
        }
        if constexpr (requires(T& c, scene::IReflector& r) { c.Reflect(r); }) {
            if (T* component = go.GetComponent<T>()) {
                JsonReadReflector reader(true);
                component->Reflect(reader);
                result = reader.Result();
            }
        }
    });
    return result;
}

bool WriteField(GameObject& go, const std::string& componentName, const std::string& field, const JsonValue& value,
                std::string& errorMessage)
{
    bool applied = false;
    std::string error;
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if (applied || !error.empty() || std::string_view(Reg::serializedName) != componentName) {
            return;
        }
        if constexpr (requires(T& c, scene::IReflector& r) { c.Reflect(r); }) {
            if (T* component = go.GetComponent<T>()) {
                JsonWriteReflector writer(field, value);
                component->Reflect(writer);
                if (writer.Applied()) {
                    applied = true;
                } else if (!writer.Error().empty()) {
                    error = writer.Error();
                } else {
                    error = "field '" + field + "' が見つかりません";
                }
            }
        }
    });
    errorMessage = error;
    return applied;
}

bool IsPublicName(std::string_view componentName)
{
    bool known = false;
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if constexpr (Reg::inspectorMode != scene::ComponentInspectorMode::Hidden) {
            if (std::string_view(Reg::serializedName) == componentName) {
                known = true;
            }
        }
    });
    return known;
}

JsonValue Snapshot(GameObject& go, bool observations)
{
    JsonValue array = JsonValue::MakeArray();
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        // Bone / ScriptComponent 等の内部型は公開しない。
        if constexpr (Reg::inspectorMode != scene::ComponentInspectorMode::Hidden) {
            if (T* component = go.GetComponent<T>()) {
                JsonValue entry = JsonValue::MakeObject();
                entry.Set("type", JsonValue(Reg::serializedName));
                if constexpr (requires(T& c, scene::IReflector& r) { c.Reflect(r); }) {
                    JsonReadReflector reader(observations);
                    component->Reflect(reader);
                    entry.Set("fields", reader.Result());
                } else {
                    entry.Set("fields", JsonValue::MakeObject());
                }
                array.Push(std::move(entry));
            }
        }
    });
    return array;
}

void Restore(GameObject& go, const JsonValue& snapshot)
{
    if (!snapshot.IsArray()) {
        return;
    }
    for (const JsonValue& entry : snapshot.AsArray()) {
        const JsonValue* typeValue = entry.Find("type");
        const std::string type = (typeValue != nullptr && typeValue->IsString()) ? typeValue->AsString() : std::string{};
        if (type.empty()) {
            continue;
        }
        AddByName(go, type);
        const JsonValue* fields = entry.Find("fields");
        if (fields == nullptr || !fields->IsObject()) {
            continue;
        }
        for (const auto& member : fields->AsObject()) {
            std::string ignored;
            WriteField(go, type, member.first, member.second, ignored);
        }
    }
}

bool IsUnresolvedSpriteReference(const std::string& reference)
{
    std::string texturePath;
    std::string token;
    if (!asset::ParseSpriteReference(reference, texturePath, token) || !asset::LookupSpriteId(texturePath, token).empty()) {
        return false;
    }

    // sprites を持たない Single Texture の暗黙の 1 枚は ID を持たないので、引けなくても壊れた参照ではない。
    return !IsImplicitSingleSprite(texturePath, token);
}

bool SameJsonCategory(const JsonValue& a, const JsonValue& b)
{
    const auto category = [](const JsonValue& v) {
        if (v.IsNumber()) {
            return 0;
        }
        if (v.IsBool()) {
            return 1;
        }
        if (v.IsString()) {
            return 2;
        }
        if (v.IsArray()) {
            return 3;
        }
        if (v.IsObject()) {
            return 4;
        }
        return 5; // null
    };
    return category(a) == category(b);
}

} // namespace fbzz::editor::component_reflection
