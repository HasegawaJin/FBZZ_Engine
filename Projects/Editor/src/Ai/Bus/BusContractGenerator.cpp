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
    output += "/// @brief   C++ の Command Bus 登録表から生成した、型名・種別・transaction 可否の一覧。\n";
    output += "/// @author  Hasegawa Jin\n";
    output += "/// @date    2026-12-08\n";
    output += "///\n";
    output += "/// @note 自動生成。手で編集しない。生成元は Projects/Editor/src/Ai/Bus/ のハンドラー登録 (EditorBusDispatcher::DescribeTypes)。\n";
    output += "/// @note 再生成: 環境変数 FBZZ_UPDATE_BUS_CONTRACT=1 を付けて FBZZTestsEditorAuto の BusContractGenerationTest を実行する。\n";
    output += "/// @note 古いまま放置すると同じテストが失敗する。引数の検証 (zod) は editorContracts.ts に手書きで残る。Operator は editor.op.list で実行時に列挙されるのでここには載せない。\n";
    output += "\n";

    AppendTypeList(output, "副作用のない照会 (Query) の型名。", "BUS_QUERY_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.kind == "query"; });
    AppendTypeList(output, "ハンドラー自身が実行する Command の型名。", "BUS_DIRECT_COMMAND_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.kind == "command"; });
    AppendTypeList(output, "Dispatcher が UndoStack へ積む Command の型名。", "BUS_UNDOABLE_COMMAND_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.kind == "undoable"; });
    AppendTypeList(output, "editor.transaction / editor.checked の cmds に入れられる型名。", "BUS_TRANSACTION_TYPES", types,
        [](const BusTypeDescriptor& entry) { return entry.transaction; });

    output += "export type BusQueryType = (typeof BUS_QUERY_TYPES)[number];\n";
    output += "export type BusCommandType = (typeof BUS_DIRECT_COMMAND_TYPES)[number] | (typeof BUS_UNDOABLE_COMMAND_TYPES)[number];\n";
    output += "export type BusTransactionType = (typeof BUS_TRANSACTION_TYPES)[number];\n";
    return output;
}

} // namespace fbzz::editor::ai
