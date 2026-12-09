/// @file    JsonReflector.hpp
/// @brief   IReflector を実装し、コンポーネントの反射フィールドと JSON を相互変換する。
/// @author  Hasegawa Jin
/// @date    2026-07-20

/// @note Inspector の ImGuiReflector・SceneSerializer の TOML リフレクタと同じ IReflector ビジターを AI 境界にも
/// @note 通し、component.set / node.components を既存の Reflect() 宣言に自動追従させる。
/// @note Script 観測は getter を明示的に有効化し、参照解決を呼び出し元から注入する。保存用収集では getter を呼ばない。
#pragma once
#include <Editor/Ai/Serialization/Json.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor::ai {

/// @note コンポーネントの Reflect() を1回通し、フィールドを JSON オブジェクトへ吸い出す (読み取り専用)。
class JsonReadReflector final : public scene::IReflector {
public:
    using EntityResolver = std::function<JsonValue(scene::EntityID, const char*)>;
    using ObjectResolver = std::function<JsonValue(const scene::ScriptObjectReference&)>;
    /// @note 既定は保存用。実行状態の観測を要求する呼び出し元だけ true を渡す。
    explicit JsonReadReflector(bool observations = false, EntityResolver resolver = {}, ObjectResolver objectResolver = {})
        : m_observations(observations), m_entityResolver(std::move(resolver)), m_objectResolver(std::move(objectResolver)) {}
    bool BeginObservation(const char*, const char*) override { return m_observations; }
    [[nodiscard]] const std::string& Error() const { return m_error; }
    void Field(const char* name, scene::EntityID& value) override
    {
        if (m_entityResolver) {
            Store(PersistentKey(name), ResolveEntity(value));
        }
    }
    void RefField(const char* name, scene::EntityRef& value, const char* typeName) override
    {
        if (!value.guid.empty()) {
            Store(PersistentKey(name), ResolveObject({value.guid, value.id, value.sceneGeneration}));
        } else if (m_entityResolver) {
            Store(PersistentKey(name), ResolveEntity(value.id, typeName));
        }
    }
    void Field(const char* name, scene::EntityRef& value) override
    {
        RefField(name, value, "");
    }
    void RefListField(const char* name, std::vector<scene::EntityRef>& values, const char* typeName) override
    {
        JsonValue array = JsonValue::MakeArray();
        for (const auto& value : values)
            array.Push(value.guid.empty() ? ResolveEntity(value.id, typeName)
                : ResolveObject({value.guid, value.id, value.sceneGeneration}));
        Store(PersistentKey(name), std::move(array));
    }
    void ObjectReferenceField(const char* name, scene::ScriptObjectReference& value) override
    {
        Store(PersistentKey(name), ResolveObject(value));
    }
    void ObjectReferenceListField(const char* name, std::vector<scene::ScriptObjectReference>& values) override
    {
        JsonValue array = JsonValue::MakeArray();
        for (const auto& value : values) {
            array.Push(ResolveObject(value));
        }
        Store(PersistentKey(name), std::move(array));
    }

    void Field(const char* name, input::KeyCode& value) override
    {
        if (m_observations) {
            Store(PersistentKey(name), JsonValue(static_cast<int>(value)));
        }
    }
    void Field(const char* name, renderer::ParticleCurve&) override { Unsupported(name, "particleCurve"); }
    void Field(const char* name, renderer::ParticleGradient&) override { Unsupported(name, "particleGradient"); }

    /// @note 収集済みの {フィールド名: 値} オブジェクトを返す。
    const JsonValue& Result() const { return m_result; }

    void Field(const char* name, float& v) override        { Store(PersistentKey(name), JsonValue(static_cast<double>(v))); }
    void Field(const char* name, int& v) override          { Store(PersistentKey(name), JsonValue(v)); }
    void Field(const char* name, bool& v) override         { Store(PersistentKey(name), JsonValue(v)); }
    void Field(const char* name, math::Vector2& v) override { Store(PersistentKey(name), MakeVec({ v.x, v.y })); }
    void Field(const char* name, math::Vector3& v) override { Store(PersistentKey(name), MakeVec({ v.x, v.y, v.z })); }
    void Field(const char* name, math::Vector4& v) override { Store(PersistentKey(name), MakeVec({ v.x, v.y, v.z, v.w })); }
    void Field(const char* name, std::string& v) override  { Store(PersistentKey(name), JsonValue(v)); }
    void Field(const char* name, math::Quaternion& v) override { Store(PersistentKey(name), MakeVec({ v.x, v.y, v.z, v.w })); }
    void AssetField(const char* name,
                    scene::ScriptAssetReference& value,
                    scene::ScriptAssetType) override
    {
        JsonValue asset = JsonValue::MakeObject();
        asset.Set("guid", JsonValue(value.guid));
        asset.Set("path", JsonValue(value.ResolvePath()));
        Store(PersistentKey(name), std::move(asset));
    }
    void ListField(const char* name, std::vector<float>& values) override
    {
        StoreList(name, values, [](float value) { return JsonValue(static_cast<double>(value)); });
    }
    void ListField(const char* name, std::vector<int>& values) override
    {
        StoreList(name, values, [](int value) { return JsonValue(value); });
    }
    void ListField(const char* name, std::vector<bool>& values) override
    {
        StoreList(name, values, [](bool value) { return JsonValue(value); });
    }
    void ListField(const char* name, std::vector<std::string>& values) override
    {
        StoreList(name, values, [](const std::string& value) { return JsonValue(value); });
    }
    void ListField(const char* name, std::vector<math::Vector2>& values) override
    {
        StoreList(name, values, [](const math::Vector2& value) { return MakeVec({ value.x, value.y }); });
    }
    void ListField(const char* name, std::vector<math::Vector3>& values) override
    {
        StoreList(name, values, [](const math::Vector3& value) { return MakeVec({ value.x, value.y, value.z }); });
    }
    void ListField(const char* name, std::vector<math::Vector4>& values) override
    {
        StoreList(name, values, [](const math::Vector4& value) { return MakeVec({ value.x, value.y, value.z, value.w }); });
    }
    void ListField(const char* name, std::vector<scene::EntityRef>& values) override
    {
        StoreList(name, values, [this](const scene::EntityRef& value) {
            return value.guid.empty() ? ResolveEntity(value.id) : ResolveObject({value.guid, value.id, value.sceneGeneration});
        });
    }
    void AssetListField(const char* name,
                        std::vector<scene::ScriptAssetReference>& values,
                        scene::ScriptAssetType type) override
    {
        JsonValue array = JsonValue::MakeArray();
        for (auto& value : values) {
            JsonReadReflector child(m_observations, m_entityResolver, m_objectResolver);
            child.AssetField("value", value, type);
            if (const JsonValue* asset = child.Result().Find("value")) {
                array.Push(*asset);
            }
        }
        Store(PersistentKey(name), std::move(array));
    }
    /// @note ObjectField は基底の既定実装 (BeginObject → Reflect → EndObject) に委ねる。

