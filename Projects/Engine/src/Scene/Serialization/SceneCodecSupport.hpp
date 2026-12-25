/// @file    SceneCodecSupport.hpp
/// @brief   シーンの保存・復元コーデックが共有する GameObject 参照の索引とリフレクタ。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SceneSerializer.cpp の匿名名前空間にあった定義を、領域別コーデックが読めるよう移した。振る舞いは変えていない。
#pragma once
#include <Core/Logger/Logger.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <toml++/toml.hpp>

namespace fbzz::renderer {
struct Mesh;
class ResourceManager;
} // namespace fbzz::renderer

namespace fbzz::scene {
struct TerrainComponent;
} // namespace fbzz::scene

namespace fbzz::scene::scene_codec {

/// @brief TOML のテーブルを文字列へ書き出す。保存済みの Script フィールドを保持するために使う。
std::string TomlTableToString(const toml::table& table);

/// @brief TomlTableToString で書いた文字列を読み戻す。空文字列と解析失敗は空のテーブルを返す。
toml::table TomlTableFromString(const std::string& text);

/// @note SceneSerializer が扱う Asset パスを、現在保存/読込している Scene の場所から解決する。
/// @note file_io はプロジェクトルートを知らないので、"Assets/..." をそのまま読むと
/// @note カレントディレクトリ次第で見失う。Scene が Assets 配下にある前提から逆算する。
std::string ResolveAssetDiskPathForScene(const std::string& scenePath, const std::string& assetPath);

/// @brief Play 用に複製する Scene で、未保存の地形配列を文書内の個体番号へ対応付けた表。
using PlayTerrainSnapshots = std::unordered_map<size_t, TerrainComponent>;

/// @note 実体は Scene/MeshResolver.cpp。実行中の meshPath 差し替えからも同じ解決を使うため、
/// @note ここから括り出してある。
/// @note resources == nullptr は «GPU リソースを作らない» 復元 (SceneSerializer::Load の resources が nullptr)。
/// @note メッシュは張らず、meshPath だけをコンポーネントに残す。
renderer::Mesh* ResolveMesh(const std::string& path, renderer::ResourceManager* resources);

/// @note instanceId → GameObject の索引。Scene::FindByGuid は線形探索なので、
/// @note 参照解決を GameObject ごとに呼ぶと全体で O(n^2) になる。
/// @note Scene へ常駐させないのは、同期漏れが「解決できない」ではなく
/// @note 「別のオブジェクトに解決される」形で出るため。ロード中だけ作って捨てる。
class GuidIndex {
public:
    /// @param[in] reportDuplicates 同じ instanceId が 2 つ以上あったらエラーとして出すか。
    /// @note 重複はシーンファイルの性質なので、報告はファイルを読んだ経路 1 回で足りる。
    /// @note ロード後に索引を作り直す場面 (複製など) で出し直すと、同じ 1 件が操作のたびに
    /// @note 並ぶだけで、新しいことは何も判らない。
    explicit GuidIndex(Scene& scene, bool reportDuplicates = true)
        : m_scene(scene), m_sceneGeneration(scene.GetRenderSceneGeneration())
    {
        AddRemaining(reportDuplicates);
    }

    /// @brief 追記した個体だけの索引を作る。ほかの個体は、参照に出てきたときに初めてまとめて入れる。
    /// @param[in] added 追記した個体。
    /// @note プレハブの参照は、ほとんどが自分の中で閉じている。1 つ生成するたびに数千個の GUID を表へ写すと、場面の始まりが数百 ms 延びる。
    /// @note 同じ instanceId の個体が前から居れば、全体の索引と同じく、そちらへ解決して報告する。
    GuidIndex(Scene& scene, std::span<const EntityID> added)
        : m_scene(scene), m_sceneGeneration(scene.GetRenderSceneGeneration())
    {
        std::unordered_set<std::string_view> addedIds;
        for (const EntityID id : added) {
            if (const GameObject* object = scene.GetGameObject(id)) {
                addedIds.insert(object->instanceId);
            }
        }
        for (GameObject& go : scene.GameObjects()) {
            if (addedIds.contains(go.instanceId)) {
                Add(go, true);
            }
        }
    }

