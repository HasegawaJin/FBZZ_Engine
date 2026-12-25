/// @file    ManagedScriptBuildTests.cpp
/// @brief   C# ビルド要求の版固定、終端状態と AI 境界の互換性を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Script/Managed/ManagedScriptEditor.hpp>
#include "Script/Managed/ManagedScriptPublicationState.hpp"
#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <algorithm>
#include <string>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <semaphore>
#include <thread>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace fbzz::tests {

namespace {

class ManualManagedSourceWatcher final : public editor::IManagedSourceWatcher {
public:
    bool hold = false;
    bool usePublishedRevision = false;
    std::uint64_t publishedRevision = 0;
    std::uint64_t requestedRevision = 0;
    std::filesystem::path startedManifest;

    void Start(const std::filesystem::path& project, const std::filesystem::path& inputManifest) override
    {
        m_project = project;
        m_manifest = inputManifest;
        startedManifest = inputManifest;
        m_started = true;
    }
    void Stop() override { m_started = false; }
    std::uint64_t RequestRefresh() override { return ++requestedRevision; }
    bool Poll(editor::ManagedSourceSnapshot& snapshot) override
    {
        if (!m_started || hold) {
            return false;
        }
        snapshot.revision = usePublishedRevision ? publishedRevision : requestedRevision;
        snapshot.valid = editor::ComputeManagedSourceSnapshot(m_project, m_manifest, snapshot);
        return true;
    }
private:
    std::filesystem::path m_project;
    std::filesystem::path m_manifest;
    bool m_started = false;
};

class ScopedManagedCacheEnvironment {
public:
    explicit ScopedManagedCacheEnvironment(const wchar_t* value)
    {
        const DWORD length = GetEnvironmentVariableW(L"FBZZ_MANAGED_CACHE_SCOPE", nullptr, 0);
        if (length) {
            m_previous.resize(length);
            const DWORD written = GetEnvironmentVariableW(L"FBZZ_MANAGED_CACHE_SCOPE", m_previous.data(), length);
            m_previous.resize(written);
            m_hadValue = true;
        }
        EXPECT_NE(SetEnvironmentVariableW(L"FBZZ_MANAGED_CACHE_SCOPE", value), FALSE);
    }
    ~ScopedManagedCacheEnvironment()
    {
        EXPECT_NE(SetEnvironmentVariableW(L"FBZZ_MANAGED_CACHE_SCOPE", m_hadValue ? m_previous.c_str() : nullptr), FALSE);
    }
private:
    std::wstring m_previous;
    bool m_hadValue = false;
};

} /// @note namespace

class ManagedScriptBuildTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        Context().buildConsole = &m_console;
        Context().operators = &m_operators;
        Context().undoStack = &m_undo;
        editor::ManagedScriptEditor::RegisterOperator(m_operators);
    }

    editor::ai::JsonValue Send(const char* kind, editor::ai::JsonValue payload)
    {
        editor::ai::JsonValue request = editor::ai::JsonValue::MakeObject();
        request.Set("protocol", editor::ai::JsonValue(editor::ai::kEditorProtocol));
        request.Set("id", editor::ai::JsonValue("managed-build-test"));
        request.Set("kind", editor::ai::JsonValue(kind));
        request.Set("dryRun", editor::ai::JsonValue(false));
        request.Set("payload", std::move(payload));
        editor::ai::EditorBusDispatcher dispatcher(Context());
        const auto response = editor::ai::ParseJson(dispatcher.Handle(editor::ai::SerializeJson(request)));
        EXPECT_TRUE(response.has_value());
        return response.value_or(editor::ai::JsonValue{});
    }

    editor::BuildConsole m_console;
    editor::OperatorRegistry m_operators;
    editor::UndoStack m_undo;
};

/// @brief Superseded compilation cannot publish or revive the old request.
TEST_F(ManagedScriptBuildTest, SupersededCompilationCannotPublishOrReviveTheOldRequest)
{
    editor::ManagedBuildHistory history;
    const std::string first = history.Queue(101, false, 7);
    history.BeginCompile(first, "generation-first");
    const std::string second = history.Queue(102, true, 7);
    ASSERT_NE(first, second);
    ASSERT_NE(history.Find(first), nullptr);
    EXPECT_EQ(history.Find(first)->state, editor::ManagedBuildState::SUPERSEDED);
    EXPECT_FALSE(history.CompleteCompile(first, 102, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    history.MarkApplied(first, 8);
    EXPECT_EQ(history.Find(first)->state, editor::ManagedBuildState::SUPERSEDED);
    EXPECT_EQ(history.Find(first)->appliedGeneration, 0u);
    history.BeginCompile(second, "generation-second");
    EXPECT_TRUE(history.CompleteCompile(second, 102, {.success = true, .assemblyExists = true, .exitCode = 0, .log = ""}));
    history.Transition(second, editor::ManagedBuildState::DEFERRED);
    EXPECT_FALSE(editor::ManagedBuildHistory::IsTerminal(history.Find(second)->state));
    EXPECT_EQ(history.Find(second)->previousGeneration, 7u);
    EXPECT_EQ(history.Find(second)->appliedGeneration, 0u);
    history.Transition(second, editor::ManagedBuildState::APPLYING);
    history.MarkApplied(second, 8);
    EXPECT_EQ(history.Find(second)->state, editor::ManagedBuildState::APPLIED);
    EXPECT_EQ(history.Find(second)->appliedGeneration, 8u);
}

/// @brief Content fingerprint ignores output and detects same timestamp imports.
TEST_F(ManagedScriptBuildTest, ContentFingerprintIgnoresOutputAndDetectsSameTimestampImports)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Library/Candidate")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    const std::filesystem::path source = File("Assets/Scripts/Probe.cs");
    ASSERT_TRUE(util::file_io::WriteText(source, "class One {}"));
    std::uint64_t initial = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(File("Fixture.Scripts.csproj"), File("inputs.txt"), initial));
    const auto modified = std::filesystem::last_write_time(source);
    ASSERT_TRUE(util::file_io::WriteText(File("Library/Candidate/Generated.cs"), "class Output {}"));
    std::uint64_t unchanged = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(File("Fixture.Scripts.csproj"), File("inputs.txt"), unchanged));
    EXPECT_EQ(initial, unchanged);
    ASSERT_TRUE(util::file_io::WriteText(source, "class Two {}"));
    std::filesystem::last_write_time(source, modified);
    std::uint64_t changed = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(File("Fixture.Scripts.csproj"), File("inputs.txt"), changed));
    EXPECT_NE(initial, changed);
}