    /// @name 入れ子オブジェクト / 構造体配列
    /// @{
    /// @note JsonValue::Object は std::vector で members を持つため、Set のたびに再確保が起きて既存要素へのポインタが無効化されうる。書き込み先をポインタで覚えず、子を丸ごと積んで EndObject の時点で親へ move する。
    void BeginObject(const char* name) override
    {
        m_pending.emplace_back(PersistentKey(name), JsonValue::MakeObject());
    }

    void EndObject() override
    {
        if (m_pending.empty()) {
            return;
        }
        auto entry = std::move(m_pending.back());
        m_pending.pop_back();
        Store(std::move(entry.first), std::move(entry.second));
    }

    std::size_t BeginObjectList(const char* name, std::size_t count) override
    {
        m_pendingLists.emplace_back(PersistentKey(name), JsonValue::MakeArray());
        return count;
    }

    void BeginObjectElement(std::size_t index) override
    {
        (void)index;
        // 配列要素はキーを持たない。空キーで積み、EndObjectElement で配列へ Push する。
        m_pending.emplace_back(std::string{}, JsonValue::MakeObject());
    }

    void EndObjectElement() override
    {
        if (m_pending.empty()) {
            return;
        }
        auto entry = std::move(m_pending.back());
        m_pending.pop_back();
        if (!m_pendingLists.empty()) {
            m_pendingLists.back().second.Push(std::move(entry.second));
        }
    }

    std::size_t EndObjectList() override
    {
        if (m_pendingLists.empty()) {
            return NO_REMOVE;
        }
        auto entry = std::move(m_pendingLists.back());
        m_pendingLists.pop_back();
        Store(std::move(entry.first), std::move(entry.second));
        // 観測専用のリフレクタは要素を削除しない
        return NO_REMOVE;
    }

    void ReferenceField(const char* name, scene::ScriptSerializedReference& value) override
    {
        JsonValue reference = JsonValue::MakeObject();
        reference.Set("type", JsonValue(value.type));
        if (value.value) {
            JsonReadReflector child(m_observations, m_entityResolver, m_objectResolver);
            value.value->Reflect(child);
            if (!child.Error().empty()) {
                m_error = child.Error();
            }
            reference.Set("fields", child.Result());
        }
        Store(PersistentKey(name), std::move(reference));
    }

    /// @note Readonly (計算値) も AI の観測材料として含める。
    void Readonly(const char* name, const std::string& v) override {
        if (m_observations) {
            Store(PersistentKey(name), JsonValue(v));
        }
    }
    void Readonly(const char* name, float v) override {
        if (m_observations) {
            Store(PersistentKey(name), JsonValue(static_cast<double>(v)));
        }
    }
    void Readonly(const char* name, int v) override {
        if (m_observations) {
            Store(PersistentKey(name), JsonValue(v));
        }
    }
    /// @}

private:
    /// @brief 一覧の各要素を convert で JSON 値へ変えて、配列として現在のオブジェクトへ格納する。
    /// @param[in] name 項目名。
    /// @param[in] values 変換する要素。
    /// @param[in] convert 要素 1 つを JSON 値へ変える関数。
    template<typename Container, typename Convert>
    void StoreList(const char* name, const Container& values, Convert&& convert)
    {
        JsonValue array = JsonValue::MakeArray();
        for (const auto& value : values) {
            array.Push(convert(value));
        }
        Store(PersistentKey(name), std::move(array));
    }
    /// @brief オブジェクト参照を JSON 値へ変換する。
    /// @param[in] reference 変換する参照。
    /// @return GUID が空なら null。resolver があればその結果。なければ guid と unverified / missing の状態を持つオブジェクト。
    JsonValue ResolveObject(const scene::ScriptObjectReference& reference) const
    {
        if (reference.guid.empty()) {
            return JsonValue{};
        }
        if (m_objectResolver) {
            return m_objectResolver(reference);
        }
        JsonValue value = JsonValue::MakeObject();
        value.Set("guid", JsonValue(reference.guid));
        value.Set("expectedType", JsonValue("GameObject"));
        value.Set("status", JsonValue(reference.id.IsValid() ? "unverified" : "missing"));
        return value;
    }
    /// @brief 対応外の型の項目を status=unsupported として記録する。観測モードでなければ何もしない。
    /// @param[in] name 項目名。
    /// @param[in] type 対応外だった型名。
    void Unsupported(const char* name, const char* type)
    {
        if (!m_observations) {
            return;
        }
        JsonValue value = JsonValue::MakeObject();
        value.Set("status", JsonValue("unsupported"));
        value.Set("type", JsonValue(type));
        Store(PersistentKey(name), std::move(value));
    }
    /// @brief エンティティ参照を JSON 値へ変換する。
    /// @param[in] id 変換する EntityID。
    /// @param[in] typeName 参照先の型名。
    /// @return resolver があればその結果。なければ [index, generation] の配列。
    JsonValue ResolveEntity(scene::EntityID id, const char* typeName = "") const
    {
        if (m_entityResolver) {
            return m_entityResolver(id, typeName);
        }
        JsonValue value = JsonValue::MakeArray();
        value.Push(JsonValue(static_cast<int64_t>(id.index)));
        value.Push(JsonValue(static_cast<int64_t>(id.generation)));
        return value;
    }
    /// @brief 現在のオブジェクトへ項目を格納する。観測モードで同名の項目があれば m_error を設定する。
    /// @param[in] key 項目の永続キー。
    /// @param[in] value 格納する値。
    void Store(std::string key, JsonValue value)
    {
        if (m_observations && Current().Find(key) != nullptr) {
            m_error = "Duplicate script field: " + key;
        }
        Current().Set(std::move(key), std::move(value));
    }
    bool m_observations = false; ///< true なら項目ごとに観測情報 (状態・型) も出力する。
    EntityResolver m_entityResolver; ///< エンティティ参照を JSON 値へ変換する関数。空なら [index, generation] を出す。
    ObjectResolver m_objectResolver; ///< オブジェクト参照を JSON 値へ変換する関数。空なら guid だけを出す。
    std::string m_error; ///< 最初に見つけたエラー。なければ空。

