/// @file    ManagedFieldRestore.hpp
/// @brief   保存済みの設定値を managed 個体の候補へ復元する共通の手順。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include "../Interop/ManagedFieldCodec.hpp"
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <string_view>
#include <vector>

namespace fbzz::scene {

class ManagedScriptAdapter;

namespace managed_detail {

/// @brief 内部用 (cs-internal) Script 型キーの接頭辞。
inline constexpr std::string_view kTypePrefix = "cs-internal:";

/// @brief 設定として宣言された欄だけを、候補個体へ WRITE_FIELD で書き戻す。
/// @param[in,out] runtime 書き込みを配送するランタイム。
/// @param[in,out] adapter 書き込み先の候補個体。
/// @param[in] descriptors 候補個体のフィールド定義。旧名 (previousKeys) も照合する。
/// @param[in] fields 復元する保存値。
/// @return 型の不一致や書き込みの失敗があれば false。
bool RestoreFields(ManagedScriptRuntime& runtime, ManagedScriptAdapter& adapter, const std::vector<ManagedFieldDescriptor>& descriptors,
                   const std::vector<ManagedFieldValue>& fields);

/// @brief 現在の個体が知らない保存済みキーを、書き出す表へそのまま残す。
/// @param[in] adapter 現在の個体。既知のキーと旧名を判定に使う。
/// @param[in] preservedToml 以前に保存された設定の TOML。空なら何もしない。
/// @param[in,out] fields 未知のキーを追加する先。
void PreserveUnknownFields(const ManagedScriptAdapter& adapter, std::string_view preservedToml, toml::table& fields);

/// @brief 保存された TOML から、設定欄ごとの値を読み出す。
/// @param[in] saved 保存済みの Script データ。
/// @param[in] descriptors 候補個体のフィールド定義。
/// @param[out] fields 読み出した値。
/// @return TOML が壊れている、または値が型に合わなければ false。
bool ReadSavedFields(const SerializedScriptData& saved, const std::vector<ManagedFieldDescriptor>& descriptors,
                     std::vector<ManagedFieldValue>& fields);

/// @brief 旧個体が知らない設定欄だけを、保存された TOML から読み出す。
/// @note 新世代で増えた欄は旧個体から値を取れず既定値に戻るため保存値を使う。旧個体が (旧名でも) 知る欄は未保存の編集を含む現在値を優先し、読まない。
/// @param[in] existing 置き換え前の個体。欄名と旧名 (previousKeys) を照合に使う。
/// @param[in] saved 保存済みの Script データ。
/// @param[in] descriptors 候補個体のフィールド定義。
/// @param[in,out] fields 読み出した値を末尾へ追加する先。
/// @return TOML が壊れている、または値が型に合わなければ false。
bool ReadSavedFieldsUnknownTo(const ManagedScriptAdapter& existing, const SerializedScriptData& saved,
                              const std::vector<ManagedFieldDescriptor>& descriptors, std::vector<ManagedFieldValue>& fields);

}

}