/// @brief Linked folders stay outside the fingerprint while real folders and sources stay inside it.
TEST_F(ManagedScriptBuildTest, LinkedFoldersStayOutsideTheFingerprint)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Game/Assets/Scripts")));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Shared")));
    const auto project = File("Game/Fixture.Scripts.csproj");
    ASSERT_TRUE(util::file_io::WriteText(project, "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(File("Shared/Linked.cs"), "class Linked {}"));
    std::uint64_t before = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), before));

    // リンクを置いても、リンク先を書き換えても、指紋は変わらない。
    std::error_code error;
    std::filesystem::create_directory_symlink(File("Shared"), File("Game/Assets/Alias"), error);
    if (error) {
        GTEST_SKIP() << "directory links are not available: " << error.message();
    }
    std::uint64_t linked = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), linked));
    EXPECT_EQ(before, linked);
    ASSERT_TRUE(util::file_io::WriteText(File("Shared/Linked.cs"), "class Changed {}"));
    std::uint64_t changedBehindTheLink = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), changedBehindTheLink));
    EXPECT_EQ(before, changedBehindTheLink);

    // リンクより後に並ぶ本物のフォルダーは、これまでどおり中まで調べる。
    ASSERT_TRUE(util::file_io::WriteText(File("Game/Assets/Scripts/Real.CS"), "class Real {}"));
    std::uint64_t added = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), added));
    EXPECT_NE(before, added);

    // 評価済みの入力一覧から再帰で調べるフォルダーでも、リンクの先は数えない。
    const std::string manifest = "R|" + util::path_util::ToUtf8(File("Game/Assets")) + "\n";
    ASSERT_TRUE(util::file_io::WriteText(File("inputs.txt"), manifest));
    std::uint64_t imported = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), imported));
    ASSERT_TRUE(util::file_io::WriteText(File("Shared/Behind.props"), "<Project />"));
    std::uint64_t importedBehindTheLink = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), importedBehindTheLink));
    EXPECT_EQ(imported, importedBehindTheLink);
}

/// @brief Evaluated reference sources and imported props invalidate the fingerprint.
TEST_F(ManagedScriptBuildTest, EvaluatedReferenceSourcesAndImportedPropsInvalidateTheFingerprint)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Game/Assets")));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Utility")));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Imports")));
    const auto project = File("Game/Fixture.Scripts.csproj");
    const auto dependency = File("Utility/Utility.csproj");
    const auto props = File("Imports/Custom.props");
    ASSERT_TRUE(util::file_io::WriteText(project, "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(dependency, "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(File("Utility/Helper.cs"), "class Helper {}"));
    ASSERT_TRUE(util::file_io::WriteText(props, "<Project />"));
    const std::string manifest = "P|" + util::path_util::ToUtf8(project) + "\nP|" +
        util::path_util::ToUtf8(dependency) + "\nF|" + util::path_util::ToUtf8(props) + "\n";
    ASSERT_TRUE(util::file_io::WriteText(File("inputs.txt"), manifest));
    std::uint64_t initial = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), initial));
    ASSERT_TRUE(util::file_io::WriteText(File("Utility/NewHelper.cs"), "class NewHelper {}"));
    std::uint64_t added = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), added));
    EXPECT_NE(initial, added);
    const auto modified = std::filesystem::last_write_time(props);
    ASSERT_TRUE(util::file_io::WriteText(props, "<Project><PropertyGroup /></Project>"));
    std::filesystem::last_write_time(props, modified);
    std::uint64_t imported = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), imported));
    EXPECT_NE(added, imported);
    ASSERT_TRUE(std::filesystem::remove(props));
    std::uint64_t deleted = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), deleted));
    EXPECT_NE(imported, deleted);
    std::uint64_t stable = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), stable));
    EXPECT_EQ(deleted, stable);
}

/// @brief Import directory descriptors are bounded and case insensitive.
TEST_F(ManagedScriptBuildTest, ImportDirectoryDescriptorsAreBoundedAndCaseInsensitive)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Game")));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Imports/Nested")));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Imports/obj")));
    const auto project = File("Game/Fixture.Scripts.csproj");
    ASSERT_TRUE(util::file_io::WriteText(project, "<Project />"));
    const std::string directory = util::path_util::ToUtf8(File("Imports"));
    ASSERT_TRUE(util::file_io::WriteText(File("inputs.txt"), "D|" + directory + "\n"));
    std::uint64_t before = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), before));
    ASSERT_TRUE(util::file_io::WriteText(File("Imports/Nested/New.props"), "<Project />"));
    std::uint64_t nested = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), nested));
    EXPECT_EQ(before, nested);
    ASSERT_TRUE(util::file_io::WriteText(File("Imports/NEW.PROPS"), "<Project />"));
    std::uint64_t direct = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), direct));
    EXPECT_NE(nested, direct);
    ASSERT_TRUE(util::file_io::WriteText(File("inputs.txt"), "R|" + directory + "\n"));
    std::uint64_t recursive = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), recursive));
    EXPECT_NE(direct, recursive);
    ASSERT_TRUE(util::file_io::WriteText(File("Imports/obj/Generated.targets"), "<Project />"));
    std::uint64_t generated = 0;
    ASSERT_TRUE(editor::ComputeManagedSourceFingerprint(project, File("inputs.txt"), generated));
    EXPECT_EQ(recursive, generated);
}

/// @brief Source change also terminates a play deferred request.
TEST_F(ManagedScriptBuildTest, SourceChangeAlsoTerminatesAPlayDeferredRequest)
{
    editor::ManagedBuildHistory history;
    const std::string oldRequest = history.Queue(200, false, 4);
    history.BeginCompile(oldRequest, "deferred-candidate");
    ASSERT_TRUE(history.CompleteCompile(oldRequest, 200, {.success = true, .assemblyExists = true, .exitCode = 0, .log = ""}));
    history.Transition(oldRequest, editor::ManagedBuildState::DEFERRED);
    const std::string replacement = history.Queue(201, true, 4);
    EXPECT_EQ(history.Find(oldRequest)->state, editor::ManagedBuildState::SUPERSEDED);
    history.Transition(oldRequest, editor::ManagedBuildState::APPLYING);
    history.MarkApplied(oldRequest, 5);
    EXPECT_EQ(history.Find(oldRequest)->appliedGeneration, 0u);
    EXPECT_EQ(history.Find(replacement)->state, editor::ManagedBuildState::QUEUED);
}

/// @brief Compile failure keeps previous generation and structured C# diagnostics.
TEST_F(ManagedScriptBuildTest, CompileFailureKeepsPreviousGenerationAndStructuredCSharpDiagnostics)
{
    editor::ManagedBuildHistory history;
    const std::string request = history.Queue(300, false, 12);
    history.BeginCompile(request, "bad-candidate");
    const std::string log = "ERROR Assets/Scripts/Enemy Component.cs:23:7 CS1002 Expected semicolon\r\n"
        "WARN Assets/Scripts/Enemy Component.cs:11 CS0649 Field never assigned\nRESULT failed errors=1 warnings=1\n";
    EXPECT_FALSE(history.CompleteCompile(request, 300, {.success = false, .assemblyExists = false, .exitCode = 1, .log = log}));
    const editor::ManagedBuildRequest* result = history.Find(request);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->state, editor::ManagedBuildState::FAILED);
    EXPECT_EQ(result->previousGeneration, 12u);
    EXPECT_EQ(result->appliedGeneration, 0u);
    EXPECT_EQ(result->errorCode, "COMPILE_FAILED");
    ASSERT_EQ(result->diagnostics.size(), 2u);
    EXPECT_EQ(result->diagnostics[0].file, "Assets/Scripts/Enemy Component.cs");
    EXPECT_EQ(result->diagnostics[0].line, 23);
    EXPECT_EQ(result->diagnostics[0].column, 7);
    EXPECT_EQ(result->diagnostics[0].code, "CS1002");
    EXPECT_FALSE(result->diagnostics[0].warning);
    EXPECT_TRUE(result->diagnostics[1].warning);
    EXPECT_EQ(result->diagnostics[1].line, 11);
    history.MarkApplied(request, 13);
    EXPECT_EQ(result->state, editor::ManagedBuildState::FAILED);
}