    /// @brief 成分列から数値配列の JSON 値を作る。
    /// @param[in] components 配列にする成分。
    static JsonValue MakeVec(std::initializer_list<float> components)
    {
        JsonValue array = JsonValue::MakeArray();
        for (const float c : components) {
            array.Push(JsonValue(static_cast<double>(c)));
        }
        return array;
    }

    /// @note 現在の書き込み先。入れ子スコープの内側なら構築中の子オブジェクト。
    JsonValue& Current()
    {
        return m_pending.empty() ? m_result : m_pending.back().second;
    }

    JsonValue m_result = JsonValue::MakeObject(); ///< 読み出した項目を収める JSON オブジェクト。

    std::vector<std::pair<std::string, JsonValue>> m_pending; ///< 構築中の入れ子オブジェクト (キー, 値)。配列要素はキーが空。
    std::vector<std::pair<std::string, JsonValue>> m_pendingLists; ///< オブジェクト一覧の要素を集め終えるまで保留している (キー, 配列) の組。
};

/// @note Reflect() が公開する編集契約を値ではなくスキーマとして収集する。
/// @note Inspector と同じ IReflector を正本にすることで、AI 向けカタログがフィールド追加や enum/range 変更へ自動追従し、名前や許容値を推測する必要をなくす。
class JsonCatalogReflector final : public scene::IReflector {
public:
    explicit JsonCatalogReflector(bool includeDefaults = true) : m_includeDefaults(includeDefaults) {}
    bool BeginObservation(const char* name, const char* type) override
    {
        CurrentFields().Push(MakeField(name, type, JsonValue{}, false));
        return false;
    }
    void Field(const char* name, scene::EntityID&) override { Add(name, "entityRef", JsonValue{}); }
    void Field(const char* name, scene::EntityRef& value) override { RefField(name, value, ""); }
    void Field(const char* name, input::KeyCode& value) override { Add(name, "keyCode", JsonValue(static_cast<int>(value))); }
    void RefField(const char* name, scene::EntityRef&, const char* typeName) override
    {
        JsonValue field = MakeField(name, "entityRef", JsonValue{});
        field.Set("targetType", JsonValue(typeName ? typeName : ""));
        CurrentFields().Push(std::move(field));
    }
    void RefListField(const char* name, std::vector<scene::EntityRef>& values, const char* typeName) override
    {
        JsonValue field = MakeField(name, "list", JsonValue::MakeArray());
        field.Set("elementType", JsonValue("entityRef"));
        field.Set("targetType", JsonValue(typeName ? typeName : ""));
        field.Set("count", JsonValue(static_cast<int>(values.size())));
        CurrentFields().Push(std::move(field));
    }
    void ObjectReferenceField(const char* name, scene::ScriptObjectReference& value) override
    {
        JsonValue defaultValue;
        if (!value.guid.empty()) {
            defaultValue = JsonValue::MakeObject();
            defaultValue.Set("guid", JsonValue(value.guid));
        }
        JsonValue field = MakeField(name, "gameObject", std::move(defaultValue));
        field.Set("targetType", JsonValue("GameObject"));
        CurrentFields().Push(std::move(field));
    }
    void ObjectReferenceListField(const char* name, std::vector<scene::ScriptObjectReference>& values) override
    {
        JsonValue defaults = JsonValue::MakeArray();
        for (const auto& value : values) {
            JsonValue item;
            if (!value.guid.empty()) {
                item = JsonValue::MakeObject();
                item.Set("guid", JsonValue(value.guid));
            }
            defaults.Push(std::move(item));
        }
        JsonValue field = MakeField(name, "list", std::move(defaults));
        field.Set("elementType", JsonValue("gameObject"));
        field.Set("targetType", JsonValue("GameObject"));
        field.Set("count", JsonValue(static_cast<int>(values.size())));
        CurrentFields().Push(std::move(field));
    }
    void Field(const char* name, renderer::ParticleCurve&) override { Unsupported(name, "particleCurve"); }
    void Field(const char* name, renderer::ParticleGradient&) override { Unsupported(name, "particleGradient"); }
    void Readonly(const char* name, const std::string&) override { BeginObservation(name, "string"); }
    void Readonly(const char* name, float) override { BeginObservation(name, "float"); }
    void Readonly(const char* name, int) override { BeginObservation(name, "int"); }
    const JsonValue& Result() const { return m_fields; }

    void Field(const char* name, float& v) override { Add(name, "float", JsonValue(static_cast<double>(v))); }
    void Field(const char* name, int& v) override { Add(name, "int", JsonValue(v)); }
    void Field(const char* name, bool& v) override { Add(name, "bool", JsonValue(v)); }
    void Field(const char* name, math::Vector2& v) override { Add(name, "vector2", MakeVec({ v.x, v.y })); }
    void Field(const char* name, math::Vector3& v) override { Add(name, "vector3", MakeVec({ v.x, v.y, v.z })); }
    void Field(const char* name, math::Vector4& v) override { Add(name, "vector4", MakeVec({ v.x, v.y, v.z, v.w })); }
    void Field(const char* name, std::string& v) override { Add(name, "string", JsonValue(v)); }
    void Field(const char* name, math::Quaternion& v) override { Add(name, "quaternion", MakeVec({ v.x, v.y, v.z, v.w })); }
    void AssetField(const char* name,
                    scene::ScriptAssetReference& value,
                    scene::ScriptAssetType type) override
    {
        JsonValue defaultValue = JsonValue::MakeObject();
        defaultValue.Set("guid", JsonValue(value.guid));
        defaultValue.Set("path", JsonValue(value.ResolvePath()));
        JsonValue field = MakeField(name, "asset", std::move(defaultValue));
        field.Set("assetType", JsonValue(AssetTypeName(type)));
        CurrentFields().Push(std::move(field));
    }
    void ListField(const char* name, std::vector<float>& values) override
    {
        AddValueList(name, "float", values);
    }
    void ListField(const char* name, std::vector<int>& values) override
    {
        AddValueList(name, "int", values);
    }
    void ListField(const char* name, std::vector<bool>& values) override
    {
        AddValueList(name, "bool", values);
    }
    void ListField(const char* name, std::vector<std::string>& values) override
    {
        AddValueList(name, "string", values);
    }
    void ListField(const char* name, std::vector<math::Vector2>& values) override
    {
        AddValueList(name, "vector2", values);
    }
    void ListField(const char* name, std::vector<math::Vector3>& values) override
    {
        AddValueList(name, "vector3", values);
    }
    void ListField(const char* name, std::vector<math::Vector4>& values) override
    {
        AddValueList(name, "vector4", values);
    }
    void ListField(const char* name, std::vector<scene::EntityRef>& values) override
    {
        AddList(name, "entityRef", values.size());
    }
    void AssetListField(const char* name,
                        std::vector<scene::ScriptAssetReference>& values,
                        scene::ScriptAssetType type) override
    {
        JsonValue field = MakeField(name, "list", JsonValue::MakeArray());
        field.Set("elementType", JsonValue("asset"));
        field.Set("assetType", JsonValue(AssetTypeName(type)));
        field.Set("count", JsonValue(static_cast<int>(values.size())));
        CurrentFields().Push(std::move(field));
    }
    /// @note ObjectField は基底の既定実装 (BeginObject → Reflect → EndObject) に委ねる。

