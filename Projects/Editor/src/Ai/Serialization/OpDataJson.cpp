/// @file    OpDataJson.cpp
/// @brief   OpData と JsonValue の相互変換の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Editor/Ai/Serialization/OpDataJson.hpp>

#include <utility>

namespace fbzz::editor::ai {

JsonValue OpDataToJson(const OpData& data)
{
    switch (data.GetType()) {
    case OpData::Type::Null:
        return JsonValue(nullptr);
    case OpData::Type::Bool:
        return JsonValue(data.AsBool());
    case OpData::Type::Int:
        return JsonValue(data.AsInt64());
    case OpData::Type::Float:
        return JsonValue(data.AsDouble());
    case OpData::Type::String:
        return JsonValue(data.AsString());
    case OpData::Type::Vec3: {
        // 読んだ形をそのまま書き戻せるよう、引数側が受ける {x,y,z} で返す。
        const math::Vector3 vector = data.AsVec3();
        JsonValue object = JsonValue::MakeObject();
        object.Set("x", JsonValue(static_cast<double>(vector.x)));
        object.Set("y", JsonValue(static_cast<double>(vector.y)));
        object.Set("z", JsonValue(static_cast<double>(vector.z)));
        return object;
    }
    case OpData::Type::Array: {
        JsonValue array = JsonValue::MakeArray();
        for (const OpData& element : data.AsArray()) {
            array.Push(OpDataToJson(element));
        }
        return array;
    }
    case OpData::Type::Object: {
        JsonValue object = JsonValue::MakeObject();
        for (const OpData::Member& member : data.AsObject()) {
            object.Set(member.first, OpDataToJson(member.second));
        }
        return object;
    }
    }
    return JsonValue(nullptr);
}

OpData JsonToOpData(const JsonValue& value)
{
    switch (value.GetType()) {
    case JsonValue::Type::Null:
        return OpData();
    case JsonValue::Type::Bool:
        return OpData(value.AsBool());
    case JsonValue::Type::Number: {
        // 整数と小数を区別したまま運ぶ。区別を落とすと 1 と 1.0 が往復で入れ替わる。
        if (value.IsInteger()) {
            return OpData(value.AsInt64());
        }
        return OpData(value.AsNumber());
    }
    case JsonValue::Type::String:
        return OpData(value.AsString());
    case JsonValue::Type::Array: {
        OpData array = OpData::MakeArray();
        for (const JsonValue& element : value.AsArray()) {
            array.Push(JsonToOpData(element));
        }
        return array;
    }
    case JsonValue::Type::Object: {
        OpData object = OpData::MakeObject();
        for (const JsonValue::Member& member : value.AsObject()) {
            object.Set(member.first, JsonToOpData(member.second));
        }
        return object;
    }
    }
    return OpData();
}

OpResult OkJson(const JsonValue& value)
{
    return OpResult::Data(JsonToOpData(value));
}

JsonValue ResultJson(const OpResult& result)
{
    return OpDataToJson(result.data);
}

} // namespace fbzz::editor::ai
