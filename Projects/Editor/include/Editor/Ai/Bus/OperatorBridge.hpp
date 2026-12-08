/// @file    OperatorBridge.hpp
/// @brief   OperatorRegistry を Editor Command Bus (AI / MCP) へ公開する薄い変換層。
/// @author  Hasegawa Jin
/// @date    2026-08-22
///
/// @note 従来は EditorBusDispatcher の if/else・TypeScript 側の zod スキーマ・ドキュメントの 3 箇所へ機能ごとに書いており、経路間で結果が食い違う事故が繰り返し起きていた。ここは editor.op.list / editor.op.invoke の 2 種のみを公開し、操作そのものの正本は OperatorRegistry。
/// @see Docs/design/editor-operator-model.md
#pragma once
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <string>

namespace fbzz::editor { struct EditorContext; }

namespace fbzz::editor::ai {

/// @note 結果は Operator と同じ OpResult。成功の値 (wire の result) は data に載る。

/// 1 つの JSON 値を、宣言された引数として検査して OpArgs へ入れる。
/// @param[in] param 引数の宣言。
/// @param[in] value 呼び出し側が渡した JSON。[x,y,z] と {x,y,z} の Vec3、整数として正確な小数の int を受ける。
/// @param[in,out] out 検査を通った値を追加する先。失敗時は変更しない。
/// @param[out] error 失敗の理由。
/// @note editor.op.invoke の args と、Operator を呼ぶ薄いバスの口 (OperatorBackedHandlers) が同じ型検査を通るようにここへ 1 つだけ置く。
[[nodiscard]] bool ReadJsonOpArg(const OpParam& param, const JsonValue& value, OpArgs& out, std::string& error);

/// editor.op.list — 登録済み操作の目録を返す (Query)。
/// payload: { search?: string, category?: string, includeUnavailable?: bool }
/// 各項目に poll の評価結果 (available) を含める。
/// @note available=false の操作も既定で返す。「存在しない」と「今は使えない」を AI が区別できるようにするため。
OpResult ListOperators(editor::EditorContext& context, const JsonValue& payload);

/// editor.op.invoke — 操作を 1 つ実行する (Command)。
/// payload: { id: string, args?: object }
/// dryRun のときは実行せず、引数検証と実行可否の判定だけを返す。
OpResult InvokeOperator(editor::EditorContext& context,
                                    const JsonValue&       payload,
                                    bool                   dryRun);

/// editor.op.query — Query 操作だけを実行して結果データを返す (Query)。
/// payload: { id: string, args?: object }
/// @note editor.op.invoke は write 権限のツールとして公開されるため、読むだけの操作までそこに閉じ込めると read 権限の AI が 1 つも呼べなくなる。kind == Query 以外はここで拒否するので書き込みの抜け道にはならない。
OpResult QueryOperator(editor::EditorContext& context, const JsonValue& payload);

} // namespace fbzz::editor::ai