/// @brief Retains every parsed diagnostic and reports the retained log tail.
TEST_F(ManagedScriptBuildTest, RetainsEveryParsedDiagnosticAndReportsTheRetainedLogTail)
{
    editor::ManagedBuildHistory history;
    const std::string request = history.Queue(301, false, 12);
    history.BeginCompile(request, "many-diagnostics");
    std::string log(70u * 1024u, 'x');
    log.push_back('\n');
    constexpr std::size_t diagnosticCount = 137;
    for (std::size_t index = 0; index < diagnosticCount; ++index)
        log += "ERROR Assets/Scripts/Many.cs:" + std::to_string(index + 1) + ":2 CS0001 Diagnostic " + std::to_string(index) + "\n";
    log += "RESULT failed errors=137 warnings=0 log=build/agent/full-output.txt\n";
    EXPECT_FALSE(history.CompleteCompile(request, 301, {.success = false, .assemblyExists = false, .exitCode = 1, .log = log}));
    const editor::ManagedBuildRequest* result = history.Find(request);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->diagnostics.size(), diagnosticCount);
    EXPECT_EQ(result->diagnostics.back().line, static_cast<int>(diagnosticCount));
    EXPECT_EQ(result->logOriginalBytes, log.size());
    EXPECT_EQ(result->logRetainedBytes, result->log.size());
    EXPECT_LT(result->logRetainedBytes, result->logOriginalBytes);
    EXPECT_EQ(result->logFilePath, "build/agent/full-output.txt");
    EXPECT_NE(result->log.find("[earlier output truncated]"), std::string::npos);
}

/// @brief Shared build contention retries one request instead of reporting a compile failure.
TEST_F(ManagedScriptBuildTest, SharedBuildContentionRetriesOneRequestInsteadOfReportingACompileFailure)
{
    editor::ManagedBuildHistory history;
    const std::string request = history.Queue(400, false, 2);
    EXPECT_EQ(history.Queue(400, true, 2), request);
    history.BeginCompile(request, "busy-attempt");
    EXPECT_FALSE(history.CompleteCompile(request, 400, {.success = false, .assemblyExists = false, .exitCode = 2, .log = "RESULT busy running=1\n"}));
    EXPECT_EQ(history.Find(request)->state, editor::ManagedBuildState::QUEUED);
    EXPECT_FALSE(editor::ManagedBuildHistory::IsTerminal(history.Find(request)->state));
    EXPECT_EQ(history.Queue(400, false, 2), request);
    history.BeginCompile(request, "second-attempt");
    ASSERT_TRUE(history.CompleteCompile(request, 400, {.success = true, .assemblyExists = true, .exitCode = 0, .log = ""}));
    EXPECT_EQ(history.History().size(), 1u);
    EXPECT_EQ(history.Find(request)->candidateId, "second-attempt");
}

/// @brief Checks generated metadata changes effective version without changing the requested version.
TEST_F(ManagedScriptBuildTest, GeneratedMetadataChangesEffectiveVersionWithoutChangingTheRequestedVersion)
{
    editor::ManagedBuildHistory history;
    const std::string request = history.Queue(500, false, 8);
    history.BeginCompile(request, "metadata-candidate");
    ASSERT_TRUE(history.CompleteCompile(request, 500, {.success = true, .assemblyExists = true, .exitCode = 0, .log = ""}));
    history.SetEffectiveFingerprint(request, 501);
    EXPECT_EQ(history.Queue(501, true, 8), request);
    EXPECT_EQ(history.Find(request)->sourceFingerprint, 500u);
    EXPECT_EQ(history.Find(request)->effectiveSourceFingerprint, 501u);
    history.Transition(request, editor::ManagedBuildState::APPLYING);
    history.MarkApplied(request, 9);
    EXPECT_EQ(history.Find(request)->state, editor::ManagedBuildState::APPLIED);
}