    [[nodiscard]] GameObject* Find(const std::string& guid) const
    {
        auto it = m_objects.find(guid);
        if (it == m_objects.end() && !m_isComplete && !guid.empty()) {
            AddRemaining(false);
            it = m_objects.find(guid);
        }
        return it == m_objects.end() ? nullptr : it->second;
    }

    [[nodiscard]] uint64_t SceneGeneration() const { return m_sceneGeneration; }

private:
    /// @brief 1 個体を入れる。
    void Add(GameObject& go, bool reportDuplicates) const
    {
        if (go.instanceId.empty()) {
            return;
        }
        // emplace は先勝ちなので、重複した id の GameObject は辿れなくなり、
        // その id への参照はすべて先頭のオブジェクトへ解決される。
        // 新しい id を振って直しはしない — 参照は既に先頭を指しており、読み込みの
        // 副作用でシーンを書き換えると事故がそのまま保存される。両方の名前を出すまで。
        const auto [it, inserted] = m_objects.emplace(go.instanceId, &go);
        if (!inserted && reportDuplicates) {
            FBZZ_LOG_ERROR("SceneSerializer: duplicate instanceId %s "
                           "('%s' and '%s'). Every reference to it resolves to '%s'.",
                           go.instanceId.c_str(), it->second->name.c_str(),
                           go.name.c_str(), it->second->name.c_str());
        }
    }

    /// @brief まだ入れていない個体も含めて、シーンの全個体を入れる。
    void AddRemaining(bool reportDuplicates) const
    {
        m_isComplete = true;
        for (GameObject& go : m_scene.GameObjects()) {
            Add(go, reportDuplicates);
        }
    }

    Scene& m_scene; ///< 索引の元のシーン。
    mutable std::unordered_map<std::string, GameObject*> m_objects; ///< instanceId から引く個体。
    mutable bool m_isComplete = false; ///< シーンの全個体を入れ終えたか。
    uint64_t m_sceneGeneration = 0;
};

/// @note GameObject 参照とアセット参照を Scene の文脈で解決する書き込みリフレクタ。
/// @note 値型・リスト・入れ子スコープは util::TomlWriteReflector が受け持つ。
class SceneWriteReflector : public util::TomlWriteReflector {
public:
    /// @note GameObject 参照は EntityID (並び順の番号) ではなく instanceId で保存する。
    /// @note 番号は 1 つ増減しただけで以降が全部ずれ、しかも無効にならず別のオブジェクトを
    /// @note 指したまま有効になる。EntityID → instanceId の変換に Scene が要る。
    /// @note 挿入が先勝ちなのは従来の保存結果と一致させるため。
    explicit SceneWriteReflector(toml::table& table, const Scene* scene = nullptr)
        : util::TomlWriteReflector(table, false)
        , m_scene(scene)
    {
    }

    /// @note 基底の値型オーバーロードを派生スコープへ引き上げる (名前隠蔽の回避)。
    using util::TomlWriteReflector::Field;
    using util::TomlWriteReflector::ListField;

    void Field(const char* name, EntityID& v) override
    {
        Put(name, GuidOfEntity(v));
    }

    void Field(const char* name, EntityRef& value) override
    {
        Put(name, value.guid.empty() ? GuidOfEntity(value.id) : value.guid);
    }

    void ListField(const char* name, std::vector<EntityRef>& values) override
    {
        toml::array array;
        for (const auto& value : values) {
            array.push_back(value.guid.empty() ? GuidOfEntity(value.id) : value.guid);
        }
        Put(name, std::move(array));
    }

    void ObjectReferenceField(const char* name, ObjectReference& value) override
    {
        Put(name, GuidOfReference(value));
    }

    void ObjectReferenceListField(const char* name, std::vector<ObjectReference>& values) override
    {
        toml::array array;
        for (const ObjectReference& value : values) {
            array.push_back(GuidOfReference(value));
        }
        Put(name, std::move(array));
    }

