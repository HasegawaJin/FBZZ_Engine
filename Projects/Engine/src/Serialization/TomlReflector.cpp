/// @file    TomlReflector.cpp
/// @brief   TOML リフレクタの値型変換とスコープ管理。
/// @author  Hasegawa Jin
/// @date    2026-08-23
#include <Engine/Serialization/TomlReflector.hpp>
#include <Core/Logger/Logger.hpp>
#include <sstream>
#include <Engine/Asset/VFX/Particles/ParticleEmitterAssetCodec.hpp>
#include <limits>

/// @note カーブ / グラデーションの TOML 表現は .vfx と .scene で既に 1 つに統一されているため、
/// @note ここで別形式を作ると同じ型なのに出どころによって読めるファイルと読めないファイルが生まれる。
namespace fbzz::util {

namespace {


/// @note 数値ノードを double として読む。TOML は 1.0 を整数 1 として書き戻すことがあり、
/// @note double だけを見ると SetFloat(1.0f) → GetFloat() が既定値へ落ちる。
[[nodiscard]] bool ReadNumber(const toml::node& node, double& out)
{
    if (const auto asDouble = node.value<double>()) {
        out = *asDouble;
        return true;
    }
    if (const auto asInt = node.value<int64_t>()) {
        out = static_cast<double>(*asInt);
        return true;
    }
    return false;
}

[[nodiscard]] float ElementAsFloat(const toml::node& node, float fallback)
{
    double value = 0.0;
    return ReadNumber(node, value) ? static_cast<float>(value) : fallback;
}

enum class Int32ReadResult {
    INVALID,
    VALID,
    OUT_OF_RANGE,
};

[[nodiscard]] Int32ReadResult ReadInt32(const toml::node& node, int& out)
{
    const auto value = node.value<int64_t>();
    if (!value) {
        return Int32ReadResult::INVALID;
    }
    if (*value < (std::numeric_limits<int>::min)()
        || *value > (std::numeric_limits<int>::max)()) {
        out = (std::numeric_limits<int>::min)();
        return Int32ReadResult::OUT_OF_RANGE;
    }
    out = static_cast<int>(*value);
    return Int32ReadResult::VALID;
}

/// @note 配列から先頭 N 要素を float として取り出す。要素数が足りなければ既定値を返す。
template<std::size_t N>
[[nodiscard]] bool ReadFloats(const toml::array* array, float (&out)[N])
{
    if (!array || array->size() < N) {
        return false;
    }
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = ElementAsFloat(array->at(i), out[i]);
    }
    return true;
}

template<typename Element, typename Convert>
[[nodiscard]] toml::array MakeArray(const std::vector<Element>& values, Convert&& convert)
{
    toml::array array;
    for (const auto& value : values) {
        array.push_back(convert(value));
    }
    return array;
}

} // namespace

/// @name 値型 ⇔ TOML 配列

toml::array Vec2ToArr(const math::Vector2& v)
{
    return toml::array{ static_cast<double>(v.x), static_cast<double>(v.y) };
}

toml::array Vec3ToArr(const math::Vector3& v)
{
    return toml::array{ static_cast<double>(v.x), static_cast<double>(v.y),
                        static_cast<double>(v.z) };
}

toml::array Vec4ToArr(const math::Vector4& v)
{
    return toml::array{ static_cast<double>(v.x), static_cast<double>(v.y),
                        static_cast<double>(v.z), static_cast<double>(v.w) };
}

toml::array QuatToArr(const math::Quaternion& q)
{
    return toml::array{ static_cast<double>(q.x), static_cast<double>(q.y),
                        static_cast<double>(q.z), static_cast<double>(q.w) };
}

math::Vector2 ArrToVec2(const toml::array* a, math::Vector2 def)
{
    float values[2] = { def.x, def.y };
    if (!ReadFloats(a, values)) {
        return def;
    }
    return { values[0], values[1] };
}

math::Vector3 ArrToVec3(const toml::array* a, math::Vector3 def)
{
    float values[3] = { def.x, def.y, def.z };
    if (!ReadFloats(a, values)) {
        return def;
    }
    return { values[0], values[1], values[2] };
}

math::Vector4 ArrToVec4(const toml::array* a, math::Vector4 def)
{
    float values[4] = { def.x, def.y, def.z, def.w };
    if (!ReadFloats(a, values)) {
        return def;
    }
    return { values[0], values[1], values[2], values[3] };
}