/// @brief Evaluated graph expansion preserves root input version but same mtime root edits do not.
TEST_F(ManagedScriptBuildTest, EvaluatedGraphExpansionPreservesRootInputVersionButSameMtimeRootEditsDoNot)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    const auto project = File("Fixture.Scripts.csproj");
    const auto source = File("Assets/Scripts/Probe.cs");
    const auto manifest = File("inputs.txt");
    ASSERT_TRUE(util::file_io::WriteText(project, "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(source, "class Probe { int first; }"));
    testkit::TempDir external{"managed-cold-dependency"};
    ASSERT_TRUE(external.IsValid());
    const auto referenced = external.File("Dependency.csproj");
    const auto referencedSource = external.File("Dependency.cs");
    ASSERT_TRUE(util::file_io::WriteText(referenced, "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(referencedSource, "class Dependency { int first; }"));
    editor::ManagedSourceSnapshot cold;
    ASSERT_TRUE(editor::ComputeManagedSourceSnapshot(project, manifest, cold));
    EXPECT_FALSE(cold.hasInputManifest);
    ASSERT_TRUE(util::file_io::WriteText(manifest, "P|" + util::path_util::ToUtf8(project) + "\nP|" + util::path_util::ToUtf8(referenced) + "\n"));
    editor::ManagedSourceSnapshot graph;
    ASSERT_TRUE(editor::ComputeManagedSourceSnapshot(project, manifest, graph));
    EXPECT_TRUE(graph.hasInputManifest);
    EXPECT_NE(graph.fingerprint, cold.fingerprint);
    EXPECT_EQ(graph.rootInputFingerprint, cold.rootInputFingerprint);
    const auto referencedTime = std::filesystem::last_write_time(referencedSource);
    ASSERT_TRUE(util::file_io::WriteText(referencedSource, "class Dependency { int other; }"));
    std::filesystem::last_write_time(referencedSource, referencedTime);
    editor::ManagedSourceSnapshot dependencyChanged;
    ASSERT_TRUE(editor::ComputeManagedSourceSnapshot(project, manifest, dependencyChanged));
    EXPECT_NE(dependencyChanged.fingerprint, graph.fingerprint);
    EXPECT_EQ(dependencyChanged.rootInputFingerprint, graph.rootInputFingerprint);
    const auto sourceTime = std::filesystem::last_write_time(source);
    ASSERT_TRUE(util::file_io::WriteText(source, "class Probe { int other; }"));
    std::filesystem::last_write_time(source, sourceTime);
    editor::ManagedSourceSnapshot rootChanged;
    ASSERT_TRUE(editor::ComputeManagedSourceSnapshot(project, manifest, rootChanged));
    EXPECT_NE(rootChanged.rootInputFingerprint, graph.rootInputFingerprint);
    EXPECT_NE(rootChanged.fingerprint, dependencyChanged.fingerprint);
    std::error_code error;
    ASSERT_TRUE(std::filesystem::remove(source, error));
    ASSERT_FALSE(error);
    editor::ManagedSourceSnapshot deleted;
    ASSERT_TRUE(editor::ComputeManagedSourceSnapshot(project, manifest, deleted));
    EXPECT_NE(deleted.rootInputFingerprint, rootChanged.rootInputFingerprint);
}

/// @brief Cold dependency discovery retries the original request exactly once.
TEST_F(ManagedScriptBuildTest, ColdDependencyDiscoveryRetriesTheOriginalRequestExactlyOnce)
{
    editor::ManagedBuildHistory history;
    editor::ManagedSourceSnapshot captured;
    captured.valid = true;
    captured.fingerprint = 10;
    captured.rootInputFingerprint = 20;
    editor::ManagedSourceSnapshot evaluated = captured;
    evaluated.hasInputManifest = true;
    evaluated.fingerprint = 30;
    const auto request = history.Queue(captured.fingerprint, false, 7);
    const auto queuedAt = history.Find(request)->queuedAt;
    history.BeginCompile(request, "generation-discovery");
    ASSERT_TRUE(history.CanRetryDiscoveredGraph(request, captured, evaluated));
    ASSERT_TRUE(history.RetryDiscoveredGraph(request, captured, evaluated, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    const auto* retried = history.Find(request);
    ASSERT_NE(retried, nullptr);
    EXPECT_EQ(retried->state, editor::ManagedBuildState::QUEUED);
    EXPECT_EQ(retried->queuedAt, queuedAt);
    EXPECT_EQ(retried->errorCode, "INPUT_GRAPH_DISCOVERED");
    EXPECT_EQ(retried->inputDiscoveryRetries, 1U);
    EXPECT_EQ(retried->sourceFingerprint, 10U);
    EXPECT_EQ(retried->effectiveSourceFingerprint, 30U);
    EXPECT_TRUE(retried->candidateId.empty());
    EXPECT_EQ(retried->appliedGeneration, 0U);
    EXPECT_EQ(history.Queue(30, true, 7), request);
    EXPECT_FALSE(history.CanRetryDiscoveredGraph(request, captured, evaluated));
    history.BeginCompile(request, "generation-full-graph");
    ASSERT_TRUE(history.CompleteCompile(request, 30, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    history.MarkApplied(request, 8);
    EXPECT_EQ(history.Find(request)->state, editor::ManagedBuildState::APPLIED);
    EXPECT_EQ(history.Find(request)->appliedGeneration, 8U);
}

/// @brief Cold graph discovery cannot hide known root edits or failed receipts.
TEST_F(ManagedScriptBuildTest, ColdGraphDiscoveryCannotHideKnownRootEditsOrFailedReceipts)
{
    editor::ManagedBuildHistory history;
    editor::ManagedSourceSnapshot captured;
    captured.valid = true;
    captured.fingerprint = 10;
    captured.rootInputFingerprint = 20;
    editor::ManagedSourceSnapshot changed = captured;
    changed.hasInputManifest = true;
    changed.fingerprint = 30;
    changed.rootInputFingerprint = 21;
    const auto request = history.Queue(10, false, 7);
    history.BeginCompile(request, "generation-discovery");
    EXPECT_FALSE(history.CanRetryDiscoveredGraph(request, captured, changed));
    EXPECT_FALSE(history.RetryDiscoveredGraph(request, captured, changed, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    EXPECT_FALSE(history.CompleteCompile(request, changed.fingerprint, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    EXPECT_EQ(history.Find(request)->state, editor::ManagedBuildState::SUPERSEDED);
    const auto next = history.Queue(40, false, 7);
    captured.fingerprint = 40;
    changed.rootInputFingerprint = captured.rootInputFingerprint;
    EXPECT_FALSE(history.RetryDiscoveredGraph(next, captured, changed, {.success = false, .assemblyExists = true, .exitCode = 1, .log = "ERROR managed FBZZ0102 changed\n"}));
    EXPECT_EQ(history.Find(next)->inputDiscoveryRetries, 0U);
    changed.valid = false;
    EXPECT_FALSE(history.CanRetryDiscoveredGraph(next, captured, changed));
}

/// @brief A discovered graph still rejects later dependency changes.
TEST_F(ManagedScriptBuildTest, ADiscoveredGraphStillRejectsLaterDependencyChanges)
{
    editor::ManagedBuildHistory history;
    editor::ManagedSourceSnapshot captured;
    captured.valid = true;
    captured.fingerprint = 10;
    captured.rootInputFingerprint = 20;
    editor::ManagedSourceSnapshot evaluated = captured;
    evaluated.hasInputManifest = true;
    evaluated.fingerprint = 30;
    const auto request = history.Queue(10, false, 7);
    history.BeginCompile(request, "generation-discovery");
    ASSERT_TRUE(history.RetryDiscoveredGraph(request, captured, evaluated, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    history.BeginCompile(request, "generation-full-graph");
    EXPECT_FALSE(history.CompleteCompile(request, 31, {.success = true, .assemblyExists = true, .exitCode = 0, .log = "RESULT success\n"}));
    EXPECT_EQ(history.Find(request)->state, editor::ManagedBuildState::SUPERSEDED);
    EXPECT_EQ(history.Find(request)->inputDiscoveryRetries, 1U);
    EXPECT_EQ(history.Find(request)->appliedGeneration, 0U);
}

/// @brief Bounded history does not resolve an expired request as the latest.
TEST_F(ManagedScriptBuildTest, BoundedHistoryDoesNotResolveAnExpiredRequestAsTheLatest)
{
    editor::ManagedBuildHistory history;
    const std::string oldest = history.Queue(600, true, 1);
    for (std::size_t index = 1; index <= editor::ManagedBuildHistory::MAX_HISTORY; ++index)
        static_cast<void>(history.Queue(600 + index, true, 1));
    EXPECT_EQ(history.History().size(), editor::ManagedBuildHistory::MAX_HISTORY);
    EXPECT_EQ(history.Find(oldest), nullptr);
    ASSERT_NE(history.Latest(), nullptr);
    EXPECT_NE(history.Latest()->managedRequestId, oldest);
}

/// @brief Missing managed service and unknown request are explicit errors.
TEST_F(ManagedScriptBuildTest, MissingManagedServiceAndUnknownRequestAreExplicitErrors)
{
    editor::ai::JsonValue run = editor::ai::JsonValue::MakeObject();
    run.Set("t", editor::ai::JsonValue("build.run"));
    run.Set("target", editor::ai::JsonValue("managed"));
    const editor::ai::JsonValue rejected = Send("command", std::move(run));
    ASSERT_NE(rejected.Find("error"), nullptr);
    EXPECT_EQ(rejected.Find("error")->Find("code")->AsString(), "MANAGED_BUILD_UNAVAILABLE");
    EXPECT_EQ(m_undo.GetUndoDescription(), "");
    editor::ai::JsonValue status = editor::ai::JsonValue::MakeObject();
    status.Set("t", editor::ai::JsonValue("build.status"));
    status.Set("managedRequestId", editor::ai::JsonValue("managed:99999999"));
    const editor::ai::JsonValue unknown = Send("query", std::move(status));
    ASSERT_NE(unknown.Find("error"), nullptr);
    EXPECT_EQ(unknown.Find("error")->Find("code")->AsString(), "MANAGED_REQUEST_NOT_FOUND");
}

/// @brief Default managed build op returns the request that status observes.
TEST_F(ManagedScriptBuildTest, DefaultManagedBuildOpReturnsTheRequestThatStatusObserves)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project Sdk=\"Microsoft.NET.Sdk\" />"));
    ASSERT_TRUE(util::file_io::WriteText(File("Assets/Scripts/Probe.cs"), "class Probe {}\n"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    editor::ManagedScriptEditor service(std::make_unique<ManualManagedSourceWatcher>());
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable()) << service.AvailabilityDiagnostic();
    Context().managedScripts = &service;
    editor::ai::JsonValue run = editor::ai::JsonValue::MakeObject();
    run.Set("t", editor::ai::JsonValue("build.run"));
    const editor::ai::JsonValue requested = Send("command", std::move(run));
    ASSERT_NE(requested.Find("result"), nullptr) << editor::ai::SerializeJson(requested);
    const std::string requestId = requested.Find("result")->Find("managedRequestId")->AsString();
    const std::string fingerprint = requested.Find("result")->Find("sourceFingerprint")->AsString();
    EXPECT_EQ(fingerprint.size(), 16u);
    editor::ai::JsonValue query = editor::ai::JsonValue::MakeObject();
    query.Set("t", editor::ai::JsonValue("build.status"));
    query.Set("managedRequestId", editor::ai::JsonValue(requestId));
    const editor::ai::JsonValue response = Send("query", std::move(query));
    ASSERT_NE(response.Find("result"), nullptr) << editor::ai::SerializeJson(response);
    const editor::ai::JsonValue* managed = response.Find("result")->Find("managed");
    ASSERT_NE(managed, nullptr);
    const editor::ai::JsonValue* record = managed->Find("request");
    ASSERT_NE(record, nullptr);
    EXPECT_EQ(record->Find("managedRequestId")->AsString(), requestId);
    EXPECT_EQ(record->Find("sourceFingerprint")->AsString(), fingerprint);
    EXPECT_EQ(record->Find("state")->AsString(), "scanning");
    EXPECT_FALSE(record->Find("terminal")->AsBool());
    EXPECT_TRUE(managed->Find("busy")->AsBool());
    // 他のビルドを実行中として監視だけを進め、このテストは子プロセスを開始しない。
    service.Tick(nullptr, true, 0.5f, true);
    EXPECT_EQ(service.Builds().Find(requestId)->state, editor::ManagedBuildState::QUEUED);
    service.Shutdown(nullptr);
    EXPECT_EQ(service.Builds().Find(requestId)->state, editor::ManagedBuildState::FAILED);
    EXPECT_EQ(service.Builds().Find(requestId)->errorCode, "MANAGED_BUILD_SHUTDOWN");
    Context().managedScripts = nullptr;
}

/// @brief Automatic source monitoring supersedes the explicit request before starting any build.
TEST_F(ManagedScriptBuildTest, AutomaticSourceMonitoringSupersedesTheExplicitRequestBeforeStartingAnyBuild)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project Sdk=\"Microsoft.NET.Sdk\" />"));
    ASSERT_TRUE(util::file_io::WriteText(File("Assets/Scripts/Probe.cs"), "class Probe {}\n"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    editor::ManagedScriptEditor service(std::make_unique<ManualManagedSourceWatcher>());
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable()) << service.AvailabilityDiagnostic();
    std::string explicitRequest;
    ASSERT_TRUE(service.RequestBuild(explicitRequest));
    service.Tick(nullptr, false, 0.0f, true);
    const std::uint64_t requestedVersion = service.Builds().Find(explicitRequest)->sourceFingerprint;
    ASSERT_TRUE(util::file_io::WriteText(File("Assets/Scripts/Probe.cs"), "class Probe { int changed; }\n"));
    // コンパイルを保留したまま自動監視だけを進め、明示要求の版固定を検証する。
    service.Tick(nullptr, false, 0.5f, true);
    const editor::ManagedBuildRequest* old = service.Builds().Find(explicitRequest);
    ASSERT_NE(old, nullptr);
    EXPECT_EQ(old->state, editor::ManagedBuildState::SUPERSEDED);
    EXPECT_EQ(old->sourceFingerprint, requestedVersion);
    const editor::ManagedBuildRequest* replacement = service.Builds().Latest();
    ASSERT_NE(replacement, nullptr);
    EXPECT_TRUE(replacement->automatic);
    EXPECT_NE(replacement->managedRequestId, explicitRequest);
    EXPECT_NE(replacement->sourceFingerprint, requestedVersion);
    EXPECT_EQ(replacement->state, editor::ManagedBuildState::QUEUED);
    std::string joined;
    ASSERT_TRUE(service.RequestBuild(joined));
    EXPECT_EQ(joined, replacement->managedRequestId);
    service.Shutdown(nullptr);
}

/// @brief Source request waits for its refresh ticket and never starts from an older snapshot.
TEST_F(ManagedScriptBuildTest, SourceRequestWaitsForItsRefreshTicketAndNeverStartsFromAnOlderSnapshot)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(File("Assets/Scripts/Probe.cs"), "class Probe {}"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    ManualManagedSourceWatcher* control = watcher.get();
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable());
    std::string request;
    ASSERT_TRUE(service.RequestBuild(request));
    control->hold = true;
    service.Tick(nullptr, false, 1.0f, false);
    EXPECT_EQ(service.Builds().Find(request)->state, editor::ManagedBuildState::SCANNING);
    EXPECT_EQ(service.Builds().Find(request)->candidateId, "");
    EXPECT_EQ(service.Builds().Find(request)->sourceFingerprint, 0u);
    control->hold = false;
    control->usePublishedRevision = true;
    control->publishedRevision = control->requestedRevision - 1;
    service.Tick(nullptr, false, 1.0f, false);
    EXPECT_EQ(service.Builds().Find(request)->state, editor::ManagedBuildState::SCANNING);
    EXPECT_EQ(service.Builds().Find(request)->candidateId, "");
    control->usePublishedRevision = false;
    service.Tick(nullptr, false, 0.0f, true);
    EXPECT_EQ(service.Builds().Find(request)->state, editor::ManagedBuildState::QUEUED);
    EXPECT_NE(service.Builds().Find(request)->sourceFingerprint, 0u);
    service.Shutdown(nullptr);
}

/// @brief Stop requires explicit edit apply for scanning and queued play requests.
TEST_F(ManagedScriptBuildTest, StopRequiresExplicitEditApplyForScanningAndQueuedPlayRequests)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    ASSERT_TRUE(util::file_io::WriteText(File("Assets/Scripts/Probe.cs"), "class Probe {}"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    for (const bool queued : {false, true}) {
        auto watcher = std::make_unique<ManualManagedSourceWatcher>();
        ManualManagedSourceWatcher* control = watcher.get();
        editor::ManagedScriptEditor service(std::move(watcher));
        service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
        ASSERT_TRUE(service.IsAvailable());
        service.BeginPlaySession();
        std::string request;
        ASSERT_TRUE(service.RequestBuild(request));
        if (queued) {
            service.Tick(nullptr, false, 0.0f, true);
        }
        ASSERT_EQ(service.Builds().Find(request)->state,
            queued ? editor::ManagedBuildState::QUEUED : editor::ManagedBuildState::SCANNING);
        control->hold = true;
        service.EndPlaySession();
        EXPECT_TRUE(service.RequiresExplicitEditApply());
        service.Tick(nullptr, true, 1.0f, true);
        EXPECT_TRUE(service.RequiresExplicitEditApply());
        EXPECT_EQ(service.Builds().Find(request)->appliedGeneration, 0U);
        EXPECT_EQ(service.AppliedGeneration(), 0U);
        const auto stopRevision = control->requestedRevision;
        control->hold = false;
        control->usePublishedRevision = true;
        control->publishedRevision = stopRevision - 1;
        service.Tick(nullptr, true, 0.0f, true);
        EXPECT_TRUE(service.IsBusy());
        EXPECT_TRUE(service.RequiresExplicitEditApply());
        EXPECT_EQ(service.AppliedGeneration(), 0U);
        EXPECT_EQ(service.AvailabilityDiagnostic(),
            "Waiting for a fresh post-Stop source snapshot before automatic Edit apply.");
        control->usePublishedRevision = false;
        service.Tick(nullptr, true, 0.0f, true);
        EXPECT_TRUE(service.RequiresExplicitEditApply());
        EXPECT_EQ(service.Builds().Find(request)->appliedGeneration, 0U);
        EXPECT_TRUE(service.AvailabilityDiagnostic().empty());
        std::string joined;
        ASSERT_TRUE(service.RequestBuild(joined));
        EXPECT_EQ(joined, request);
        EXPECT_FALSE(service.RequiresExplicitEditApply());
        service.Shutdown(nullptr);
    }
}

/// @brief Stop requires explicit edit apply while compiled play output awaits verification.
TEST_F(ManagedScriptBuildTest, StopRequiresExplicitEditApplyWhileCompiledPlayOutputAwaitsVerification)
{
    editor::ManagedScriptPublicationState publication;
    editor::ManagedSourceSnapshot source;
    source.fingerprint = 701;
    source.revision = 1;
    source.valid = true;
    publication.BeginPlay(source);
    publication.AwaitCompileVerification(2);
    ASSERT_TRUE(publication.HasPendingVerification());

    publication.EndPlay(false, false, 3);

    EXPECT_TRUE(publication.RequiresExplicitEditApply());
    EXPECT_TRUE(publication.HasCompileVerification());
    EXPECT_FALSE(publication.CanAutomaticallyApply(true));
    EXPECT_FALSE(publication.TryCompleteCompileVerification(1));
    EXPECT_TRUE(publication.TryCompleteCompileVerification(2));
    EXPECT_TRUE(publication.HasPendingVerification());
    source.revision = 3;
    EXPECT_EQ(publication.VerifyStoppedSource(source), editor::ManagedStopVerification::UNCHANGED);
    EXPECT_FALSE(publication.HasPendingVerification());
    EXPECT_FALSE(publication.CanAutomaticallyApply(true));
    EXPECT_TRUE(publication.RequestExplicitApply());
    EXPECT_TRUE(publication.CanAutomaticallyApply(true));

    editor::ManagedScriptEditor unchanged;
    unchanged.BeginPlaySession();
    unchanged.EndPlaySession();
    EXPECT_FALSE(unchanged.RequiresExplicitEditApply());
}

/// @brief Stop verifies unobserved play source edits before automatic edit apply.
TEST_F(ManagedScriptBuildTest, StopVerifiesUnobservedPlaySourceEditsBeforeAutomaticEditApply)
{
    editor::ManagedScriptPublicationState publication;
    editor::ManagedSourceSnapshot source;
    source.fingerprint = 701;
    source.revision = 1;
    source.valid = true;
    publication.BeginPlay(source);
    publication.EndPlay(false, false, 2);
    ASSERT_TRUE(publication.HasPendingVerification());
    EXPECT_FALSE(publication.RequiresExplicitEditApply());
    EXPECT_FALSE(publication.CanAutomaticallyApply(true));
    source.revision = 2;
    EXPECT_EQ(publication.VerifyStoppedSource(source), editor::ManagedStopVerification::UNCHANGED);
    EXPECT_FALSE(publication.HasPendingVerification());
    EXPECT_TRUE(publication.CanAutomaticallyApply(true));

    publication.BeginPlay(source);
    publication.EndPlay(false, false, 3);
    source.fingerprint = 702;

    EXPECT_EQ(publication.VerifyStoppedSource(source), editor::ManagedStopVerification::WAITING);
    EXPECT_TRUE(publication.HasPendingVerification());
    EXPECT_FALSE(publication.RequiresExplicitEditApply());
    EXPECT_FALSE(publication.CanAutomaticallyApply(true));
    source.revision = 3;
    source.valid = false;
    EXPECT_EQ(publication.VerifyStoppedSource(source), editor::ManagedStopVerification::WAITING);
    EXPECT_TRUE(publication.HasPendingVerification());
    EXPECT_FALSE(publication.CanAutomaticallyApply(true));
    source.valid = true;
    EXPECT_EQ(publication.VerifyStoppedSource(source), editor::ManagedStopVerification::CHANGED);
    EXPECT_FALSE(publication.HasPendingVerification());
    EXPECT_TRUE(publication.RequiresExplicitEditApply());
    EXPECT_FALSE(publication.CanAutomaticallyApply(true));
}

class ManagedGenerationCleanupTest : public ManagedScriptBuildTest {
protected:
    void SetUp() override
    {
        ManagedScriptBuildTest::SetUp();
        TaskSystem::Init(1);
    }
    void TearDown() override
    {
        TaskSystem::Shutdown();
        ManagedScriptBuildTest::TearDown();
    }
    void DrainCleanup(editor::ManagedScriptEditor& service)
    {
        TaskSystem::Submit([] {}).get();
        service.Tick(nullptr, true, 0.0f, true);
        TaskSystem::Submit([] {}).get();
        service.Tick(nullptr, true, 0.0f, true);
    }
};

/// @brief Generation cleanup does not wait for disk and removes only recorded outputs inside the exact output root.
TEST_F(ManagedGenerationCleanupTest, GenerationCleanupDoesNotWaitForDiskAndRemovesOnlyRecordedOutputsInsideTheExactOutputRoot)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    const std::filesystem::path output = File("Library/ManagedScripts") /
        std::filesystem::path(FBZZ_MANAGED_HOST_TEST_DIRECTORY).parent_path().filename();
    const std::filesystem::path retired = output / "generation-1-1";
    const std::filesystem::path pending = output / "generation-1-1.pending";
    const std::filesystem::path unowned = output / "generation-9-9";
    ASSERT_TRUE(util::dir_util::EnsureDirectory(retired));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(pending));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(unowned));
    const std::string ledger = util::path_util::ToUtf8(retired) + '\n' +
        util::path_util::ToUtf8(pending) + '\n' + util::path_util::ToUtf8(File("Assets")) + '\n';
    ASSERT_TRUE(util::file_io::WriteText(output / "owned-generations.txt", ledger));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    watcher->hold = true;
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable());
    std::binary_semaphore entered{0};
    std::binary_semaphore resume{0};
    auto blocker = TaskSystem::Submit([&] { entered.release(); resume.acquire(); });
    entered.acquire();
    const bool previousRecording = profiler::Profiler::IsEnabled();
    const bool previousRequested = profiler::Profiler::IsRecordingRequested();
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    service.Tick(nullptr, false, 1.0f, true);
    profiler::Profiler::EndFrame();
    const auto cleanupRecorded = [] {
        const auto& records = profiler::Profiler::GetLastFrameRecords();
        return std::any_of(records.begin(), records.end(), [](const auto& record) {
            return std::string_view(record.name) == "ManagedHotReload::CleanupGenerations";
        });
    };
    EXPECT_FALSE(cleanupRecorded());
    EXPECT_TRUE(util::file_io::Exists(retired));
    EXPECT_TRUE(util::file_io::Exists(pending));
    profiler::Profiler::BeginFrame();
    service.Tick(nullptr, true, 1.0f, true);
    profiler::Profiler::EndFrame();
    EXPECT_FALSE(cleanupRecorded());
    EXPECT_TRUE(util::file_io::Exists(retired));
    EXPECT_TRUE(util::file_io::Exists(pending));
    service.Tick(nullptr, true, 10.0f, true);
    EXPECT_EQ(TaskSystem::GetStats().queuedCount, 1);
    resume.release();
    blocker.get();
    // 単一 worker の FIFO 後続タスクで削除完了を確定し、実時間や sleep で推測しない。
    DrainCleanup(service);
    EXPECT_FALSE(util::file_io::Exists(retired));
    EXPECT_FALSE(util::file_io::Exists(pending));
    EXPECT_TRUE(util::file_io::Exists(unowned));
    EXPECT_TRUE(util::file_io::Exists(File("Assets")));
    // 保存された所有世代が空になれば、待機フレームに削除・再確認の区間を記録しない。
    for (int idleFrame = 0; idleFrame < 3; ++idleFrame) {
        profiler::Profiler::BeginFrame();
        service.Tick(nullptr, false, 1.0f, true);
        profiler::Profiler::EndFrame();
        EXPECT_FALSE(cleanupRecorded());
    }
    profiler::Profiler::SetEnabled(previousRecording);
    profiler::Profiler::RequestRecording(previousRequested);
    service.Shutdown(nullptr);
}

/// @brief Locked generation remains owned and is retried after the file closes.
TEST_F(ManagedGenerationCleanupTest, LockedGenerationRemainsOwnedAndIsRetriedAfterTheFileCloses)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    const std::filesystem::path output = File("Library/ManagedScripts") /
        std::filesystem::path(FBZZ_MANAGED_HOST_TEST_DIRECTORY).parent_path().filename();
    const std::filesystem::path retired = output / "generation-2-1";
    ASSERT_TRUE(util::dir_util::EnsureDirectory(retired));
    ASSERT_TRUE(util::file_io::WriteText(retired / "Locked.dll", "fixture"));
    const std::string ledger = util::path_util::ToUtf8(retired) + '\n';
    ASSERT_TRUE(util::file_io::WriteText(output / "owned-generations.txt", ledger));
    std::ifstream locked(retired / "Locked.dll", std::ios::binary);
    ASSERT_TRUE(locked.is_open());
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    watcher->hold = true;
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable());

    service.Tick(nullptr, true, 1.0f, true);
    DrainCleanup(service);
    EXPECT_TRUE(util::file_io::Exists(retired / "Locked.dll"));
    std::string saved;
    ASSERT_TRUE(util::file_io::ReadText(output / "owned-generations.txt", saved));
    EXPECT_EQ(saved, ledger);

    locked.close();
    service.Tick(nullptr, true, 1.0f, true);
    DrainCleanup(service);
    EXPECT_FALSE(util::file_io::Exists(retired));
    ASSERT_TRUE(util::file_io::ReadText(output / "owned-generations.txt", saved));
    EXPECT_TRUE(saved.empty());
    service.Shutdown(nullptr);
}

/// @brief Shutdown drains queued cleanup before returning.
TEST_F(ManagedGenerationCleanupTest, ShutdownDrainsQueuedCleanupBeforeReturning)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    const std::filesystem::path output = File("Library/ManagedScripts") /
        std::filesystem::path(FBZZ_MANAGED_HOST_TEST_DIRECTORY).parent_path().filename();
    const std::filesystem::path retired = output / "generation-3-1";
    const std::filesystem::path unowned = output / "generation-3-2";
    ASSERT_TRUE(util::dir_util::EnsureDirectory(retired));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(unowned));
    ASSERT_TRUE(util::file_io::WriteText(retired / "Retired.dll", "fixture"));
    ASSERT_TRUE(util::file_io::WriteText(output / "owned-generations.txt",
        util::path_util::ToUtf8(retired) + '\n'));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    watcher->hold = true;
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable());

    service.Tick(nullptr, true, 1.0f, true);
    service.Shutdown(nullptr);

    EXPECT_FALSE(util::file_io::Exists(retired));
    EXPECT_TRUE(util::file_io::Exists(unowned));
    std::string saved;
    ASSERT_TRUE(util::file_io::ReadText(output / "owned-generations.txt", saved));
    EXPECT_TRUE(saved.empty());
}