    /// @name 入れ子オブジェクト / 構造体配列
    /// @{
    /// @note スキーマ収集も値収集と同じく「子を完成させてから親へ積む」方式にする。
    void BeginObject(const char* name) override
    {
        m_scopeFields.push_back(MakeField(name, "object", JsonValue::MakeObject()));
        m_scopeGroups.push_back(m_group);
        m_pending.emplace_back(PersistentKey(name), JsonValue::MakeArray());
    }

    void EndObject() override
    {
        if (m_pending.empty()) {
            return;
        }
        auto entry = std::move(m_pending.back());
        m_pending.pop_back();

        JsonValue field = FinishScope();
        field.Set("fields", std::move(entry.second));
        CurrentFields().Push(std::move(field));
    }

    std::size_t BeginObjectList(const char* name, std::size_t count) override
    {
        // 配列は「要素 1 個ぶんのスキーマ」だけを記述する。AI に渡すのは編集契約であって値ではなく、全要素を列挙しても同じ構造が繰り返されるだけでトークンを浪費するため。
        m_scopeFields.push_back(MakeField(name, "objectList", JsonValue::MakeArray()));
        m_scopeGroups.push_back(m_group);
        m_pending.emplace_back(PersistentKey(name), JsonValue::MakeArray());
        m_listElementCaptured.push_back(false);
        m_listCounts.push_back(count);
        return count;
    }

    void BeginObjectElement(std::size_t index) override
    {
        // 先頭要素のスキーマだけを収集し、以降は捨てる。
        const bool capture = !m_listElementCaptured.empty()
            && !m_listElementCaptured.back() && index == 0;
        m_captureDepth.push_back(capture);
        if (!capture) {
            m_suppress += 1;
        }
    }

    void EndObjectElement() override
    {
        if (m_captureDepth.empty()) {
            return;
        }
        const bool captured = m_captureDepth.back();
        m_captureDepth.pop_back();
        if (captured) {
            if (!m_listElementCaptured.empty()) {
                m_listElementCaptured.back() = true;
            }
        } else if (m_suppress > 0) {
            m_suppress -= 1;
            // 捨てたスキーマを溜め込まない (長い配列でメモリが膨らむのを防ぐ)。
            if (m_suppress == 0) {
                m_discard = JsonValue::MakeArray();
            }
        }
    }

    std::size_t EndObjectList() override
    {
        if (m_pending.empty()) {
            return NO_REMOVE;
        }
        auto entry = std::move(m_pending.back());
        m_pending.pop_back();

        const std::size_t count = m_listCounts.empty() ? 0u : m_listCounts.back();
        if (!m_listCounts.empty()) {
            m_listCounts.pop_back();
        }
        if (!m_listElementCaptured.empty()) {
            m_listElementCaptured.pop_back();
        }

        JsonValue field = FinishScope();
        field.Set("count", JsonValue(static_cast<int>(count)));
        field.Set("elementFields", std::move(entry.second));
        CurrentFields().Push(std::move(field));
        return NO_REMOVE;
    }
    void ReferenceField(const char* name, scene::ScriptSerializedReference& value) override
    {
        JsonValue field = MakeField(name, "reference", JsonValue(value.type));
        JsonValue types = JsonValue::MakeArray();
        for (const auto& typeName : scene::ScriptSerializableFactory::RegisteredTypeNames()) {
            types.Push(JsonValue(typeName));
        }
        field.Set("types", std::move(types));
        if (value.value) {
            JsonCatalogReflector child(m_includeDefaults);
            value.value->Reflect(child);
            field.Set("fields", child.Result());
        }
        CurrentFields().Push(std::move(field));
    }

    void FloatRange(const char* name, float& v, float min, float max) override
    {
        AddRange(name, "float", JsonValue(static_cast<double>(v)), min, max);
    }

    void IntRange(const char* name, int& v, int min, int max) override
    {
        AddRange(name, "int", JsonValue(v), min, max);
    }

    void Enum(const char* name, int& v, std::span<const char* const> labels) override
    {
        JsonValue field = MakeField(name, "int", JsonValue(v));
        JsonValue enumLabels = JsonValue::MakeArray();
        for (const char* label : labels) {
            enumLabels.Push(JsonValue(label != nullptr ? label : ""));
        }
        field.Set("enumLabels", std::move(enumLabels));
        JsonValue range = JsonValue::MakeObject();
        range.Set("min", JsonValue(0));
        range.Set("max", JsonValue(labels.empty() ? 0 : static_cast<int>(labels.size() - 1)));
        field.Set("range", std::move(range));
        CurrentFields().Push(std::move(field));
    }

    void Tooltip(const char* text) override
    {
        if (!CurrentFields().AsArray().empty() && text != nullptr && text[0] != '\0') {
            CurrentFields().AsArray().back().Set("description", JsonValue(text));
        }
    }