math::Quaternion ArrToQuat(const toml::array* a, math::Quaternion def)
{
    float values[4] = { def.x, def.y, def.z, def.w };
    if (!ReadFloats(a, values)) {
        return def;
    }
    return { values[0], values[1], values[2], values[3] };
}


void TomlWriteReflector::Field(const char* name, input::KeyCode& value)
{
    Put(name, std::string(input::KEY_CODE_TABLE.ToString(value, "Unknown")));
}

void TomlReadReflector::Field(const char* name, input::KeyCode& value)
{
    if (const auto* node = FindNode(name)) {
        if (const auto text = node->value<std::string>()) {
            value = input::KEY_CODE_TABLE.FromStringOr(*text, input::KeyCode::SPACE);
        }
        else if (const auto number = node->value<int64_t>(); number && *number >= 0 && *number <= 255)
            value = static_cast<input::KeyCode>(*number);
    }
}

void TomlWriteReflector::AssetField(const char* name, scene::ScriptAssetReference& value, scene::ScriptAssetType)
{
    if (value.guid.empty() && !value.path.empty()) {
        value.SetPath(value.path);
    }
    Put(name, toml::table{{"guid", value.guid}, {"path", value.path}});
}

void TomlReadReflector::AssetField(const char* name, scene::ScriptAssetReference& value, scene::ScriptAssetType)
{
    const auto* node = FindNode(name);
    if (!node) {
        return;
    }
    if (const auto* table = node->as_table()) {
        value.guid = (*table)["guid"].value_or(std::string{});
        value.path = (*table)["path"].value_or(std::string{});
    } else if (const auto path = node->value<std::string>()) {
        // 以前の DataAsset は path 文字列だけを保存していた。
        value.Clear();
        value.SetPath(*path);
    }
}

void TomlWriteReflector::AssetListField(const char* name, std::vector<scene::ScriptAssetReference>& values, scene::ScriptAssetType)
{
    toml::array array;
    for (auto& value : values) {
        if (value.guid.empty() && !value.path.empty()) {
            value.SetPath(value.path);
        }
        array.push_back(toml::table{{"guid", value.guid}, {"path", value.path}});
    }
    Put(name, std::move(array));
}

void TomlReadReflector::AssetListField(const char* name, std::vector<scene::ScriptAssetReference>& values, scene::ScriptAssetType)
{
    const auto* array = FindArray(name);
    if (!array) {
        return;
    }
    std::vector<scene::ScriptAssetReference> result;
    for (const auto& node : *array) {
        scene::ScriptAssetReference value;
        if (const auto* table = node.as_table()) {
            value.guid = (*table)["guid"].value_or(std::string{});
            value.path = (*table)["path"].value_or(std::string{});
        } else if (const auto path = node.value<std::string>()) value.SetPath(*path);
        else {
            FBZZ_LOG_WARN("Invalid asset reference list: %s", name);
            return;
        }
        result.push_back(std::move(value));
    }
    values = std::move(result);
}

void TomlWriteReflector::ReferenceField(const char* name, scene::ScriptSerializedReference& value)
{
    toml::table fields;
    if (value.value) {
        TomlWriteReflector child(fields);
        value.value->Reflect(child);
        std::ostringstream text;
        text << fields;
        value.preservedFieldsToml = text.str();
    } else if (!value.preservedFieldsToml.empty()) {
        auto parsed = toml::parse(value.preservedFieldsToml);
        if (parsed) {
            fields = std::move(parsed.table());
        }
    }
    Put(name, toml::table{{"type", value.type}, {"fields", std::move(fields)}});
}

void TomlReadReflector::ReferenceField(const char* name, scene::ScriptSerializedReference& value)
{
    const auto* node = FindNode(name);
    const auto* reference = node ? node->as_table() : nullptr;
    if (!reference) {
        return;
    }
    value.type = (*reference)["type"].value_or(std::string{});
    const auto* fields = (*reference)["fields"].as_table();
    std::ostringstream text;
    if (fields) {
        text << *fields;
    }
    value.preservedFieldsToml = text.str();
    value.value = scene::ScriptSerializableFactory::Create(value.type);
    if (value.value && fields) {
        TomlReadReflector child(*fields);
        value.value->Reflect(child);
    }
}

/// @name 反射フィールドから TOML への書き出し

void TomlWriteReflector::Field(const char* name, renderer::ParticleCurve& v)
{
    Put(name, asset::SerializeParticleCurve(v));
}