/// @brief Content receipt failure retries the request and preserves the previous generation.
TEST_F(ManagedScriptBuildTest, ContentReceiptFailureRetriesTheRequestAndPreservesThePreviousGeneration)
{
    editor::ManagedBuildHistory history;
    const std::string request = history.Queue(450, false, 3);
    history.BeginCompile(request, "changed-during-build");
    EXPECT_FALSE(history.CompleteCompile(request, 450, {.success = false, .assemblyExists = false, .exitCode = 1, .log = "ERROR managed FBZZ0102 Managed inputs changed during compilation\n"}));
    ASSERT_NE(history.Find(request), nullptr);
    EXPECT_EQ(history.Find(request)->state, editor::ManagedBuildState::QUEUED);
    EXPECT_EQ(history.Find(request)->previousGeneration, 3u);
    EXPECT_EQ(history.Find(request)->appliedGeneration, 0u);
    EXPECT_EQ(history.Find(request)->errorCode, "SOURCE_CHANGED_DURING_BUILD");
}

/// @brief Project added after initialization becomes available without restart.
TEST_F(ManagedScriptBuildTest, ProjectAddedAfterInitializationBecomesAvailableWithoutRestart)
{
    ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scripts")));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    editor::ManagedScriptEditor service(std::make_unique<ManualManagedSourceWatcher>());
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    EXPECT_FALSE(service.IsAvailable());
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    service.Tick(nullptr, false, 0.5f, true);
    EXPECT_TRUE(service.IsAvailable());
    service.Shutdown(nullptr);
}