    void Group(const char* label) override
    {
        m_group = label != nullptr ? label : "";
    }
    /// @}

private:
    /// @brief 入れ子のスコープを閉じ、積んでいた項目とグループ名を元に戻す。
    /// @return 閉じたスコープの項目。
    JsonValue FinishScope()
    {
        JsonValue field = std::move(m_scopeFields.back());
        m_scopeFields.pop_back();
        m_group = std::move(m_scopeGroups.back());
        m_scopeGroups.pop_back();
        return field;
    }
    /// @brief 対応外の型の項目を supported=false として現在のスコープへ追加する。
    /// @param[in] name 項目名。
    /// @param[in] type 対応外だった型名。
    void Unsupported(const char* name, const char* type)
    {
        JsonValue field = MakeField(name, type, JsonValue{});
        field.Set("supported", JsonValue(false));
        CurrentFields().Push(std::move(field));
    }
    std::vector<JsonValue> m_scopeFields; ///< 入れ子スコープごとの項目の積み上げ。末尾が現在のスコープ。
    std::vector<std::string> m_scopeGroups; ///< 入れ子スコープに入る前のグループ名の積み上げ。
    bool m_includeDefaults = true; ///< true なら項目に既定値を含める。
    /// @brief アセット種別を契約上の型名へ変換する。
    /// @param[in] type 変換するアセット種別。
    /// @return 型名。未知の種別は "Unknown"。
    static const char* AssetTypeName(scene::ScriptAssetType type)
    {
        switch (type) {
        case scene::ScriptAssetType::Material:
            return "Material";
        case scene::ScriptAssetType::Texture:
            return "Texture";
        case scene::ScriptAssetType::Sprite:
            return "Sprite";
        case scene::ScriptAssetType::AudioClip:
            return "AudioClip";
        case scene::ScriptAssetType::AnimationClip:
            return "AnimationClip";
        case scene::ScriptAssetType::Scene:
            return "Scene";
        case scene::ScriptAssetType::Shader:
            return "Shader";
        case scene::ScriptAssetType::VFX:
            return "VFX";
        }
        return "Unknown";
    }

    /// @brief 成分列から数値配列の JSON 値を作る。
    /// @param[in] components 配列にする成分。
    static JsonValue MakeVec(std::initializer_list<float> components)
    {
        JsonValue array = JsonValue::MakeArray();
        for (const float component : components) {
            array.Push(JsonValue(static_cast<double>(component)));
        }
        return array;
    }

    /// @brief 項目のスキーマ (名前・表示名・型・既定値など) を持つ JSON オブジェクトを作る。
    /// @param[in] name 項目名。
    /// @param[in] type 型名。
    /// @param[in] defaultValue 既定値。m_includeDefaults が false か stored が false なら出力しない。
    /// @param[in] stored 保存対象の項目なら true。
    JsonValue MakeField(const char* name, const char* type, JsonValue defaultValue, bool stored = true) const
    {
        JsonValue field = JsonValue::MakeObject();
        field.Set("name", JsonValue(PersistentKey(name)));
        field.Set("displayName", JsonValue(DisplayName(name)));
        field.Set("type", JsonValue(type));
        if (stored && m_includeDefaults) {
            field.Set("default", std::move(defaultValue));
        }
        field.Set("stored", JsonValue(stored));
        field.Set("role", JsonValue(stored ? "configuration" : "observation"));
        if (!m_group.empty()) {
            field.Set("group", JsonValue(m_group));
        }
        field.Set("visible", JsonValue(FieldVisible()));
        field.Set("enabled", JsonValue(stored && FieldEnabled()));
        field.Set("readOnly", JsonValue(!stored || FieldReadOnly()));
        if (HasFieldMin()) {
            field.Set("minimum", JsonValue(static_cast<double>(FieldMin())));
        }
        if (HasFieldMax()) {
            field.Set("maximum", JsonValue(static_cast<double>(FieldMax())));
        }
        if (FieldStep() > 0.0f) {
            field.Set("step", JsonValue(static_cast<double>(FieldStep())));
        }
        if (!FieldUnit().empty()) {
            field.Set("unit", JsonValue(FieldUnit()));
        }
        // 書式・桁数・単位のいずれかが宣言されたときだけ、Inspector が実際に使う printf 書式を載せる。
        if (!FieldFormat().empty() || FieldDecimals() >= 0 || !FieldUnit().empty()) {
            field.Set("format", JsonValue(NumberFormat(std::strcmp(type, "int") == 0 ? -1 : 3)));
        }
        // 数値を素のスライダーや色として描く宣言だけを載せる。それ以外は既定のウィジェット。
        if (CurrentFieldHint() == FieldHint::Slider) {
            field.Set("widget", JsonValue("slider"));
        } else if (CurrentFieldHint() == FieldHint::Color) {
            field.Set("widget", JsonValue("color"));
        }
        if (!FileExtensions().empty()) {
            field.Set("fileExtensions", JsonValue(FileExtensions()));
        }
        return field;
    }

    /// @brief 単一値の項目を現在のスコープへ追加する。
    /// @param[in] name 項目名。
    /// @param[in] type 型名。
    /// @param[in] defaultValue 既定値。
    void Add(const char* name, const char* type, JsonValue defaultValue)
    {
        CurrentFields().Push(MakeField(name, type, std::move(defaultValue)));
    }

    template<typename Value>
    /// @brief 値の一覧の項目を、現在の要素を既定値として追加する。
    /// @param[in] name 項目名。
    /// @param[in] elementType 要素の型名。
    /// @param[in,out] values 現在の要素。JsonReadReflector で JSON へ変換して既定値にする。
    void AddValueList(const char* name, const char* elementType, std::vector<Value>& values)
    {
        JsonValue defaults = JsonValue::MakeArray();
        if (m_includeDefaults) {
            JsonReadReflector reader;
            reader.ListField("value", values);
            if (const JsonValue* value = reader.Result().Find("value")) {
                defaults = *value;
            }
        }
        AddList(name, elementType, values.size(), std::move(defaults));
    }

    /// @brief 一覧の項目を現在のスコープへ追加する。
    /// @param[in] name 項目名。
    /// @param[in] elementType 要素の型名。
    /// @param[in] count 現在の要素数。
    /// @param[in] defaults 既定値の配列。
    void AddList(const char* name, const char* elementType, std::size_t count, JsonValue defaults = JsonValue::MakeArray())
    {
        JsonValue field = MakeField(name, "list", std::move(defaults));
        field.Set("elementType", JsonValue(elementType));
        field.Set("count", JsonValue(static_cast<int>(count)));
        CurrentFields().Push(std::move(field));
    }

