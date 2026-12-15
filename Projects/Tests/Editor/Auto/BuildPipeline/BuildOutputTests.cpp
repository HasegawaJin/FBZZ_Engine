/// @file    BuildOutputTests.cpp
/// @brief   履歴を選択したときに同じビルドの診断とログを参照できることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-11-17
#include <TestKit/Editor/EditorFixture.hpp>
#include <TestKit/TestKit.hpp>
#include <Core/Util/FileIO.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/BuildPipeline/BuildSettings.hpp>
#include <Editor/BuildPipeline/PackageReport.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Panels/BuildOutput/BuildOutputPanel.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <string_view>
#include <vector>

namespace fbzz::tests {
class BuildOutputTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        Context().buildConsole = &m_console;
        m_panel.OnRegisterOperators(m_registry);
    }

    editor::OpResult Invoke(const char* name, const editor::OpArgs& args = {})
    {
        editor::OpContext context{ Context(), m_undo };
        return m_registry.Invoke(name, context, args);
    }

    editor::BuildConsole m_console;
    editor::BuildOutputPanel m_panel;
    editor::OperatorRegistry m_registry;
    editor::UndoStack m_undo;
};

/// @brief 過去のレコードを選ぶと、その時の生ログを返す。最新ログの問い合わせも維持する。
TEST_F(BuildOutputTest, PastSelectionHasItsOwnLog)
{
    m_console.BeginBuild(editor::BuildRecord::Kind::Hlsl);
    m_console.IngestFullLog("first build output\n");
    m_console.EndBuild(false, 1);
    m_console.BeginBuild(editor::BuildRecord::Kind::Hlsl);
    m_console.IngestFullLog("second build output\n");

    editor::OpArgs select;
    select.Set("action", std::string("select"));
    select.Set("index", 0);
    ASSERT_TRUE(Invoke("build.output.control", select).ok);
    const auto output = Invoke("build.output.inspect");

    ASSERT_TRUE(output.ok);
    const auto* selected = output.data.Find("selectedLog");
    ASSERT_NE(selected, nullptr);
    EXPECT_EQ(selected->AsString(), "first build output\n");
    EXPECT_EQ(output.data.Find("liveLog")->AsString(), "second build output\n");
}

namespace {

/// @brief 必須キーの欠落をキー名付きで報告し、後続の検査でも無効なポインターを参照しない。
const editor::ai::JsonValue& ReportField(const editor::ai::JsonValue& parent, std::string_view key)
{
    if (const auto* field = parent.Find(key)) {
        return *field;
    }
    ADD_FAILURE() << "Missing report field: " << key;
    static const editor::ai::JsonValue missing;
    return missing;
}

/// @brief 期待する配置からレポートを読み直し、書き込みと読み込みの失敗を区別する。
std::string GenerateReport(const std::filesystem::path& root, const editor::BuildSettings& settings,
                           const std::string& configuration, const std::filesystem::path& report)
{
    std::string reason;
    EXPECT_TRUE(editor::WritePackageReport(root, settings, configuration, reason)) << reason;
    std::string contents;
    EXPECT_TRUE(util::file_io::ReadText(report, contents)) << report;
    return contents;
}

/// @brief 生成キャッシュを含み、サイズが互いに異なる 3 ファイルを用意する。
void WriteStructuredPayload(const std::filesystem::path& assets)
{
    ASSERT_TRUE(util::file_io::WriteText(assets / "Car.png.fztc", "123456"));
    ASSERT_TRUE(util::file_io::WriteText(assets / "Title.scene", "1234"));
    ASSERT_TRUE(util::file_io::WriteText(assets / "Car.png", "123"));
}

/// @brief 上限より 2 件多い同サイズのファイルを、報告に期待する順序の逆から作る。
void WriteEqualSizeFiles(const std::filesystem::path& root)
{
    constexpr int FILE_COUNT = 12;
    constexpr int FIRST_FILE_NUMBER = 100;
    for (int index = FILE_COUNT - 1; index >= 0; --index) {
        const auto name = std::to_string(FIRST_FILE_NUMBER + index) + ".bin";
        ASSERT_TRUE(util::file_io::WriteText(root / name, "abc")) << name;
    }
}

/// @brief 合計はレポート自身を除いたファイル数とバイト数に一致する。
void ExpectPayloadTotals(const editor::ai::JsonValue& report)
{
    EXPECT_TRUE(ReportField(report, "reportExcludedFromTotals").AsBool());
    EXPECT_EQ(ReportField(report, "fileCount").AsInt64(), 3);
    EXPECT_EQ(ReportField(report, "totalBytes").AsInt64(), 13);
}

/// @brief 拡張子ごとの集計と、実際に収録したシーンの相対パスを検査する。
void ExpectStructuredContents(const editor::ai::JsonValue& report)
{
    const auto& cache = ReportField(ReportField(report, "byExtension"), ".fztc");
    EXPECT_EQ(ReportField(cache, "bytes").AsInt64(), 6);
    const auto& scenes = ReportField(report, "scenes").AsArray();
    ASSERT_EQ(scenes.size(), 1u);
    EXPECT_EQ(scenes.front().AsString(), "Data/Content/Assets/Title.scene");
}

/// @brief 2 回目も同じ内容で、開発環境のパスを記録せず、Flat 用のファイルを作らない。
void ExpectStableStructuredReport(const std::filesystem::path& root, const std::string& first, const std::string& second)
{
    EXPECT_EQ(second, first);
    EXPECT_EQ(second.find("LocalBuilds"), std::string::npos);
    EXPECT_FALSE(util::file_io::Exists(root / "build-report.json"));
}

} // namespace