/// @brief The threaded source watcher stops promptly instead of waiting out its 500 ms poll.
/// @note ThreadedManagedSourceWatcher::Stop used to call request_stop and notify_all without holding the mutex that the worker's wait predicate runs under, so a notification sent between the predicate and the sleep was lost and join waited up to 500 ms. The race is not reproducible on demand, so this repeats start/stop and bounds the total time.
TEST_F(ManagedScriptBuildTest, ThreadedSourceWatcherStopReturnsWithoutWaitingForThePollInterval)
{
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    constexpr int kRounds = 8;
    const auto begin = std::chrono::steady_clock::now();
    for (int round = 0; round < kRounds; ++round) {
        // No watcher is injected, so Init starts the real ThreadedManagedSourceWatcher.
        editor::ManagedScriptEditor service;
        service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
        ASSERT_TRUE(service.IsAvailable()) << service.AvailabilityDiagnostic();
        // Let the worker finish its first scan and go to sleep in wait_for.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        service.Shutdown(nullptr);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin);
    // A lost notification costs 500 ms per round, so 8 rounds would take over 4 s. A correct Stop is bounded by the first scan only.
    EXPECT_LT(elapsed.count(), 3000);
}

/// @brief Default cache scope keeps legacy manifest root.
TEST_F(ManagedScriptBuildTest, DefaultCacheScopeKeepsLegacyManifestRoot)
{
    ScopedManagedCacheEnvironment environment(nullptr);
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    auto* control = watcher.get();
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable()) << service.AvailabilityDiagnostic();
    const auto expected = File("Library/ManagedScripts") /
        std::filesystem::path(FBZZ_MANAGED_HOST_TEST_DIRECTORY).parent_path().filename() / "inputs.txt";
    EXPECT_EQ(control->startedManifest, expected);
    service.Shutdown(nullptr);
}