    template<typename Number>
    /// @brief 範囲付きの数値項目を現在のスコープへ追加する。
    /// @param[in] name 項目名。
    /// @param[in] type 型名。
    /// @param[in] defaultValue 既定値。
    /// @param[in] min 下限。
    /// @param[in] max 上限。
    void AddRange(const char* name, const char* type, JsonValue defaultValue, Number min, Number max)
    {
        JsonValue field = MakeField(name, type, std::move(defaultValue));
        JsonValue range = JsonValue::MakeObject();
        range.Set("min", JsonValue(static_cast<double>(min)));
        range.Set("max", JsonValue(static_cast<double>(max)));
        field.Set("range", std::move(range));
        CurrentFields().Push(std::move(field));
    }

    /// @note 現在スキーマを積む先。入れ子スコープの内側なら構築中の子配列。
    /// @note 抑制中 (配列の 2 要素目以降) は捨てるためのスクラッチを返す。
    JsonValue& CurrentFields()
    {
        if (m_suppress > 0) {
            return m_discard;
        }
        return m_pending.empty() ? m_fields : m_pending.back().second;
    }

    JsonValue   m_fields = JsonValue::MakeArray(); ///< 最上位の項目一覧。
    std::string m_group; ///< 現在のグループ名。次の項目に付く。

    std::vector<std::pair<std::string, JsonValue>> m_pending; ///< 構築中の入れ子スキーマ (フィールド名, フィールド配列)

    JsonValue m_discard = JsonValue::MakeArray(); ///< 配列は先頭要素のスキーマだけを採る。2 要素目以降はここへ捨てる。
    int       m_suppress = 0; ///< 0 より大きい間は項目を追加しない入れ子の深さ。

    std::vector<bool>        m_listElementCaptured; ///< 一覧ごとに先頭要素のスキーマを採り終えたか。
    std::vector<std::size_t> m_listCounts; ///< 一覧ごとの要素数。
    std::vector<bool>        m_captureDepth; ///< 一覧の入れ子ごとに、項目を採取している要素かどうか。
};

/// @note 目標フィールド名に一致した1フィールドだけを JSON から書き込む。他フィールドは素通しする。
class JsonWriteReflector final : public scene::IReflector {
public:
    JsonWriteReflector(std::string targetField, const JsonValue& value)
        : m_target(std::move(targetField)), m_value(value) {}

    /// @note 目標フィールドを発見し値を代入できたか。
    bool Applied() const { return m_applied; }
    /// @note 発見したが型不一致で代入しなかった場合の理由 (空 = なし)。
    const std::string& Error() const { return m_error; }

    void ObjectReferenceField(const char* name, scene::ScriptObjectReference& value) override
    {
        if (!Match(name)) {
            return;
        }
        scene::ScriptObjectReference candidate;
        if (!ReadObjectReference(m_value, candidate)) {
            TypeError("null or object {guid: nonempty GameObject identifier}");
            return;
        }
        value = std::move(candidate);
        m_applied = true;
    }
    void ObjectReferenceListField(const char* name, std::vector<scene::ScriptObjectReference>& values) override
    {
        if (!Match(name)) {
            return;
        }
        if (!m_value.IsArray()) {
            TypeError("array of null or {guid}");
            return;
        }
        std::vector<scene::ScriptObjectReference> candidate;
        candidate.reserve(m_value.AsArray().size());
        for (const JsonValue& item : m_value.AsArray()) {
            scene::ScriptObjectReference reference;
            if (!ReadObjectReference(item, reference)) {
                TypeError("array of null or {guid}");
                return;
            }
            candidate.push_back(std::move(reference));
        }
        values = std::move(candidate);
        m_applied = true;
    }

    void Field(const char* name, float& v) override
    {
        WriteChecked(name, "number", &JsonValue::IsNumber, [&](const JsonValue& json) { v = static_cast<float>(json.AsNumber()); });
    }
    void Field(const char* name, int& v) override
    {
        WriteChecked(name, "number", &JsonValue::IsNumber, [&](const JsonValue& json) { v = json.AsInt(); });
    }
    void Field(const char* name, bool& v) override
    {
        WriteChecked(name, "boolean", &JsonValue::IsBool, [&](const JsonValue& json) { v = json.AsBool(); });
    }
    void Field(const char* name, math::Vector2& v) override
    {
        WriteVector(name, 2, [&](const float* c) { v.x = c[0]; v.y = c[1]; });
    }
    void Field(const char* name, math::Vector3& v) override
    {
        WriteVector(name, 3, [&](const float* c) { v.x = c[0]; v.y = c[1]; v.z = c[2]; });
    }
    void Field(const char* name, math::Vector4& v) override
    {
        WriteVector(name, 4, [&](const float* c) { v.x = c[0]; v.y = c[1]; v.z = c[2]; v.w = c[3]; });
    }
    void Field(const char* name, std::string& v) override
    {
        WriteChecked(name, "string", &JsonValue::IsString, [&](const JsonValue& json) { v = json.AsString(); });
    }
    void Field(const char* name, math::Quaternion& v) override
    {
        WriteVector(name, 4, [&](const float* c) { v.x = c[0]; v.y = c[1]; v.z = c[2]; v.w = c[3]; });
    }
    void AssetField(const char* name,
                    scene::ScriptAssetReference& value,
                    scene::ScriptAssetType) override
    {
        if (!Match(name)) {
            return;
        }
        if (ReadAssetReference(m_value, value)) {
            m_applied = true;
        } else {
            TypeError("asset path string or {guid,path}");
        }
    }
    void ListField(const char* name, std::vector<float>& values) override
    {
        WriteList(name, values, "number array", [](const JsonValue& item, float& out) {
            if (!item.IsNumber()) {
                return false;
            }
            out = static_cast<float>(item.AsNumber());
            return true;
        });
    }
    void ListField(const char* name, std::vector<int>& values) override
    {
        WriteList(name, values, "integer array", [](const JsonValue& item, int& out) {
            out = item.IsNumber() ? item.AsInt() : 0;
            return item.IsNumber();
        });
    }
    void ListField(const char* name, std::vector<bool>& values) override
    {
        WriteList(name, values, "boolean array", [](const JsonValue& item, bool& out) {
            out = item.IsBool() && item.AsBool();
            return item.IsBool();
        });
    }
    void ListField(const char* name, std::vector<std::string>& values) override
    {
        WriteList(name, values, "string array", [](const JsonValue& item, std::string& out) {
            if (item.IsString()) {
                out = item.AsString();
            }
            return item.IsString();
        });
    }
    void ListField(const char* name, std::vector<math::Vector2>& values) override
    {
        WriteList(name, values, "vector2 array", [](const JsonValue& item, math::Vector2& out) {
            float c[4];
            if (!ReadNumbersFrom(item, 2, c)) {
                return false;
            }
            out = { c[0], c[1] };
            return true;
        });
    }
    void ListField(const char* name, std::vector<math::Vector3>& values) override
    {
        WriteList(name, values, "vector3 array", [](const JsonValue& item, math::Vector3& out) {
            float c[4];
            if (!ReadNumbersFrom(item, 3, c)) {
                return false;
            }
            out = { c[0], c[1], c[2] };
            return true;
        });
    }
    void ListField(const char* name, std::vector<math::Vector4>& values) override
    {
        WriteList(name, values, "vector4 array", [](const JsonValue& item, math::Vector4& out) {
            float c[4];
            if (!ReadNumbersFrom(item, 4, c)) {
                return false;
            }
            out = { c[0], c[1], c[2], c[3] };
            return true;
        });
    }
    void ListField(const char* name, std::vector<scene::EntityRef>& values) override
    {
        WriteList(name, values, "entity reference array", [](const JsonValue& item, scene::EntityRef& out) {
            if (!item.IsArray() || item.AsArray().size() < 2 ||
                !item.AsArray()[0].IsNumber() || !item.AsArray()[1].IsNumber()) {
                return false;
            }
            out.id.index = static_cast<uint32_t>(item.AsArray()[0].AsNumber());
            out.id.generation = static_cast<uint32_t>(item.AsArray()[1].AsNumber());
            return true;
        });
    }
    void AssetListField(const char* name,
                        std::vector<scene::ScriptAssetReference>& values,
                        scene::ScriptAssetType) override
    {
        WriteList(name, values, "asset array", [](const JsonValue& item, scene::ScriptAssetReference& out) {
            return ReadAssetReference(item, out);
        });
    }
    /// @note ObjectField は基底の既定実装 (BeginObject → Reflect → EndObject) に委ねる。

