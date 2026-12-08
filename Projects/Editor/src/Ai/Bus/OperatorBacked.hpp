/// @file    OperatorBacked.hpp
/// @brief   AI バスの型を Operator へ委ねる対応表の型と登録関数。各領域のハンドラーファイルが自分の表を持って登録する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 編集の実体 (検証・command の組み立て・実行) は Operator にだけ置く。バス側は payload のキーを Operator の引数名へ写すだけ。
/// @note 手順は .claude/skills/add-bus-command/SKILL.md。
#pragma once

#include "BusInternal.hpp"

#include <span>
#include <string_view>

namespace fbzz::editor {
class OperatorRegistry;
struct EditorOperator;
} // namespace fbzz::editor

namespace fbzz::editor::ai::bus {

/// @brief バスの payload のキーと、Operator の引数名の対応 1 件。
struct OperatorArgBinding {
    const char* payloadKey; ///< payload に書かれるキー (MCP 契約の引数名)。
    const char* parameter;  ///< Operator が宣言している引数名。
};

/// @brief その型の Operator を登録する関数。エディター本体と同じ関数を渡す (定義を 1 つに保つ)。
using OperatorRegisterFn = void (*)(OperatorRegistry& registry);

/// @brief payload を Operator の引数へ写す関数。表の対応だけで写せない型 (配列の展開・既定値の補完など) が使う。
/// @param[out] err 失敗時のエラー。
/// @return 写せたら true。
using OperatorArgReader = bool (*)(const editor::EditorContext& ctx, const EditorOperator& op, const JsonValue& payload,
                                   OpArgs& args, OpResult& err);

/// @brief バスの型 1 つと、それが呼ぶ Operator の対応。
/// @note Undo 可能な型 (AddOperatorBuilders) は deferredApply を宣言した Operator を指す。
///       Operator は作った対象の instanceId を data["createdId"] に、適用前に分かる副作用を data["detail"] に載せる。バスはそれを応答の id と detail へ写す。
struct OperatorBinding {
    std::string_view                    busType;                 ///< バスの型名 (payload.t)。
    std::string_view                    operatorId;              ///< 呼ぶ Operator の ID。
    std::span<const OperatorArgBinding> arguments;               ///< payload のキーから Operator の引数への対応。
    OperatorRegisterFn                  registerOperators;       ///< エディターの登録簿に無い文脈 (テスト・起動途中) で同じ Operator を作る関数。
    const char*                         noChangeMessage = nullptr; ///< 変化なしを NO_CHANGE として返すときの文言の前半。nullptr なら COMMAND_FAILED。
    const char*                         noChangeKey = nullptr;     ///< noChangeMessage の後ろへ付ける payload の値のキー。
    OperatorArgReader                   readArguments = nullptr;   ///< 非 null なら arguments の代わりにこれで写す。
    bool                                returnsCreatedId = false;  ///< 応答に作った対象の id を含めるか。
    bool                                transactional = false;     ///< AddOperatorCommands の型を editor.transaction でも使えるようにするか。true なら Operator は deferredApply を宣言し、transaction では Build の未適用 command を束ねる。
};

/// @brief Undo 可能な型として登録する。Operator::Build の未適用 command を返し、適用・dryRun・transaction は Dispatcher が行う。
/// @param[in,out] table 登録先の表。
/// @param[in] bindings 登録する型と Operator の対応。
void AddOperatorBuilders(BusHandlerTable& table, std::span<const OperatorBinding> bindings);

/// @brief 直接実行の型として登録する。dryRun は CanInvoke の判定だけ返し、本実行は Invoke の data を応答にする。
/// @param[in,out] table 登録先の表。
/// @param[in] bindings 登録する型と Operator の対応。
/// @note Undo を残さない操作 (再生制御・シーンの開閉・取り込み等) に使う。transactional の型は、直接実行でも Undo を残す (Invoke が command を履歴へ積む)。
void AddOperatorCommands(BusHandlerTable& table, std::span<const OperatorBinding> bindings);

} // namespace fbzz::editor::ai::bus