void TomlWriteReflector::Field(const char* name, renderer::ParticleGradient& v)
{
    Put(name, asset::SerializeParticleGradient(v));
}

void TomlWriteReflector::UInt32Field(const char* name, uint32_t& v)
{
    Put(name, static_cast<int64_t>(v));
}

void TomlWriteReflector::DoubleField(const char* name, double& v)
{
    Put(name, v);
}

void TomlWriteReflector::UInt32ListField(const char* name, std::vector<uint32_t>& values)
{
    Put(name, MakeArray(values, [](uint32_t v) { return static_cast<int64_t>(v); }));
}

/// @note 0 以上 UINT32_MAX 以下の整数だけを受け付ける。範囲外・整数でない値は現在の値を残す。
void TomlReadReflector::DoubleField(const char* name, double& v)
{
    const toml::node* node = FindNode(name);
    double value = 0.0;
    if (node && ReadNumber(*node, value)) {
        v = value;
    }
    else if (node) {
        NoteMismatch(name, "number");
    }
}

void TomlReadReflector::UInt32Field(const char* name, uint32_t& v)
{
    const toml::node* node = FindNode(name);
    if (!node) {
        return;
    }
    const auto value = node->value<int64_t>();
    if (value && *value >= 0 && *value <= static_cast<int64_t>((std::numeric_limits<uint32_t>::max)())) {
        v = static_cast<uint32_t>(*value);
    }
    else {
        NoteMismatch(name, "integer in uint32 range");
    }
}

void TomlReadReflector::UInt32ListField(const char* name, std::vector<uint32_t>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        const auto value = node.value<int64_t>();
        const bool valid = value && *value >= 0 && *value <= static_cast<int64_t>((std::numeric_limits<uint32_t>::max)());
        if (!valid) {
            NoteElementMismatch(name, index, "integer in uint32 range");
        }
        values.push_back(valid ? static_cast<uint32_t>(*value) : 0u);
        ++index;
    }
}

void TomlWriteReflector::ListField(const char* name, std::vector<float>& values)
{
    Put(name, MakeArray(values, [](float v) { return static_cast<double>(v); }));
}

void TomlWriteReflector::ListField(const char* name, std::vector<int>& values)
{
    Put(name, MakeArray(values, [](int v) { return static_cast<int64_t>(v); }));
}

void TomlWriteReflector::ListField(const char* name, std::vector<bool>& values)
{
    // `vector<bool>` だけ MakeArray を通さない。プロキシ参照を返す特殊化のため、
    // const auto& で受けた要素をそのまま push_back できない。
    toml::array array;
    for (const bool value : values) {
        array.push_back(value);
    }
    Put(name, std::move(array));
}

void TomlWriteReflector::ListField(const char* name, std::vector<std::string>& values)
{
    Put(name, MakeArray(values, [](const std::string& v) { return v; }));
}

void TomlWriteReflector::ListField(const char* name, std::vector<math::Vector2>& values)
{
    Put(name, MakeArray(values, [](const math::Vector2& v) { return Vec2ToArr(v); }));
}

void TomlWriteReflector::ListField(const char* name, std::vector<math::Vector3>& values)
{
    Put(name, MakeArray(values, [](const math::Vector3& v) { return Vec3ToArr(v); }));
}

void TomlWriteReflector::ListField(const char* name, std::vector<math::Vector4>& values)
{
    Put(name, MakeArray(values, [](const math::Vector4& v) { return Vec4ToArr(v); }));
}

void TomlWriteReflector::BeginObject(const char* name)
{
    // 親へ空テーブルを先に挿入し、その実体を書き込み先として積む。構築し終えてから move で
    // 挿入する方式だと、構築中に子のアドレスを保持できずスタックに積めない。
    auto [iterator, inserted] =
        Current().insert_or_assign(PersistentKey(name), toml::table{});
    toml::table* child = iterator->second.as_table();
    // 挿入直後なので as_table() は必ず成功する。防御的に親を積み直して破綻を避ける。
    m_stack.push_back(child ? child : &Current());
}

void TomlWriteReflector::EndObject()
{
    // ルート (最初の 1 枚) は決して pop しない。
    if (m_stack.size() > 1) {
        m_stack.pop_back();
    }
}

std::size_t TomlWriteReflector::BeginObjectList(const char* name, std::size_t count)
{
    auto [iterator, inserted] =
        Current().insert_or_assign(PersistentKey(name), toml::array{});
    m_listStack.push_back(iterator->second.as_array());
    // 書き込みは要素数を変えない
    return count;
}