    /// @name 入れ子オブジェクト / 構造体配列
    /// @{
    /// @note このリフレクタは「ドット区切りのパスで指定された 1 フィールドだけを書く」設計。スコープに入るたびに m_target の先頭セグメントを削り、抜けるときに戻す。配列要素は `"customEffects.0.intensity"` のように索引をセグメントとして扱う。
    /// @note スコープ対は「同じリフレクタが状態を変えながら潜る」形のため子リフレクタ (ApplyNested) を作れず、代わりに m_target を退避・復元する。
    void BeginObject(const char* name) override
    {
        EnterSegment(PersistentKey(name));
    }

    void EndObject() override
    {
        LeaveSegment();
    }

    std::size_t BeginObjectList(const char* name, std::size_t count) override
    {
        EnterSegment(PersistentKey(name));
        // AI からの要素数変更は別コマンドで扱う
        return count;
    }

    void BeginObjectElement(std::size_t index) override
    {
        EnterSegment(std::to_string(index));
    }

    void EndObjectElement() override { LeaveSegment(); }

    std::size_t EndObjectList() override
    {
        LeaveSegment();
        return NO_REMOVE;
    }
    void ReferenceField(const char* name, scene::ScriptSerializedReference& value) override
    {
        const std::string key = PersistentKey(name);
        if (m_target == key && m_value.IsObject()) {
            if (const JsonValue* type = m_value.Find("type"); type && type->IsString()) {
                value.SetType(type->AsString());
            }
            m_applied = true;
            return;
        }
        if (value.value) {
            ApplyNested(name, [&](JsonWriteReflector& child) { value.value->Reflect(child); });
        }
    }

    void FloatRange(const char* name, float& v, float min, float max) override
    {
        WriteChecked(name, "number", &JsonValue::IsNumber,
                     [&](const JsonValue& json) { v = std::clamp(static_cast<float>(json.AsNumber()), min, max); });
    }

    void IntRange(const char* name, int& v, int min, int max) override
    {
        WriteChecked(name, "number", &JsonValue::IsNumber,
                     [&](const JsonValue& json) { v = std::clamp(json.AsInt(), min, max); });
    }

    void Enum(const char* name, int& v, std::span<const char* const> labels) override
    {
        const int maxValue = labels.empty() ? 0 : static_cast<int>(labels.size() - 1);
        WriteChecked(name, "number", &JsonValue::IsNumber,
                     [&](const JsonValue& json) { v = std::clamp(json.AsInt(), 0, maxValue); });
    }
    /// @}

private:
    /// @note Scene の instanceId は Asset / 型 GUID と別形式であり、欠損した既存識別子も文字列のまま保持する。
    static bool ReadObjectReference(const JsonValue& source, scene::ScriptObjectReference& result)
    {
        if (source.IsNull()) {
            return true;
        }
        const JsonValue* guid = source.Find("guid");
        if (!guid || !guid->IsString() || guid->AsString().empty() || guid->AsString().find('\0') != std::string::npos ||
            std::all_of(guid->AsString().begin(), guid->AsString().end(), [](unsigned char value) { return value <= ' '; })) {
            return false;
        }
        result.guid = guid->AsString();
        result.id = scene::EntityID::INVALID;
        return true;
    }
    template<typename Callback>
    /// @brief 対象パスが入れ子の項目に属するとき、子の書き込み器へ処理を委ねる。
    /// @param[in] name 入れ子の項目名。
    /// @param[in] callback 子の書き込み器を受け取って項目を走査する関数。
    void ApplyNested(const char* name, Callback callback)
    {
        const std::string prefix = std::string(PersistentKey(name)) + ".";
        if (!m_target.starts_with(prefix)) {
            return;
        }
        JsonWriteReflector child(m_target.substr(prefix.size()), m_value);
        callback(child);
        m_applied = child.m_applied;
        m_error = child.m_error;
    }

    /// @note スコープに入る。target が `"<segment>."` で始まっていればその分だけ削り、そうでなければ target を空にしてスコープ内の全フィールドをマッチさせない。
    /// @note マッチしない場合も必ずスタックへ積む。BeginObject / EndObject は必ず対で呼ばれるため、積まずに抜けると EndObject でスタックが破綻し、以降のスコープ復元がすべてずれる。
    void EnterSegment(const std::string& segment)
    {
        m_segmentStack.push_back(m_target);

        const std::string prefix = segment + ".";
        if (m_target.starts_with(prefix)) {
            m_target = m_target.substr(prefix.size());
        } else {
            m_target.clear();
        }
    }

