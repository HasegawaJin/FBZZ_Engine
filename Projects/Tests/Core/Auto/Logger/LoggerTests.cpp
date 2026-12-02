/// @file    LoggerTests.cpp
/// @brief   Logger のレベルフィルタと非所有 Sink 契約を自動検証する。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @see Docs/conventions/test.md 記録用 fake と配送回数を検証する mock の使い分け。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/LogSinks.hpp>

#include <Engine/Core/Diagnostics/ILogSink.hpp>
#include <Engine/Core/Diagnostics/Logger.hpp>
#include <Core/Util/ExternalCallbackBoundary.hpp>
#include <Core/Util/HResult.hpp>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace fbzz::tests {

using ::testing::_;
using ::testing::Field;
using ::testing::InSequence;
using ::testing::NiceMock;

class LoggerTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        // このテストだけは DEBUG まで通す。TearDown で既定へ戻る。
        SetLogLevel(core::LogLevel::DEBUG);
    }

    /// @note Logger は sink を所有しない。ローカル変数にすると解除より先に破棄され、次のテストが破棄済みポインタを呼びに行く。
    testkit::RecordingLogSink sink;
};

/// @name 配送内容

namespace {
/// @brief 2 回目は成功する式を検査し、失敗時の意図したブレークポイントだけをテスト内で受ける。
/// @param[in] firstResult 最初の評価で返す HRESULT。
/// @param[in,out] calls 式を評価するたびに加算する回数。
bool CheckFirstHResult(HRESULT firstResult, int& calls)
{
    __try {
        FBZZ_HR_CHECK(++calls == 1 ? firstResult : S_OK);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_BREAKPOINT ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}
}

/// @brief 失敗した呼び出しを再実行せず、最初に返されたエラーコードを記録する。
TEST_F(LoggerTest, HResultCheckEvaluatesOnceAndLogsTheOriginalFailure)
{
    testkit::ScopedLogSink scoped(&sink);
    int calls = 0;
    EXPECT_FALSE(CheckFirstHResult(E_FAIL, calls));
    EXPECT_EQ(calls, 1);
    EXPECT_THAT(sink.entries, ::testing::ElementsAre(
        Field(&core::LogEntry::message, ::testing::HasSubstr("0x80004005"))));
}

/// @brief S_FALSE も成功として扱い、エラーログを送らない。
TEST_F(LoggerTest, HResultCheckAcceptsPositiveSuccessOnce)
{
    testkit::ScopedLogSink scoped(&sink);
    int calls = 0;
    EXPECT_TRUE(CheckFirstHResult(S_FALSE, calls));
    EXPECT_EQ(calls, 1);
    EXPECT_TRUE(sink.entries.empty());
}

/// @brief Delivers formatted entries to registered sink.
TEST_F(LoggerTest, DeliversFormattedEntriesToRegisteredSink)
{
    testkit::ScopedLogSink scoped(&sink);

    core::Logger::Info("value=%d", 42);

    ASSERT_EQ(sink.entries.size(), 1u);
    EXPECT_EQ(sink.entries.front().level, core::LogLevel::INFO);
    EXPECT_NE(sink.entries.front().message.find("42"), std::string::npos);
}

/// @brief Windows コンソールの画面バッファに日本語を Unicode で出力する。
TEST_F(LoggerTest, WritesJapaneseToWindowsConsole)
{
    if (GetConsoleOutputCP() == 0) {
        GTEST_SKIP() << "Windows console is unavailable";
    }

    // 表示中の画面を汚さず、実際のコンソール出力を読み戻せるようにする。
    const HANDLE originalOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    const HANDLE screenBuffer = CreateConsoleScreenBuffer(
        GENERIC_READ | GENERIC_WRITE, 0, nullptr, CONSOLE_TEXTMODE_BUFFER, nullptr);
    const bool hasScreenBuffer = screenBuffer != INVALID_HANDLE_VALUE;
    const std::unique_ptr<void, decltype(&CloseHandle)> screenBufferOwner(
        hasScreenBuffer ? screenBuffer : nullptr, &CloseHandle);
    ASSERT_TRUE(hasScreenBuffer && SetStdHandle(STD_OUTPUT_HANDLE, screenBuffer));

    core::Logger::Info("CSOを更新しました");
    const bool restoredOutput = SetStdHandle(STD_OUTPUT_HANDLE, originalOutput) != FALSE;

    // 最初の全角文字が読み取り範囲に収まるよう、後続セルも含めて読む。
    constexpr std::wstring_view EXPECTED = L"[INFO]  CSOを";
    constexpr DWORD BUFFER_CELLS = static_cast<DWORD>(EXPECTED.size() + 1);
    wchar_t output[BUFFER_CELLS]{};
    DWORD charactersRead = 0;
    const bool readOutput = ReadConsoleOutputCharacterW(
        screenBuffer, output, BUFFER_CELLS, {0, 0}, &charactersRead) != FALSE;
    const std::wstring_view actual(output, charactersRead);
    EXPECT_TRUE(restoredOutput && readOutput && actual.starts_with(EXPECTED))
        << "restored=" << restoredOutput << " read=" << readOutput << " output=" << std::wstring(actual);
}

/// @brief Filters entries below the minimum level.
TEST_F(LoggerTest, FiltersEntriesBelowTheMinimumLevel)
{
    testkit::ScopedLogSink scoped(&sink);
    SetLogLevel(core::LogLevel::WARNING);

    core::Logger::Debug("debug");
    core::Logger::Info("info");
    core::Logger::Warn("warning");
    core::Logger::Error("error");

    ASSERT_EQ(sink.entries.size(), 2u);
    EXPECT_EQ(sink.entries[0].level, core::LogLevel::WARNING);
    EXPECT_EQ(sink.entries[1].level, core::LogLevel::LOG_ERROR);
    EXPECT_EQ(sink.CountOf(core::LogLevel::INFO), 0u);
}

/// @brief Remove sink stops further delivery.
TEST_F(LoggerTest, RemoveSinkStopsFurtherDelivery)
{
    core::Logger::AddSink(&sink);
    core::Logger::Info("before");
    core::Logger::RemoveSink(&sink);
    core::Logger::Info("after");

    ASSERT_EQ(sink.entries.size(), 1u);
    EXPECT_NE(sink.Find("before"), nullptr);
    EXPECT_EQ(sink.Find("after"), nullptr);
}

/// @brief At functions keep the message usable.
TEST_F(LoggerTest, AtFunctionsKeepTheMessageUsable)
{
    testkit::ScopedLogSink scoped(&sink);

    core::Logger::WarnAt("LoggerTests.cpp", 42, "manual location");

    ASSERT_EQ(sink.entries.size(), 1u);
    EXPECT_EQ(sink.entries.front().level, core::LogLevel::WARNING);
    EXPECT_NE(sink.Find("manual location"), nullptr);
}

/// @name 呼ばれ方の契約 (gmock)

class LoggerCallTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        SetLogLevel(core::LogLevel::DEBUG);
    }

    testkit::MockLogSink mock;
};