/// @brief 配布後の実ファイルを数え、再集計でもレポート自身と開発環境のパスを含めない。
TEST_F(BuildOutputTest, StructuredPackageReportMeasuresPayloadAndListsShippedScenes)
{
    const auto root = File("Package");
    const auto report = root / "Data/Manifest/build-report.json";
    WriteStructuredPayload(root / "Data/Content/Assets");
    if (HasFatalFailure()) {
        return;
    }

    editor::BuildSettings settings;
    settings.packageLayout = "structured";
    settings.productName = "テスト";
    settings.version = "1.0\tpreview";
    settings.outputDirectory = "C:/LocalBuilds/Package";
    settings.scenes.push_back({ "C:/LocalBuilds/Other.scene", false });

    const auto first = GenerateReport(root, settings, "Release", report);
    const auto second = GenerateReport(root, settings, "Release", report);
    ExpectStableStructuredReport(root, first, second);

    const auto data = editor::ai::ParseJson(second);
    ASSERT_TRUE(data.has_value());
    EXPECT_EQ(ReportField(*data, "version").AsString(), settings.version);
    ExpectPayloadTotals(*data);
    ExpectStructuredContents(*data);
}

/// @brief Flat の直下へ書き、同じサイズのファイルは相対パスの昇順で上位 10 件に絞る。
TEST_F(BuildOutputTest, FlatPackageReportLimitsLargestFilesWithStableOrdering)
{
    const auto root = File("Package");
    WriteEqualSizeFiles(root);
    if (HasFatalFailure()) {
        return;
    }

    editor::BuildSettings settings;
    settings.packageLayout = "flat";
    const auto contents = GenerateReport(root, settings, "Development", root / "build-report.json");
    const auto data = editor::ai::ParseJson(contents);
    ASSERT_TRUE(data.has_value());
    std::vector<std::string> names;
    for (const auto& file : ReportField(*data, "largestFiles").AsArray()) {
        names.push_back(ReportField(file, "path").AsString());
    }
    EXPECT_THAT(names, ::testing::ElementsAre("100.bin", "101.bin", "102.bin", "103.bin", "104.bin",
                                             "105.bin", "106.bin", "107.bin", "108.bin", "109.bin"));
}

/// @brief 列挙できないディレクトリを空の配布物として成功扱いにしない。
TEST_F(BuildOutputTest, PackageReportRejectsMissingPackageRoot)
{
    editor::BuildSettings settings;
    std::string reason;
    EXPECT_FALSE(editor::WritePackageReport(File("Missing"), settings, "Release", reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(util::file_io::Exists(File("Missing")));
}
} /// @note namespace fbzz::tests