void TomlWriteReflector::BeginObjectElement(std::size_t index)
{
    (void)index;
    toml::array* array = m_listStack.empty() ? nullptr : m_listStack.back();
    if (!array) {
        m_stack.push_back(&Current());
        return;
    }

    array->push_back(toml::table{});
    toml::table* element = array->back().as_table();
    m_stack.push_back(element ? element : &Current());
}

std::size_t TomlWriteReflector::EndObjectList()
{
    if (!m_listStack.empty()) {
        m_listStack.pop_back();
    }
    // 永続化は要素を削除しない
    return NO_REMOVE;
}

/// @name TOML から反射フィールドへの読み戻し

const toml::node* TomlReadReflector::FindNode(const char* fallback) const
{
    const toml::table* table = Current();
    // 欠損スコープの内側
    if (!table) {
        return nullptr;
    }
    if (const toml::node* node = table->get(PersistentKey(fallback))) {
        return node;
    }
    for (const std::string& key : PreviousFieldKeys())
        if (const toml::node* node = table->get(key)) {
            return node;
        }
    return nullptr;
}

const toml::array* TomlReadReflector::FindArray(const char* fallback) const
{
    const toml::node* node = FindNode(fallback);
    const toml::array* array = node ? node->as_array() : nullptr;
    if (node && !array) {
        NoteMismatch(fallback, "array");
    }
    return array;
}

void TomlReadReflector::Field(const char* name, float& v)
{
    const toml::node* node = FindNode(name);
    double value = 0.0;
    if (node && ReadNumber(*node, value)) {
        v = static_cast<float>(value);
    }
    else if (node) {
        NoteMismatch(name, "number");
    }
}

void TomlReadReflector::Field(const char* name, int& v)
{
    if (const toml::node* node = FindNode(name)) {
        const Int32ReadResult result = ReadInt32(*node, v);
        if (result == Int32ReadResult::OUT_OF_RANGE) {
            FBZZ_LOG_WARN("TOML integer field '%s' is outside signed 32-bit range", name);
        }
        if (result != Int32ReadResult::VALID) {
            NoteMismatch(name, "integer in int32 range");
        }
    }
}

void TomlReadReflector::Field(const char* name, bool& v)
{
    if (const toml::node* node = FindNode(name)) {
        if (!node->is_boolean()) {
            NoteMismatch(name, "boolean");
        }
        v = node->value_or(v);
    }
}

/// @note codec 側は「キーが無ければ何もしない」ため、欠損スコープでも既定値が残る。
void TomlReadReflector::Field(const char* name, renderer::ParticleCurve& v)
{
    if (const toml::table* table = Current()) {
        asset::DeserializeParticleCurve(*table, PersistentKey(name), v);
    }
}

void TomlReadReflector::Field(const char* name, renderer::ParticleGradient& v)
{
    if (const toml::table* table = Current()) {
        asset::DeserializeParticleGradient(*table, PersistentKey(name), v);
    }
}

void TomlReadReflector::Field(const char* name, std::string& v)
{
    if (const toml::node* node = FindNode(name)) {
        if (!node->is_string()) {
            NoteMismatch(name, "string");
        }
        v = node->value_or(v);
    }
}

void TomlReadReflector::ListField(const char* name, std::vector<float>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        double number = 0.0;
        if (!ReadNumber(node, number)) {
            NoteElementMismatch(name, index, "number");
        }
        values.push_back(ElementAsFloat(node, 0.0f));
        ++index;
    }
}

void TomlReadReflector::ListField(const char* name, std::vector<int>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    bool outOfRange = false;
    std::size_t index = 0;
    for (const auto& node : *array) {
        int value = 0;
        const Int32ReadResult result = ReadInt32(node, value);
        outOfRange = result == Int32ReadResult::OUT_OF_RANGE || outOfRange;
        if (result != Int32ReadResult::VALID) {
            NoteElementMismatch(name, index, "integer in int32 range");
        }
        values.push_back(value);
        ++index;
    }
    if (outOfRange)
        FBZZ_LOG_WARN("TOML integer list field '%s' contains values outside signed 32-bit range", name);
}

void TomlReadReflector::ListField(const char* name, std::vector<bool>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        if (!node.is_boolean()) {
            NoteElementMismatch(name, index, "boolean");
        }
        values.push_back(node.value_or(false));
        ++index;
    }
}

