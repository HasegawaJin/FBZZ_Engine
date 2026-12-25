/// @file    OperatorFeedbackTests.cpp
/// @brief   操作の失敗が画面に出ることと、理由の文の選び方を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/Toast.hpp>

namespace fbzz::tests {

/// @brief 決まった結果を返す操作を 1 つだけ持つ登録簿を用意する。
class OperatorFeedbackTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        m_language = editor::loc::GetLanguage();
        editor::loc::SetLanguage(editor::loc::Language::Japanese);
        Context().operators = &m_registry;
        Context().undoStack = &m_undo;
        m_problems = editor::Toast::ProblemCount();
    }

    void TearDown() override
    {
        editor::loc::SetLanguage(m_language);
        EditorFixture::TearDown();
    }

    void RegisterOperation(editor::OpExec exec)
    {
        editor::EditorOperator op;
        op.id = "test.operation";
        op.label = "Test operation";
        op.kind = editor::OpKind::Query;
        op.exec = std::move(exec);
        m_registry.Register(std::move(op));
    }

    int NewProblems() const { return editor::Toast::ProblemCount() - m_problems; }

    editor::OperatorRegistry m_registry; ///< 検証する操作だけを持つ登録簿。
    editor::UndoStack m_undo; ///< 操作の実行に要る取り消し履歴。
    editor::loc::Language m_language = editor::loc::Language::Japanese; ///< 試験前の表示言語。
    int m_problems = 0; ///< 試験前に出ていた警告とエラーの数。
};

/// @brief A failed operation is announced once, and a successful one stays quiet.
TEST_F(OperatorFeedbackTest, AnnouncesOnlyFailedOperations)
{
    RegisterOperation([](editor::OpContext&, const editor::OpArgs&) { return editor::OpResult::Ok(); });
    EXPECT_TRUE(editor::RunOperator(Context(), "test.operation").ok);
    EXPECT_EQ(NewProblems(), 0);

    RegisterOperation([](editor::OpContext&, const editor::OpArgs&) { return editor::OpResult::Err("SAVE_FAILED", "disk.bin"); });
    EXPECT_FALSE(editor::RunOperator(Context(), "test.operation").ok);
    EXPECT_EQ(NewProblems(), 1);
}

/// @brief An operation that already told the user why it failed is not announced twice.
TEST_F(OperatorFeedbackTest, DoesNotRepeatAFailureTheOperationAnnouncedItself)
{
    RegisterOperation([](editor::OpContext&, const editor::OpArgs&) {
        editor::Toast::Error("The operation explains itself");
        return editor::OpResult::Err("SAVE_FAILED", "disk.bin");
    });

    (void)editor::RunOperator(Context(), "test.operation");

    EXPECT_EQ(NewProblems(), 1);
}

/// @brief A reason in the dictionary is shown as its translation.
TEST_F(OperatorFeedbackTest, ShowsTheTranslationOfAFixedReason)
{
    const auto result = editor::OpResult::Err("NOT_AVAILABLE", "This operator cannot run now.");

    EXPECT_EQ(editor::OperatorFailureReason(result), "今は実行できません。");
}

/// @brief A reason with a file name keeps the name and says in Japanese what kind of failure it is.
TEST_F(OperatorFeedbackTest, ExplainsTheKindOfFailureWhenTheReasonHasNoTranslation)
{
    const auto result = editor::OpResult::Err("SAVE_FAILED", "Cannot write C:/x.scene");
    EXPECT_EQ(editor::OperatorFailureReason(result), "ファイルを保存できませんでした。\nCannot write C:/x.scene");
    EXPECT_TRUE(editor::loc::MissingKeys().empty());

    editor::loc::SetLanguage(editor::loc::Language::English);
    EXPECT_EQ(editor::OperatorFailureReason(result), "Cannot write C:/x.scene");
}

} // namespace fbzz::tests
