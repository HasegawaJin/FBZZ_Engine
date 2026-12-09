/// @file    BusContractGenerator.cpp
/// @brief   Command Bus の登録表から TypeScript の型名一覧を生成する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Editor/Ai/Bus/BusContractGenerator.hpp>

#include <algorithm>
#include <string_view>

namespace fbzz::editor::ai {

namespace {

/// @brief `export const NAME = [ ... ] as const;` を 1 つ書く。
/// @param[in,out] output 追記先。
/// @param[in] comment 配列の直前に置く説明 (1 行)。
/// @param[in] name TypeScript の定数名。
/// @param[in] types 全件 (昇順に整列済み)。
/// @param[in] accepts 配列へ入れる条件。
template <typename Predicate>
void AppendTypeList(std::string& output, std::string_view comment, std::string_view name,
                    const std::vector<BusTypeDescriptor>& types, Predicate accepts)
{
    output += "/// @brief ";
    output += comment;
    output += "\n";
    output += "export const ";
    output += name;
    output += " = [\n";
    for (const BusTypeDescriptor& entry : types) {
        if (!accepts(entry)) {
            continue;
        }
        output += "    '";
        output += entry.type;
        output += "',\n";
    }
    output += "] as const;\n\n";
}

} // namespace

std::string GenerateBusRegistryTypeScript(std::vector<BusTypeDescriptor> types)
{
    // 出力が登録順に依存しないよう、型名で整列してから書く。
    std::sort(types.begin(), types.end(), [](const BusTypeDescriptor& left, const BusTypeDescriptor& right) {
        return left.type < right.type;
    });

    std::string output;
    output += "/// @file    busRegistry.generated.ts\n";
    output += "/// @brief   List of type names, kinds and transaction eligibility generated from the C++ Command Bus registry.\n";
    output += "/// @author  Hasegawa Jin\n";
    output += "/// @date    2026-12-08\n";
    output += "///\n";
    output += "/// @note Auto-generated. Do not edit by hand. Generated from the handler registration in Projects/Editor/src/Ai/Bus/ (EditorBusDispatcher::DescribeTypes).\n";
    output += "/// @note Regenerate: set the environment variable FBZZ_UPDATE_BUS_CONTRACT=1 and run BusContractGenerationTest in FBZZTestsEditorAuto.\n";
    output += "/// @note If left stale, the same test fails. Argument validation (zod) remains hand-written in editorContracts.ts. Operators are enumerated at runtime by editor.op.list, so they are not listed here.\n";
    output += "\n";

    AppendTypeList(output, "Type names of side-effect-free Queries.", "BUS_QUERY_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.kind == "query"; });
    AppendTypeList(output, "Type names of Commands that the handler itself executes.", "BUS_DIRECT_COMMAND_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.kind == "command"; });
    AppendTypeList(output, "Type names of Commands that the Dispatcher pushes onto the UndoStack.", "BUS_UNDOABLE_COMMAND_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.kind == "undoable"; });
    AppendTypeList(output, "Type names that can be put in cmds of editor.transaction / editor.checked.", "BUS_TRANSACTION_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.transaction; });

    output += "export type BusQueryType = (typeof BUS_QUERY_TYPES)[number];\n";
    output += "export type BusCommandType = (typeof BUS_DIRECT_COMMAND_TYPES)[number] | (typeof BUS_UNDOABLE_COMMAND_TYPES)[number];\n";
    output += "export type BusTransactionType = (typeof BUS_TRANSACTION_TYPES)[number];\n";
    return output;
}

} // namespace fbzz::editor::ai