    void ReferenceField(const char* name, ScriptSerializedReference& value) override
    {
        toml::table reference;
        reference.insert("type", value.type);
        toml::table fields;
        if (value.value) {
            SceneWriteReflector child(fields, m_scene);
            value.value->Reflect(child);
            value.preservedFieldsToml = TomlTableToString(fields);
        } else if (!value.preservedFieldsToml.empty()) {
            fields = TomlTableFromString(value.preservedFieldsToml);
        }
        reference.insert("fields", std::move(fields));
        Put(name, std::move(reference));
    }

private:
    /// @note 解決できない参照は空文字列。読み込み側は空を「未設定」として扱う。
    [[nodiscard]] std::string GuidOfEntity(EntityID id) const
    {
        if (!m_scene || !id.IsValid()) {
            return {};
        }
        const GameObject* go = m_scene->GetGameObject(id);
        return go ? go->instanceId : std::string{};
    }

    [[nodiscard]] std::string GuidOfReference(const ObjectReference& reference) const
    {
        return reference.guid;
    }

    const Scene* m_scene = nullptr;
};

/// @note 書き込み側と対称の読み込みリフレクタ。値型は util::TomlReadReflector が読み、
/// @note ここは GameObject 参照とアセット参照だけを Scene の文脈で解決する。
class SceneReadReflector : public util::TomlReadReflector {
public:
    /// @note guids が null の場合、GameObject 参照は解決されず無効のまま残る。
    /// @note 参照先がまだ生成されていない Pass 1 では正常な状態で、あとの解決パスが埋め直す。
    explicit SceneReadReflector(const toml::table& table, const GuidIndex* guids = nullptr)
        : util::TomlReadReflector(table)
        , m_guids(guids)
        , m_sceneGeneration(guids ? guids->SceneGeneration() : 0)
    {
    }

    /// @note 基底の値型オーバーロードを派生スコープへ引き上げる (名前隠蔽の回避)。
    using util::TomlReadReflector::Field;
    using util::TomlReadReflector::ListField;

    void Field(const char* name, EntityID& v) override
    {
        if (const toml::node* node = FindNode(name)) {
            v = EntityFromGuid(*node);
        }
    }

    void Field(const char* name, EntityRef& value) override
    {
        if (const toml::node* node = FindNode(name)) {
            value.guid = node->value_or(value.guid);
            value.id = EntityFromGuid(*node);
            value.sceneGeneration = m_sceneGeneration;
        }
    }

    void ListField(const char* name, std::vector<EntityRef>& values) override
    {
        const toml::array* array = FindArray(name);
        if (!array) {
            return;
        }
        values.clear();
        values.reserve(array->size());
        for (const auto& node : *array) {
            values.push_back(EntityRef{EntityFromGuid(node), node.value_or(std::string{}), m_sceneGeneration});
        }
    }

    void ObjectReferenceField(const char* name, ScriptObjectReference& value) override
    {
        const toml::node* node = FindNode(name);
        if (!node) {
            return;
        }
        value.guid = node->value_or(value.guid);
        value.id = EntityFromGuid(*node);
        value.sceneGeneration = m_sceneGeneration;
    }

    void ObjectReferenceListField(const char* name, std::vector<ScriptObjectReference>& values) override
    {
        const toml::array* array = FindArray(name);
        if (!array) {
            return;
        }
        values.clear();
        values.reserve(array->size());
        for (const auto& node : *array) {
            values.push_back(ObjectReference{node.value_or(std::string{}), EntityFromGuid(node), m_sceneGeneration});
        }
    }

