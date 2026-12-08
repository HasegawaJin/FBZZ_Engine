/// @file    ComponentReflection.hpp
/// @brief   登録コンポーネントを名前で引き、反射フィールドを JSON 値で読み書きする Op 層の補助。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note component.* と node.delete の Operator が共有する。Inspector と AI バスが同じ Reflect() 宣言を通すため、JSON 変換は AI 層の JsonReflector に任せる。
#pragma once

#include <Editor/Ai/Serialization/Json.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace fbzz::scene { class GameObject; }

namespace fbzz::editor::component_reflection {

/// @brief コンポーネント名で引いた型の状態。
struct TypeState {
    bool known = false;       ///< コンポーネント名が登録済みの型として解決されたか。
    bool present = false;     ///< 対象の GameObject がこの型を持つか。
    bool addable = false;     ///< 登録上追加が許可され、既定構築とムーブが可能な型か。
    bool reflectable = false; ///< Reflect() を通してフィールドを扱えるか。
};

/// @brief 名前で型を引き、対象が持つか・追加できるか・反射できるかを返す。
/// @param[in] go 調べる対象の GameObject。
/// @param[in] componentName コンポーネントの型名。
/// @return 型の解決状態。
[[nodiscard]] TypeState Inspect(scene::GameObject& go, const std::string& componentName);

/// @brief 型を既定構築で追加する。既に持つ型・既定構築できない型は何もしない。
/// @param[in,out] go 追加先の GameObject。
/// @param[in] componentName 追加するコンポーネントの型名。
void AddByName(scene::GameObject& go, const std::string& componentName);

/// @brief 型を外す。未装着なら何もしない。
/// @param[in,out] go 外す対象の GameObject。
/// @param[in] componentName 外すコンポーネントの型名。
void RemoveByName(scene::GameObject& go, const std::string& componentName);

/// @brief 反射フィールドを JSON オブジェクトで返す。
/// @param[in] go 読む対象の GameObject。
/// @param[in] componentName コンポーネントの型名。
/// @return 型不明・未装着・非反射なら nullopt。
[[nodiscard]] std::optional<ai::JsonValue> ReadFields(scene::GameObject& go, const std::string& componentName);

/// @brief 反射フィールド 1 つを JSON 値で上書きする。
/// @param[out] errorMessage 失敗の理由。成功時は空。
/// @return 書けたら true。
bool WriteField(scene::GameObject& go, const std::string& componentName, const std::string& field,
                const ai::JsonValue& value, std::string& errorMessage);

/// @brief 公開コンポーネントを [{type, fields}] に写す。Hidden 型は含めない。
/// @param[in] go 写す対象の GameObject。
/// @param[in] observations true なら実行状態の観測値も含める。false は保存用の値だけ。
/// @return [{type, fields}] の JSON 配列。
[[nodiscard]] ai::JsonValue Snapshot(scene::GameObject& go, bool observations = false);

/// @brief AI へ公開してよい登録コンポーネント名か。Hidden 型は内部実装なので検索条件にも出さない。
/// @param[in] componentName 確かめるコンポーネントの型名。
/// @return 公開してよければ true。
[[nodiscard]] bool IsPublicName(std::string_view componentName);

/// @brief Snapshot の結果を go へ復元する。反射できない型は既定値だけ復元する。
/// @param[in,out] go 復元先の GameObject。
/// @param[in] snapshot Snapshot が返した JSON。
void Restore(scene::GameObject& go, const ai::JsonValue& snapshot);

/// @brief Sprite 参照として解釈できるのに、テクスチャのどの Sprite にも解決できない文字列か。
/// @param[in] reference 検査する参照文字列。
/// @return 解決できない Sprite 参照なら true。
/// @note 解決できない参照は書き込んでも静かにアトラス全面へ化けるため、書く前に弾く。sprites を持たない Single Texture の暗黙の 1 枚は解決できるものとして扱う。
[[nodiscard]] bool IsUnresolvedSpriteReference(const std::string& reference);

/// @brief 2 つの JSON 値が同じ大分類 (数値・真偽・文字列・配列・オブジェクト・null) か。
/// @param[in] a 比べる JSON 値。
/// @param[in] b 比べる JSON 値。
/// @return 大分類が同じなら true。
[[nodiscard]] bool SameJsonCategory(const ai::JsonValue& a, const ai::JsonValue& b);

} // namespace fbzz::editor::component_reflection