void TomlReadReflector::ListField(const char* name, std::vector<std::string>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        if (!node.is_string()) {
            NoteElementMismatch(name, index, "string");
        }
        values.push_back(node.value_or(std::string{}));
        ++index;
    }
}

void TomlReadReflector::ListField(const char* name, std::vector<math::Vector2>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        if (!node.is_array()) {
            NoteElementMismatch(name, index, "array");
        }
        values.push_back(ArrToVec2(node.as_array()));
        ++index;
    }
}

void TomlReadReflector::ListField(const char* name, std::vector<math::Vector3>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        if (!node.is_array()) {
            NoteElementMismatch(name, index, "array");
        }
        values.push_back(ArrToVec3(node.as_array()));
        ++index;
    }
}

void TomlReadReflector::ListField(const char* name, std::vector<math::Vector4>& values)
{
    const toml::array* array = FindArray(name);
    if (!array) {
        return;
    }
    values.clear();
    values.reserve(array->size());
    std::size_t index = 0;
    for (const auto& node : *array) {
        if (!node.is_array()) {
            NoteElementMismatch(name, index, "array");
        }
        values.push_back(ArrToVec4(node.as_array()));
        ++index;
    }
}

void TomlReadReflector::BeginObject(const char* name)
{
    const toml::node* node = FindNode(name);
    // 見つからなければ nullptr を積む。以降の Field は読み込み元が無いため何もせず、
    // 呼び出し側の既定値がそのまま残る (欠損スコープ)。スコープ対は必ず EndObject と
    // 釣り合う必要があるため、積まずに抜けると EndObject でスタックが破綻する。
    const toml::table* table = node ? node->as_table() : nullptr;
    if (node && table == nullptr) {
        NoteMismatch(name, "table");
    }
    m_stack.push_back(table);
    m_path.push_back(PersistentKey(name));
}

void TomlReadReflector::EndObject()
{
    if (m_stack.size() > 1) {
        m_stack.pop_back();
    }
    if (!m_path.empty()) {
        m_path.pop_back();
    }
}

void TomlReadReflector::NoteMismatch(const char* name, const char* expected) const
{
    Note(name[0] != '\0' ? std::string(PersistentKey(name)) : std::string{}, std::string("expected ") + expected);
}

void TomlReadReflector::NoteElementMismatch(const char* name, std::size_t index, const char* expected) const
{
    Note(std::string(PersistentKey(name)) + "[" + std::to_string(index) + "]", std::string("expected ") + expected);
}

void TomlReadReflector::ReportInvalidValue(const char* name, std::string_view detail)
{
    Note(std::string(PersistentKey(name)), "unknown name '" + std::string(detail) + "'");
}

void TomlReadReflector::Note(const std::string& key, const std::string& message) const
{
    if (!m_recordMismatches) {
        return;
    }
    std::string path;
    for (const std::string& scope : m_path) {
        if (!path.empty()) {
            path += '.';
        }
        path += scope;
    }
    if (!key.empty()) {
        if (!path.empty()) {
            path += '.';
        }
        path += key;
    }
    m_mismatches.push_back(path + ": " + message);
}

std::size_t TomlReadReflector::BeginObjectList(const char* name, std::size_t count)
{
    (void)count;
    const toml::array* array = FindArray(name);
    m_listStack.push_back(array);
    m_listNames.push_back(PersistentKey(name));
    // 保存されていた要素数を返す。呼び出し側はこの値で vector を resize する。
    // 配列が無い場合は 0 を返し、既存要素を消す (ファイルの内容を正とする)。
    return array ? array->size() : 0u;
}

void TomlReadReflector::BeginObjectElement(std::size_t index)
{
    const toml::array* array = m_listStack.empty() ? nullptr : m_listStack.back();
    const std::string element = (m_listNames.empty() ? std::string{} : m_listNames.back())
        + "[" + std::to_string(index) + "]";
    m_path.push_back(element);
    if (!array || index >= array->size()) {
        m_stack.push_back(nullptr);
        return;
    }
    const toml::table* table = array->at(index).as_table();
    if (table == nullptr) {
        NoteMismatch("", "table");
    }
    m_stack.push_back(table);
}

std::size_t TomlReadReflector::EndObjectList()
{
    if (!m_listStack.empty()) {
        m_listStack.pop_back();
    }
    if (!m_listNames.empty()) {
        m_listNames.pop_back();
    }
    return NO_REMOVE;
}

} // namespace fbzz::util
