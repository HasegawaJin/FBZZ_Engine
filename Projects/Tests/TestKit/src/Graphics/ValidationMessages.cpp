/// @file    ValidationMessages.cpp
/// @brief   検証メッセージの書式の読み取り。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/Graphics/ValidationMessages.hpp>

#include <charconv>
#include <string>
#include <system_error>

namespace fbzz::testkit {
namespace {

/// @brief gpuvalidation::LogMessage が本文の先頭に書く文字列と、重大さの対応。
struct SeverityTag {
    std::string_view tag; ///< 番号の直前までの文字列。
    ValidationSeverity severity; ///< 対応する重大さ。
};

constexpr SeverityTag SEVERITY_TAGS[]{
    {"  [WARNING] (id=", ValidationSeverity::WARNING},
    {"  [ERROR] (id=", ValidationSeverity::INVALID_CALL},
    {"  [CORRUPTION] (id=", ValidationSeverity::CORRUPTION},
};

/// @brief Logger が本文の前に付ける `[ファイル名:行番号] ` を除く。付いていなければ、そのまま返す。
std::string_view WithoutSourceLocation(std::string_view logText)
{
    constexpr std::string_view LOCATION_END = "] ";
    if (!logText.starts_with('[')) {
        return logText;
    }
    const size_t end = logText.find(LOCATION_END);
    return end == std::string_view::npos ? logText : logText.substr(end + LOCATION_END.size());
}

} // namespace

bool ValidationMessage::IsClearColorMismatch() const
{
    constexpr int CLEAR_VALUE_MISMATCH = 820; // D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE
    return severity == ValidationSeverity::WARNING && id == CLEAR_VALUE_MISMATCH
        && text.find("do not match those passed to resource creation") != std::string_view::npos;
}

bool ValidationMessage::IsUnboundOutput(uint32_t outputSlot) const
{
    constexpr int RENDER_TARGET_NOT_SET = 679; // D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET
    return severity == ValidationSeverity::WARNING && id == RENDER_TARGET_NOT_SET
        && text.find("bound to slot " + std::to_string(outputSlot) + ",") != std::string_view::npos;
}

std::optional<ValidationMessage> ParseValidationMessage(std::string_view logText)
{
    constexpr std::string_view ID_END = ") ";
    std::string_view rest = WithoutSourceLocation(logText);
    for (const SeverityTag& candidate : SEVERITY_TAGS) {
        if (!rest.starts_with(candidate.tag)) {
            continue;
        }
        rest.remove_prefix(candidate.tag.size());
        ValidationMessage message;
        message.severity = candidate.severity;
        const auto [idEnd, error] = std::from_chars(rest.data(), rest.data() + rest.size(), message.id);
        rest.remove_prefix(static_cast<size_t>(idEnd - rest.data()));
        if (error != std::errc{} || !rest.starts_with(ID_END)) {
            return std::nullopt;
        }
        message.text = rest.substr(ID_END.size());
        return message;
    }
    return std::nullopt;
}

} // namespace fbzz::testkit