/// @brief Does not call the sink for entries below the minimum level.
TEST_F(LoggerCallTest, DoesNotCallTheSinkForEntriesBelowTheMinimumLevel)
{
    // 配送しない契約は呼ばれた時点で検出する。
    testkit::ScopedLogSink scoped(&mock);
    SetLogLevel(core::LogLevel::LOG_ERROR);

    EXPECT_CALL(mock, OnLog(_)).Times(0);

    core::Logger::Debug("dropped");
    core::Logger::Info("dropped");
    core::Logger::Warn("dropped");
}

/// @brief Delivers each entry to the sink exactly once.
TEST_F(LoggerCallTest, DeliversEachEntryToTheSinkExactlyOnce)
{
    testkit::ScopedLogSink scoped(&mock);

    EXPECT_CALL(mock, OnLog(Field(&core::LogEntry::level, core::LogLevel::WARNING))).Times(1);

    core::Logger::Warn("once");
}

/// @brief Delivers entries in the order they were logged.
TEST_F(LoggerCallTest, DeliversEntriesInTheOrderTheyWereLogged)
{
    testkit::ScopedLogSink scoped(&mock);

    InSequence ordered;
    EXPECT_CALL(mock, OnLog(Field(&core::LogEntry::level, core::LogLevel::INFO)));
    EXPECT_CALL(mock, OnLog(Field(&core::LogEntry::level, core::LogLevel::WARNING)));
    EXPECT_CALL(mock, OnLog(Field(&core::LogEntry::level, core::LogLevel::LOG_ERROR)));

    core::Logger::Info("first");
    core::Logger::Warn("second");
    core::Logger::Error("third");
}

