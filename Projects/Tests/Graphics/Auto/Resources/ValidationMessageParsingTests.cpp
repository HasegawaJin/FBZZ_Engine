/// @file    ValidationMessageParsingTests.cpp
/// @brief   エンジンが実際に出した検証メッセージのログを、GPU テストの共通の判定が見分けることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note ここが壊れると、GPU テストは検証メッセージが出ても合格する。検証レイヤーは要らないので、通常の CTest で動かす。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/LogSinks.hpp>
#include <TestKit/Graphics/ValidationMessages.hpp>
#include <Core/Logger/Logger.hpp>
#include "RHI/Platform/GpuValidation.hpp"

#include <string>
#include <utility>

namespace fbzz::tests {
namespace {
using testkit::ParseValidationMessage;
using testkit::ValidationSeverity;

constexpr int D3D12_CORRUPTION = 0; ///< D3D12_MESSAGE_SEVERITY_CORRUPTION。
constexpr int D3D12_ERROR = 1; ///< D3D12_MESSAGE_SEVERITY_ERROR。
constexpr int D3D12_WARNING = 2; ///< D3D12_MESSAGE_SEVERITY_WARNING。
constexpr int D3D12_INFO = 3; ///< D3D12_MESSAGE_SEVERITY_INFO。

class ValidationMessageParsingTest : public testkit::Fixture {
protected:
    /// @brief 製品と同じ関数で検証メッセージを 1 件出し、sink に届いた本文を返す。
    std::string Logged(int severity, int id, const char* text)
    {
        m_log.Clear();
        renderer::gpuvalidation::LogMessage(severity, id, text);
        EXPECT_EQ(m_log.entries.size(), 1u);
        return m_log.entries.empty() ? std::string{} : m_log.entries.front().message;
    }

    testkit::RecordingLogSink m_log; ///< 届いたログ。受け口より長く生かす。
    testkit::ScopedLogSink m_sink{&m_log}; ///< m_log を Logger へ登録している間だけ生きる。
};
} // namespace

/// @brief 製品の出力と実際の Logger を通った文から、警告・誤用・破壊のどれも、重大さ・番号・本文を読み取れる。
TEST_F(ValidationMessageParsingTest, ReadsMessagesWrittenByTheEngineThroughTheRealLogger)
{
    const std::pair<int, ValidationSeverity> cases[]{
        {D3D12_WARNING, ValidationSeverity::WARNING},
        {D3D12_ERROR, ValidationSeverity::INVALID_CALL},
        {D3D12_CORRUPTION, ValidationSeverity::CORRUPTION},
    };
    for (const auto& [severity, expected] : cases) {
        const std::string logged = Logged(severity, 820, "ID3D12CommandList::ClearRenderTargetView: slower [slot] (0)");
        SCOPED_TRACE(logged);

        const auto message = ParseValidationMessage(logged);

        ASSERT_TRUE(message.has_value());
        EXPECT_EQ(message->severity, expected);
        EXPECT_EQ(message->IsError(), expected != ValidationSeverity::WARNING);
        EXPECT_EQ(message->id, 820);
        EXPECT_EQ(message->text, "ID3D12CommandList::ClearRenderTargetView: slower [slot] (0)");
    }
}

/// @brief 呼び出し位置の付かない出し方をしても、同じように読み取れる。
TEST_F(ValidationMessageParsingTest, ReadsMessagesWithoutTheSourceLocation)
{
    const auto message = ParseValidationMessage("  [ERROR] (id=597) Width cannot be 0.");

    ASSERT_TRUE(message.has_value());
    EXPECT_TRUE(message->IsError());
    EXPECT_EQ(message->id, 597);
    EXPECT_EQ(message->text, "Width cannot be 0.");
}

/// @brief 番号が同じ 820 でも、消去の色の食い違いと、作成時の色の伝え忘れを分ける。
TEST_F(ValidationMessageParsingTest, SeparatesClearColorMismatchFromAMissingClearValue)
{
    const std::string mismatch = Logged(D3D12_WARNING, 820,
        "ID3D12CommandList::ClearRenderTargetView: The clear values do not match those passed to resource creation.");
    const std::string missing = Logged(D3D12_WARNING, 820,
        "ID3D12CommandList::ClearRenderTargetView: The application did not pass any clear value to resource creation.");

    ASSERT_TRUE(ParseValidationMessage(mismatch).has_value());
    ASSERT_TRUE(ParseValidationMessage(missing).has_value());
    EXPECT_TRUE(ParseValidationMessage(mismatch)->IsClearColorMismatch());
    EXPECT_FALSE(ParseValidationMessage(missing)->IsClearColorMismatch());
}

/// @brief 描画先の無い出力は、番号の合うものだけを見分ける。
TEST_F(ValidationMessageParsingTest, IdentifiesTheOutputThatHasNoRenderTarget)
{
    const std::string logged = Logged(D3D12_WARNING, 679,
        "ID3D12Device::CreateGraphicsPipelineState: The Pixel Shader expects a Render Target View bound to slot 1, "
        "but the graphics pipeline state indicates that none will be bound.");
    const auto message = ParseValidationMessage(logged);

    ASSERT_TRUE(message.has_value());
    EXPECT_TRUE(message->IsUnboundOutput(1));
    EXPECT_FALSE(message->IsUnboundOutput(0));
    EXPECT_FALSE(message->IsUnboundOutput(2));
    EXPECT_FALSE(message->IsClearColorMismatch());
}

/// @brief 情報だけの検証メッセージ、エンジン自身の警告とエラー、本文の途中で書式を引用したログは、検証メッセージとして扱わない。
TEST_F(ValidationMessageParsingTest, IgnoresOrdinaryLogsAndInformationalMessages)
{
    EXPECT_FALSE(ParseValidationMessage(Logged(D3D12_INFO, 1, "Create Buffer")).has_value());

    m_log.Clear();
    FBZZ_LOG_ERROR("DX12Buffer: failed to create a 64 byte buffer");
    FBZZ_LOG_WARN("GpuValidation: message id=820 occurred 9 times; 3 were written to the log");
    FBZZ_LOG_WARN("the previous run wrote:   [ERROR] (id=597) Width cannot be 0.");
    ASSERT_EQ(m_log.entries.size(), 3u);
    for (const auto& entry : m_log.entries) {
        EXPECT_FALSE(ParseValidationMessage(entry.message).has_value()) << entry.message;
    }

    for (const char* text : {"", "[", "  [ERROR]", "  [ERROR] (id=", "  [ERROR] (id=x) text", "[File.cpp:12] ", "[File.cpp:12]"}) {
        EXPECT_FALSE(ParseValidationMessage(text).has_value()) << text;
    }
}

} // namespace fbzz::tests