    /// @brief ApplyNested などで進めた対象パスを一段戻す。積んだパスがなければ何もしない。
    void LeaveSegment()
    {
        if (m_segmentStack.empty()) {
            return;
        }
        m_target = std::move(m_segmentStack.back());
        m_segmentStack.pop_back();
    }

    std::vector<std::string> m_segmentStack; ///< 入れ子へ入る前の対象パスの積み上げ。

    /// @brief 項目名が対象と一致したとき、値の型を is で確かめて assign で書き込む。型が違えば TypeError。
    /// @param[in] name 走査中の項目名。
    /// @param[in] expected 型違いのエラーに載せる期待型の説明。
    /// @param[in] is m_value の型を確かめる JsonValue のメンバー関数。
    /// @param[in] assign 型が合った値を受けて項目へ代入する関数。
    template<typename Assign>
    void WriteChecked(const char* name, const char* expected, bool (JsonValue::*is)() const, Assign&& assign)
    {
        if (!Match(name)) {
            return;
        }
        if ((m_value.*is)()) {
            assign(m_value);
            m_applied = true;
        } else {
            TypeError(expected);
        }
    }

    /// @brief 項目名が対象と一致したとき、値を count 成分の数値配列として読んで assign へ渡す。
    /// @param[in] count 成分数 (2 から 4)。
    /// @param[in] assign 読んだ成分 (先頭 count 個) を項目へ代入する関数。
    template<typename Assign>
    void WriteVector(const char* name, int count, Assign&& assign)
    {
        if (!Match(name)) {
            return;
        }
        float components[4];
        if (ReadNumbers(count, components)) {
            assign(components);
            m_applied = true;
        } else {
            static constexpr const char* EXPECTED[] = { "array[2]", "array[3]", "array[4]" };
            TypeError(EXPECTED[count - 2]);
        }
    }

    /// @brief 項目名が対象と一致したとき、値を配列として 1 要素ずつ read で読み、全要素が読めたときだけ values を置き換える。
    /// @param[in] expected 型違いのエラーに載せる期待型の説明。
    /// @param[in] read (要素の JSON 値, 出力先の要素) を受けて、読めたなら true を返す関数。
    template<typename Value, typename Read>
    void WriteList(const char* name, std::vector<Value>& values, const char* expected, Read&& read)
    {
        if (!Match(name)) {
            return;
        }
        if (!m_value.IsArray()) {
            TypeError(expected);
            return;
        }
        std::vector<Value> result;
        for (const auto& item : m_value.AsArray()) {
            Value element{};
            if (!read(item, element)) {
                TypeError(expected);
                return;
            }
            result.push_back(std::move(element));
        }
        values = std::move(result);
        m_applied = true;
    }

    /// @brief アセット参照を JSON (パス文字列、または {guid, path}) から読む。guid だけ・path だけの指定は渡された項目のみ更新する。
    /// @param[in] source 読む JSON 値。
    /// @param[in,out] asset 更新する参照。文字列でもオブジェクトでもなければ変更しない。
    /// @return 読めたら true。
    static bool ReadAssetReference(const JsonValue& source, scene::ScriptAssetReference& asset)
    {
        if (source.IsString()) {
            asset.SetPath(source.AsString());
            return true;
        }
        if (!source.IsObject()) {
            return false;
        }
        bool suppliedGuid = false;
        if (const JsonValue* guid = source.Find("guid"); guid && guid->IsString()) {
            asset.guid = guid->AsString();
            suppliedGuid = true;
        }
        if (const JsonValue* path = source.Find("path"); path && path->IsString()) {
            if (suppliedGuid) {
                asset.path = path->AsString();
            } else {
                asset.SetPath(path->AsString());
            }
        }
        return true;
    }

    /// @brief 配列の先頭 count 個を数値として読み出す。
    /// @param[in] value 読む配列。
    /// @param[in] count 読み出す成分数。
    /// @param[out] out 読んだ成分。
    /// @return 配列で要素数が足りたなら true。
    static bool ReadNumbersFrom(const JsonValue& value, int count, float out[4])
    {
        if (!value.IsArray() || static_cast<int>(value.AsArray().size()) < count) {
            return false;
        }
        for (int i = 0; i < count; ++i) {
            const JsonValue& element = value.AsArray()[static_cast<std::size_t>(i)];
            if (!element.IsNumber()) {
                return false;
            }
            out[i] = static_cast<float>(element.AsNumber());
        }
        return true;
    }

    /// @brief 項目名が書き込み対象パスと一致するかを返す。
    /// @param[in] name 走査中の項目名。
    /// @return 適用済みかエラー中なら false。
    bool Match(const char* name)
    {
        if (m_applied || !m_error.empty()) {
            return false;
        }
        if (m_target == PersistentKey(name)) {
            if (FieldReadOnly()) {
                m_error = "field '" + m_target + "' is read-only";
                return false;
            }
            return true;
        }
        return false;
    }

    /// @note JsonValue 配列の先頭 count 要素を数値として out[0..count) へ読む。要素不足・非数値なら false。
    bool ReadNumbers(int count, float out[4]) const
    {
        if (!m_value.IsArray()) {
            return false;
        }
        const auto& array = m_value.AsArray();
        if (static_cast<int>(array.size()) < count) {
            return false;
        }
        for (int i = 0; i < count; ++i) {
            const JsonValue& element = array[static_cast<std::size_t>(i)];
            if (!element.IsNumber()) {
                return false;
            }
            out[i] = static_cast<float>(element.AsNumber());
        }
        return true;
    }

    /// @brief 値の型が合わないエラーを m_error へ設定する。
    /// @param[in] expected 期待した型の説明。
    void TypeError(const char* expected)
    {
        m_error = std::string("field '") + m_target + "' expects " + expected;
    }

    std::string      m_target; ///< 書き込み対象の項目パス (入れ子はドット区切り)。
    const JsonValue& m_value; ///< 書き込む JSON 値。
    bool             m_applied = false; ///< 値を適用済みなら true。
    std::string      m_error; ///< 最初に見つけたエラー。なければ空。
};

} // namespace fbzz::editor::ai