/// @brief Delivers the same entry to every registered sink.
TEST_F(LoggerCallTest, DeliversTheSameEntryToEveryRegisteredSink)
{
    // 配送以外の mock 呼び出しはこの契約の対象外。
    NiceMock<testkit::MockLogSink> second;

    testkit::ScopedLogSink scopedFirst(&mock);
    testkit::ScopedLogSink scopedSecond(&second);

    EXPECT_CALL(mock, OnLog(_)).Times(1);
    EXPECT_CALL(second, OnLog(_)).Times(1);

    core::Logger::Error("broadcast");
}

/// @brief Completes owner thread observers before sink delivery.
TEST_F(LoggerCallTest, CompletesOwnerThreadObserversBeforeSinkDelivery)
{
    testkit::ScopedLogSink registered(&mock);
    std::vector<int> order;
    auto append = [](void* context) {
        static_cast<std::vector<int>*>(context)->push_back(1);
        return true;
    };
    core::ExternalCallbackScope outer(append, &order);
    auto complete = [](void* context) {
        static_cast<std::vector<int>*>(context)->push_back(2);
        return false;
    };
    {
        core::ExternalCallbackScope inner(complete, &order);
        EXPECT_CALL(mock, OnLog(_)).WillOnce([&](const core::LogEntry&) {
            EXPECT_EQ(order, (std::vector<int>{1, 2}));
        });
        core::Logger::Info("completed or invalidated before callback");
    }
    order.clear();
    EXPECT_CALL(mock, OnLog(_)).WillOnce([&](const core::LogEntry&) {
        EXPECT_EQ(order, (std::vector<int>{1}));
    });
    core::Logger::Info("outer scope remains active");
}

/// @brief Filtered entries do not complete pending work.
TEST_F(LoggerCallTest, FilteredEntriesDoNotCompletePendingWork)
{
    testkit::ScopedLogSink registered(&mock);
    int observations = 0;
    core::ExternalCallbackScope scope([](void* context) {
        ++*static_cast<int*>(context);
        return true;
    }, &observations);
    SetLogLevel(core::LogLevel::LOG_ERROR);
    EXPECT_CALL(mock, OnLog(_)).Times(0);
    core::Logger::Info("filtered");
    EXPECT_EQ(observations, 0);
}

/// @brief Observer scopes stay on their owner thread.
TEST_F(LoggerCallTest, ObserverScopesStayOnTheirOwnerThread)
{
    int ownerObservations = 0;
    core::ExternalCallbackScope owner([](void* context) {
        ++*static_cast<int*>(context);
        return true;
    }, &ownerObservations);
    bool workerSucceeded = false;
    int workerObservations = 0;
    std::thread worker([&] {
        core::ExternalCallbackScope scope([](void* context) {
            ++*static_cast<int*>(context);
            return false;
        }, &workerObservations);
        workerSucceeded = core::NotifyBeforeExternalCallback();
    });
    worker.join();
    EXPECT_FALSE(workerSucceeded);
    EXPECT_EQ(workerObservations, 1);
    EXPECT_EQ(ownerObservations, 0);
    EXPECT_TRUE(core::NotifyBeforeExternalCallback());
    EXPECT_EQ(ownerObservations, 1);
}

} /// @note namespace fbzz::tests
