/// @file    BusContractGenerationTests.cpp
/// @brief   Command Bus の登録表から生成する MCP 契約ファイルが、登録の変更に追従していることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    型を足して契約ファイルを更新し忘れると、MCP は新しい型を知らないまま古い一覧で動く。生成物をリポジトリへ置き、古くなったらこのテストが落ちる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Core/Util/EnvironmentVariable.hpp>

#include <Editor/Ai/Bus/BusContractGenerator.hpp>
#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using editor::ai::BusTypeDescriptor;

/// @brief 生成物の置き場所 (リポジトリ内の MCP サーバーのソース)。
constexpr const char* GENERATED_CONTRACT_PATH = "Projects/EditorMcp/src/generated/busRegistry.generated.ts";

/// @brief 再生成を指示する環境変数。設定されていれば比較ではなく書き換えを行う。
constexpr const char* UPDATE_ENVIRONMENT_VARIABLE = "FBZZ_UPDATE_BUS_CONTRACT";

std::string NormalizeLineEndings(std::string text)
{
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

class BusContractGenerationTest : public testkit::EditorFixture {};

} // namespace

/// @brief 生成物はハンドラー表と一致する。食い違うなら再生成を促す。
TEST_F(BusContractGenerationTest, CheckedInRegistryMatchesTheHandlerTable)
{
    editor::ai::EditorBusDispatcher dispatcher(Context());
    const std::string generated = editor::ai::GenerateBusRegistryTypeScript(dispatcher.DescribeTypes());
    const std::filesystem::path file = std::filesystem::path(FBZZ_SOURCE_DIR) / GENERATED_CONTRACT_PATH;

    if (util::ReadEnvironmentVariable(UPDATE_ENVIRONMENT_VARIABLE) != nullptr) {
        std::ofstream output(file, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(static_cast<bool>(output)) << file.generic_string();
        output << generated;
        return;
    }

    std::ifstream input(file, std::ios::binary);
    ASSERT_TRUE(static_cast<bool>(input)) << file.generic_string();
    const std::string checkedIn((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    EXPECT_EQ(NormalizeLineEndings(checkedIn), generated)
        << GENERATED_CONTRACT_PATH << " が Editor のハンドラー登録と食い違っています。"
        << UPDATE_ENVIRONMENT_VARIABLE << "=1 を付けてこのテストを実行し、再生成して差分をコミットしてください。";
}

/// @brief 出力は登録の順序に依存せず、種別ごとの一覧へ振り分けられる。
TEST_F(BusContractGenerationTest, OutputIsOrderIndependentAndSplitsByKind)
{
    const std::vector<BusTypeDescriptor> ordered = {
        {"b.query", "query", false},
        {"a.query", "query", false},
        {"c.direct", "command", false},
        {"d.undoable", "undoable", true},
        {"e.fluid", "command", true},
    };
    std::vector<BusTypeDescriptor> reversed(ordered.rbegin(), ordered.rend());

    const std::string first = editor::ai::GenerateBusRegistryTypeScript(ordered);
    EXPECT_EQ(first, editor::ai::GenerateBusRegistryTypeScript(reversed));

    const auto queries = first.find("BUS_QUERY_TYPES");
    const auto direct = first.find("BUS_DIRECT_COMMAND_TYPES");
    const auto undoable = first.find("BUS_UNDOABLE_COMMAND_TYPES");
    const auto transaction = first.find("BUS_TRANSACTION_TYPES");
    ASSERT_NE(queries, std::string::npos);
    ASSERT_NE(direct, std::string::npos);
    ASSERT_NE(undoable, std::string::npos);
    ASSERT_NE(transaction, std::string::npos);

    // a.query は b.query より前 (昇順)。Query 一覧は直接実行 Command の一覧より前に書かれる。
    EXPECT_LT(first.find("'a.query'"), first.find("'b.query'"));
    EXPECT_LT(first.find("'b.query'"), direct);
    EXPECT_GT(first.find("'c.direct'"), direct);
    EXPECT_LT(first.find("'c.direct'"), undoable);
    EXPECT_GT(first.find("'d.undoable'"), undoable);
    EXPECT_LT(first.find("'d.undoable'"), transaction);
    // transaction に入れられるのは builder を持つ型 (undoable と assetEdit 付きの直接 Command)。
    EXPECT_NE(first.find("'d.undoable'", transaction), std::string::npos);
    EXPECT_NE(first.find("'e.fluid'", transaction), std::string::npos);
    EXPECT_EQ(first.find("'c.direct'", transaction), std::string::npos);
}

/// @brief 登録済みの型名は重複せず、どれも 1 つの種別に属する。
TEST_F(BusContractGenerationTest, EveryRegisteredTypeHasExactlyOneKind)
{
    editor::ai::EditorBusDispatcher dispatcher(Context());
    std::vector<std::string> names;
    for (const BusTypeDescriptor& descriptor : dispatcher.DescribeTypes()) {
        EXPECT_TRUE(descriptor.kind == "query" || descriptor.kind == "command" || descriptor.kind == "undoable") << descriptor.type;
        names.push_back(descriptor.type);
    }
    std::sort(names.begin(), names.end());
    EXPECT_EQ(std::adjacent_find(names.begin(), names.end()), names.end()) << "型名が二重に登録されています";
    EXPECT_GT(names.size(), 100u);
}

} // namespace fbzz::tests