/// @brief Explicit cache scope uses separate manifest and preserves legacy receipt.
TEST_F(ManagedScriptBuildTest, ExplicitCacheScopeUsesSeparateManifestAndPreservesLegacyReceipt)
{
    ScopedManagedCacheEnvironment environment(L"world-ui-preview");
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    const auto legacy = File("Library/ManagedScripts") /
        std::filesystem::path(FBZZ_MANAGED_HOST_TEST_DIRECTORY).parent_path().filename();
    ASSERT_TRUE(util::dir_util::EnsureDirectory(legacy));
    ASSERT_TRUE(util::file_io::WriteText(legacy / "inputs.txt", "legacy inputs"));
    ASSERT_TRUE(util::file_io::WriteText(legacy / "current.txt", "legacy-generation"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    auto* control = watcher.get();
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable()) << service.AvailabilityDiagnostic();
    EXPECT_EQ(control->startedManifest, legacy / "world-ui-preview" / "inputs.txt");
    std::string value;
    ASSERT_TRUE(util::file_io::ReadText(legacy / "inputs.txt", value));
    EXPECT_EQ(value, "legacy inputs");
    ASSERT_TRUE(util::file_io::ReadText(legacy / "current.txt", value));
    EXPECT_EQ(value, "legacy-generation");
    service.Shutdown(nullptr);
}

/// @brief Invalid cache scope never starts the source watcher.
TEST_F(ManagedScriptBuildTest, InvalidCacheScopeNeverStartsTheSourceWatcher)
{
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    for (const std::wstring scope : {std::wstring(L".."), std::wstring(L"../outside"), std::wstring(L"a\\b"),
            std::wstring(L"K:\\outside"), std::wstring(L"a/b"), std::wstring(L"bad scope"),
            std::wstring(L"CON"), std::wstring(L"generation-1-1"), std::wstring(65, L'x')}) {
        ScopedManagedCacheEnvironment environment(scope.c_str());
        auto watcher = std::make_unique<ManualManagedSourceWatcher>();
        auto* control = watcher.get();
        editor::ManagedScriptEditor service(std::move(watcher));
        service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
        EXPECT_FALSE(service.IsAvailable());
        EXPECT_TRUE(control->startedManifest.empty());
        EXPECT_NE(service.AvailabilityDiagnostic().find("FBZZ_MANAGED_CACHE_SCOPE"), std::string::npos);
        service.Shutdown(nullptr);
    }
}

/// @brief Scoped cleanup never removes another editors legacy generation.
TEST_F(ManagedGenerationCleanupTest, ScopedCleanupNeverRemovesAnotherEditorsLegacyGeneration)
{
    ScopedManagedCacheEnvironment environment(L"world-ui-preview");
    ASSERT_TRUE(util::file_io::WriteText(File("Fixture.Scripts.csproj"), "<Project />"));
    const auto legacy = File("Library/ManagedScripts") /
        std::filesystem::path(FBZZ_MANAGED_HOST_TEST_DIRECTORY).parent_path().filename();
    const auto output = legacy / "world-ui-preview";
    const auto legacyGeneration = legacy / "generation-8-1";
    const auto scopedGeneration = output / "generation-9-1";
    ASSERT_TRUE(util::dir_util::EnsureDirectory(legacyGeneration));
    ASSERT_TRUE(util::dir_util::EnsureDirectory(scopedGeneration));
    const auto legacyLedger = util::path_util::ToUtf8(legacyGeneration) + '\n';
    ASSERT_TRUE(util::file_io::WriteText(legacy / "owned-generations.txt", legacyLedger));
    ASSERT_TRUE(util::file_io::WriteText(output / "owned-generations.txt",
        legacyLedger + util::path_util::ToUtf8(scopedGeneration) + '\n'));
    ASSERT_TRUE(scene::ManagedScriptRuntime::Instance().Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY));
    auto watcher = std::make_unique<ManualManagedSourceWatcher>();
    watcher->hold = true;
    editor::ManagedScriptEditor service(std::move(watcher));
    service.Init(ProjectRoot(), FBZZ_SOURCE_DIR);
    ASSERT_TRUE(service.IsAvailable()) << service.AvailabilityDiagnostic();
    service.Tick(nullptr, true, 10.0f, true);
    DrainCleanup(service);
    EXPECT_FALSE(util::file_io::Exists(scopedGeneration));
    EXPECT_TRUE(util::file_io::Exists(legacyGeneration));
    std::string value;
    ASSERT_TRUE(util::file_io::ReadText(legacy / "owned-generations.txt", value));
    EXPECT_EQ(value, legacyLedger);
    service.Shutdown(nullptr);
}

} /// @note namespace fbzz::tests
