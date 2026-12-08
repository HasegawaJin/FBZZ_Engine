/// @file    BusContractGenerator.hpp
/// @brief   Command Bus の登録表から、MCP 側 (TypeScript) が読む型名の一覧ファイルを生成する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
///
/// @note 型名・種別・transaction 可否は C++ の登録 (BusHandlerTable) が正本。TypeScript 側へ手で写すと、足し忘れが «MCP のツールは有るのに UNKNOWN_COMMAND» になるため、登録表から機械的に出して Projects/EditorMcp/src/generated/ へ置く。
/// @note 引数ごとの検証 (zod スキーマ) は生成しない。ハンドラーが JSON を直接読んでおり、引数の宣言が C++ 側に無いため (Operator の引数は editor.op.list が実行時に返す)。
#pragma once
#include <string>
#include <vector>

namespace fbzz::editor::ai {

/// @brief 登録表の 1 件分の記述。
struct BusTypeDescriptor {
    std::string type;                ///< 要求の payload.t に書く型名。
    std::string kind;                ///< "query" (照会)、"command" (直接実行)、"undoable" (UndoStack に積む Command) のいずれか。
    bool        transaction = false; ///< editor.transaction / editor.checked の cmds に入れられるか。
};

/// @brief 型名の一覧を TypeScript のソースとして出力する。
/// @param[in] types 登録表の全件。順序は問わない (出力は型名の昇順で安定する)。
/// @return busRegistry.generated.ts の全文 (改行は LF)。
[[nodiscard]] std::string GenerateBusRegistryTypeScript(std::vector<BusTypeDescriptor> types);

} // namespace fbzz::editor::ai
