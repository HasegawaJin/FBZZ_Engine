/// @file    OperatorFeedback.cpp
/// @brief   操作が失敗した理由の文と、通知・ログへの出力。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <iterator>

namespace fbzz::editor {

namespace {

constexpr float NOTICE_SECONDS = 6.0f; ///< 通知を出しておく時間 [秒]。理由と直し方を読み終えられる長さ。
constexpr std::string_view NOT_AVAILABLE = "NOT_AVAILABLE"; ///< 今は実行できない、という失敗。壊れたのではないので警告に留める。

/// 理由の種類と、その説明。
struct FailureKind {
    std::array<std::string_view, 5> parts; ///< エラーの名前に含まれる語。どれか 1 つでも含めば当てはまる。
    const char* text; ///< 何が起きたか。
};

/// @note ファイル名などを差し込んだ理由は訳せない。その代わりに、何が起きたかだけを日本語で伝える。
/// @note 上から順に調べる。SAVE_FAILED のように複数の語を含む名前は、先に書いた «何の失敗か» を採る。
constexpr FailureKind FAILURE_KINDS[] = {
    {{"NOT_AVAILABLE"}, "This operator cannot run now."},
    {{"BUSY", "RUNNING", "ACTIVE"}, "Another job is still running. Try again after it finishes."},
    {{"STALE", "CONFLICT", "CHANGED", "EXPIRED"}, "The target changed in the meantime. Try again."},
    {{"NOT_FOUND", "NOT_PRESENT", "MISSING", "NO_"}, "What this needs was not found."},
    {{"LIMIT", "BUDGET", "FULL", "CAPACITY"}, "It exceeds the limit."},
    {{"DUPLICATE", "EXISTS", "ALREADY", "OCCUPIED"}, "The same one already exists."},
    {{"UNSUPPORTED", "NOT_"}, "This is not supported here."},
    {{"WRITE", "SAVE"}, "Could not save the file."},
    {{"READ", "LOAD", "OPEN", "DECODE", "PARSE"}, "Could not read the file."},
    {{"BAD_", "INVALID", "UNKNOWN"}, "The input is not valid."},
    {{"FAILED"}, "The process failed."},
};

/// @brief エラーの名前から、何が起きたかの説明を選ぶ。当てはまるものが無ければ nullptr。
const char* DescribeFailureKind(std::string_view errorCode)
{
    const auto matches = [errorCode](const FailureKind& kind) {
        return std::any_of(kind.parts.begin(), kind.parts.end(), [errorCode](std::string_view part) {
            return !part.empty() && errorCode.find(part) != std::string_view::npos;
        });
    };
    const auto found = std::find_if(std::begin(FAILURE_KINDS), std::end(FAILURE_KINDS), matches);
    return found != std::end(FAILURE_KINDS) ? found->text : nullptr;
}

/// @brief 通知に出す名前。登録簿に無い操作は ID をそのまま出す。
std::string OperatorTitle(const EditorContext& ctx, std::string_view id)
{
    const EditorOperator* op = ctx.operators ? ctx.operators->Find(id) : nullptr;
    return op ? loc::RuntimeText(op->label.c_str()) : std::string(id);
}

} // namespace

std::string OperatorFailureReason(const OpResult& result)
{
    if (loc::GetLanguage() == loc::Language::English) {
        return result.message.empty() ? result.errorCode : result.message;
    }
    if (const char* translated = loc::Find(result.message.c_str())) {
        return translated;
    }
    const char* kind = DescribeFailureKind(result.errorCode);
    if (!kind) {
        return result.message.empty() ? result.errorCode : result.message;
    }
    const std::string summary = LOCT(kind);
    return result.message.empty() ? summary : summary + "\n" + result.message;
}

std::string OperatorStatusText(const OpResult& result)
{
    return result.ok ? std::string(loc::RuntimeText(result.message.c_str())) : OperatorFailureReason(result);
}

namespace {

/// @brief 失敗した操作の名前と理由を、通知とログに出す。
void NotifyFailure(const EditorContext& ctx, std::string_view id, const OpResult& result)
{
    const bool unavailable = result.errorCode == NOT_AVAILABLE;
    const std::string title = OperatorTitle(ctx, id);
    const std::string reason = OperatorFailureReason(result);
    char text[1024];
    std::snprintf(text, sizeof(text), unavailable ? LOCT("%s cannot be used now: %s") : LOCT("%s failed: %s"), title.c_str(), reason.c_str());
    const bool shown = Toast::Push(unavailable ? Toast::Level::Warning : Toast::Level::Error, text, NOTICE_SECONDS);
    // ドラッグ中のように毎フレーム失敗する操作で、同じ行をログへ積み続けない。
    if (shown) {
        FBZZ_LOG_WARN("Operator %s failed (%s): %s", std::string(id).c_str(), result.errorCode.c_str(), result.message.c_str());
    }
}

} // namespace

OpResult RunNotifyingFailure(const EditorContext& ctx, std::string_view id, const std::function<OpResult()>& invoke)
{
    const int problemsBefore = Toast::ProblemCount();
    OpResult result = invoke();
    const bool alreadyNotified = Toast::ProblemCount() != problemsBefore;
    if (!result.ok && !alreadyNotified) {
        NotifyFailure(ctx, id, result);
    }
    return result;
}

OpResult RunOperator(EditorContext& ctx, std::string_view id, const OpArgs& args)
{
    return RunNotifyingFailure(ctx, id, [&] { return InvokeOperator(ctx, id, args); });
}

} // namespace fbzz::editor
