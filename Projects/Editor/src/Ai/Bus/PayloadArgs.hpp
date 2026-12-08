/// @file    PayloadArgs.hpp
/// @brief   AI バスの payload の値を Operator の引数 (OpArgs) へ写す小さな補助。OperatorBinding::readArguments が使う。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 型の合わない値は「無かったこと」として読み、検証の文言は編集側が返す。ここは同じ寛容さで値を写すだけで、検証と文言は Operator の exec に置く (応答のエラーコード・文言を変えないため)。
#pragma once

#include "BusInternal.hpp"

#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/Op/EditorOperator.hpp>

#include <initializer_list>
#include <string_view>

namespace fbzz::editor::ai::bus {

/// @brief payload[key] が数値なら float として引数へ入れる。無い・数値でない値は入れない。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyFloat(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr && value->IsNumber()) {
        args.Set(name, static_cast<float>(value->AsNumber()));
    }
}

/// @brief payload[key] が数値なら int として引数へ入れる。無い・数値でない値は入れない。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
/// @note 整数として読めない小数は 0 になる (JsonValue::AsInt の規則)。
inline void CopyInt(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr && value->IsNumber()) {
        args.Set(name, value->AsInt());
    }
}

/// @brief payload[key] が存在するなら、整数として読んだ値 (読めなければ 0) を引数へ入れる。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyIntIfPresent(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr) {
        args.Set(name, value->AsInt());
    }
}

/// @brief payload[key] が存在するなら、真偽として読んだ値 (真偽でなければ false) を引数へ入れる。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyBoolIfPresent(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr) {
        args.Set(name, value->AsBool());
    }
}

/// @brief payload[key] を文字列として引数へ入れる。無い・文字列でない値は空文字列になる。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyString(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    args.Set(name, StringField(payload, key));
}

/// @brief payload[key] が長さ 3 の数値配列なら Vector3 として引数へ入れる。それ以外は入れない。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyVec3(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    math::Vector3 value;
    if (ReadVec3(payload, key, value)) {
        args.Set(name, value);
    }
}

/// @brief payload[key] が文字列のときだけ引数へ入れる。無い・文字列でない値は入れない (CopyString と違い空文字列にもしない)。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyStringIfString(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr && value->IsString()) {
        args.Set(name, value->AsString());
    }
}

/// @brief payload[key] があれば (null を含め) 構造化データとして引数へ入れる。型の検証は Operator が行う。
/// @param[in] payload AI バスの payload。
/// @param[in] key 読む payload のキー。
/// @param[in,out] args 値の書き込み先の引数。
/// @param[in] name 引数の名前。
inline void CopyData(const JsonValue& payload, const char* key, OpArgs& args, const char* name)
{
    if (const JsonValue* value = payload.Find(key); value != nullptr) {
        args.Set(name, JsonToOpData(*value));
    }
}

/// @brief CopyDeclaredArguments が Int / Bool の型違いをどう読むか。
enum class DeclaredArgumentMode {
    MatchingTypes,   ///< 型の合う値だけ入れ、合わないキーは無かったことにする (Animation / Fluid が使う)。
    CoerceIntAndBool ///< Int / Bool は型が合わなくても AsInt / AsBool で読んだ値を入れる。数値でない nodeId は 0 になる (bt.* が使う)。String は型が合うときだけ。
};

/// @brief Operator が宣言した引数のうち、payload に同名のキーがあるものを引数へ写す。
/// @param[in] op        引数の宣言 (名前と型) を持つ Operator。
/// @param[in] payload   AI バスの payload。
/// @param[out] args     写した先。
/// @param[in] mode      Int / Bool の型違いの扱い。
/// @param[in] skipNames 写さない引数名。バスが payload から別に扱うもの (node / dryRun 等)。
/// @note String / Float は型が合うときだけ入れる。Data は型を問わず (null も) 構造化データとして入れ、検証は Operator が行う。欠落・型違いの符号と文言は Operator の exec が持つので、ここでは検証しない。
inline void CopyDeclaredArguments(const EditorOperator& op, const JsonValue& payload, OpArgs& args,
                                  DeclaredArgumentMode mode = DeclaredArgumentMode::MatchingTypes,
                                  std::initializer_list<std::string_view> skipNames = {})
{
    const bool coerce = mode == DeclaredArgumentMode::CoerceIntAndBool;
    for (const OpParam& param : op.params) {
        const JsonValue* value = payload.Find(param.name.c_str());
        if (value == nullptr) {
            continue;
        }
        bool skipped = false;
        for (const std::string_view skip : skipNames) {
            skipped = skipped || skip == param.name;
        }
        if (skipped) {
            continue;
        }
        switch (param.type) {
        case OpParamType::String:
            if (value->IsString()) {
                args.Set(param.name, value->AsString());
            }
            break;
        case OpParamType::Bool:
            if (coerce || value->IsBool()) {
                args.Set(param.name, value->AsBool());
            }
            break;
        case OpParamType::Int:
            if (coerce || value->IsNumber()) {
                args.Set(param.name, value->AsInt());
            }
            break;
        case OpParamType::Float:
            if (value->IsNumber()) {
                args.Set(param.name, static_cast<float>(value->AsNumber()));
            }
            break;
        case OpParamType::Data:
            args.Set(param.name, JsonToOpData(*value));
            break;
        default:
            break;
        }
    }
}

} // namespace fbzz::editor::ai::bus