    void ReferenceField(const char* name, ScriptSerializedReference& value) override
    {
        const toml::node* node = FindNode(name);
        const toml::table* reference = node ? node->as_table() : nullptr;
        if (!reference) {
            return;
        }
        value.type = (*reference)["type"].value_or(std::string{});
        const toml::table* fields = (*reference)["fields"].as_table();
        value.preservedFieldsToml = fields ? TomlTableToString(*fields) : std::string{};
        value.value = ScriptSerializableFactory::Create(value.type);
        if (value.value && fields) {
            SceneReadReflector child(*fields, m_guids);
            value.value->Reflect(child);
        }
    }

protected:
    [[nodiscard]] EntityID EntityFromGuid(const toml::node& node) const
    {
        if (!m_guids) {
            return EntityID::INVALID;
        }
        const std::string guid = node.value_or(std::string{});
        if (guid.empty()) {
            return EntityID::INVALID;
        }
        const GameObject* go = m_guids->Find(guid);
        return go ? go->GetID() : EntityID::INVALID;
    }

    const GuidIndex* m_guids = nullptr;
    uint64_t m_sceneGeneration = 0;
};

/// @note GameObject 参照だけを解決し直す読み込みリフレクタ。
/// @note 参照先が参照元より後ろに並ぶことがあるので 1 パスでは解決できない。patch 先の
/// @note アドレスも覚えられない (コンポーネントはローカル変数から ComponentArray へ move される)。
/// @note 全 GameObject を生成し終えてから参照フィールドだけを流し直すのが、追加の状態を
/// @note 持たずに済む唯一の形。
/// @note 値フィールドを無効化してあるのは「解決のためだけのパス」だと型で示すため。
class EntityRefResolveReflector : public SceneReadReflector {
public:
    explicit EntityRefResolveReflector(const toml::table& table, const GuidIndex* guids)
        : SceneReadReflector(table, guids)
    {
        SetResolveObjectReferences(true);
    }

    void Field(const char*, float&) override {}
    void Field(const char*, int&) override {}
    void Field(const char*, bool&) override {}
    void Field(const char*, math::Vector2&) override {}
    void Field(const char*, math::Vector3&) override {}
    void Field(const char*, math::Vector4&) override {}
    void Field(const char*, std::string&) override {}
    void Field(const char*, math::Quaternion&) override {}
    void Field(const char*, input::KeyCode&) override {}

    void ObjectReferenceField(const char* name, ObjectReference& value) override
    {
        SceneReadReflector::ObjectReferenceField(name, value);
        if (value.guid.empty()) {
            value.id = EntityID::INVALID;
            value.sceneGeneration = m_sceneGeneration;
        }
    }

    void ListField(const char*, std::vector<float>&) override {}
    void ListField(const char*, std::vector<int>&) override {}
    void ListField(const char*, std::vector<bool>&) override {}
    void ListField(const char*, std::vector<std::string>&) override {}
    void ListField(const char*, std::vector<math::Vector2>&) override {}
    void ListField(const char*, std::vector<math::Vector3>&) override {}
    void ListField(const char*, std::vector<math::Vector4>&) override {}

    /// @note 入れ子の Serializable は作り直さず、既にある実体の参照だけを解決する。
    /// @note 基底の実装はファクトリで作り直すので、Pass 1 で読んだオブジェクトが差し替わる。
    void ReferenceField(const char* name, ScriptSerializedReference& value) override
    {
        if (!value.value) {
            return;
        }
        const toml::node* node = FindNode(name);
        const toml::table* reference = node ? node->as_table() : nullptr;
        if (!reference) {
            return;
        }
        const toml::table* fields = (*reference)["fields"].as_table();
        if (!fields) {
            return;
        }

        EntityRefResolveReflector child(*fields, m_guids);
        value.value->Reflect(child);
    }
};

/// @brief 独自形式で読んだコンポーネントの反射対象にある GameObject 参照を復元する。
template<class T>
void ResolveReflectedComponentReferences(GameObject& go,
                                         const toml::table& gameObjectTable,
                                         const GuidIndex& guids,
                                         const char* key)
{
    const toml::table* componentTable = gameObjectTable[key].as_table();
    T* component = go.GetComponent<T>();
    if (!componentTable || !component) {
        return;
    }
    EntityRefResolveReflector reflector(*componentTable, &guids);
    component->Reflect(reflector);
}

} // namespace fbzz::scene::scene_codec
