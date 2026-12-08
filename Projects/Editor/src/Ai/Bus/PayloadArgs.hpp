/// @file    PayloadArgs.hpp
/// @brief   AI バスの payload の値を Operator の引数 (OpArgs) へ写す小さな補助。OperatorBinding::readArguments が使う。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 従来のハンドラーは型の合わない値を「無かったこと」として読み、検証の文言は編集側が返していた。ここは同じ寛容さで値を写すだけで、検証と文言は Operator の exec に置く (応答のエラーコード・文言を変えないため)。
#pragma once

#include "BusInternal.hpp"

#include <Editor/Op/EditorOperator.hpp>

namespace fbzz::editor::ai::bus {

/// @brief payload[key] が数値なら float として引数へ入れる。無い・数値でない値は入れない。
inline void CopyFloat(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr && value->IsNumber()) {
        args.Set(name, static_cast<float>(value->AsNumber()));
    }
}

/// @brief payload[key] が数値なら int として引数へ入れる。無い・数値でない値は入れない。
/// @note 整数として読めない小数は 0 になる (従来の JsonValue::AsInt と同じ)。
inline void CopyInt(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr && value->IsNumber()) {
        args.Set(name, value->AsInt());
    }
}

/// @brief payload[key] が存在するなら、整数として読んだ値 (読めなければ 0) を引数へ入れる。
inline void CopyIntIfPresent(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr) {
        args.Set(name, value->AsInt());
    }
}

/// @brief payload[key] が存在するなら、真偽として読んだ値 (真偽でなければ false) を引数へ入れる。
inline void CopyBoolIfPresent(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr) {
        args.Set(name, value->AsBool());
    }
}

/// @brief payload[key] を文字列として引数へ入れる。無い・文字列でない値は空文字列になる。
inline void CopyString(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    args.Set(name, StringField(payload, key));
}

/// @brief payload[key] が長さ 3 の数値配列なら Vector3 として引数へ入れる。それ以外は入れない。
inline void CopyVec3(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    math::Vector3 value;
    if (ReadVec3(payload, key, value)) {
        args.Set(name, value);
    }
}

} // namespace fbzz::editor::ai::bus
