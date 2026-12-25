/// @file    OperatorFeedback.hpp
/// @brief   画面の操作から Operator を実行し、失敗したら理由を画面に出す。
/// @author  Hasegawa Jin
/// @date    2026-12-23
/// @see Docs/design/editor-ui-text.md
#pragma once
#include <Editor/Op/EditorOperator.hpp>
#include <functional>
#include <string>
#include <string_view>

namespace fbzz::editor {

/// @brief 操作が失敗した理由を、画面に出す言葉で返す。
/// @param[in] result 失敗した結果。
/// @return 訳した理由。訳の無い理由は、何が起きたかの短い説明に原文を添える。英語で表示しているときは原文。
/// @note AI へ返す理由は英語のまま変えない。画面へ出す所だけがこれを通す。
[[nodiscard]] std::string OperatorFailureReason(const OpResult& result);

/// @brief 操作の結果を、パネルの欄に出す 1 文にする。
/// @param[in] result 実行した結果。
/// @return 成功なら操作が返した文の訳、失敗なら理由。
[[nodiscard]] std::string OperatorStatusText(const OpResult& result);

/// @brief ボタンやメニューから操作を実行する。失敗したら、操作の名前と理由を通知とログに出す。
/// @param[in,out] ctx 登録簿と取り消し履歴の持ち主。
/// @param[in] id 操作の ID。
/// @param[in] args 操作の引数。
/// @return 操作の結果。失敗は知らせ終えているので、データが要らなければ捨ててよい。
/// @note 操作が自分で警告やエラーを通知したときは、重ねて出さない。
/// @note 失敗の理由を自分の欄に出すときは、InvokeOperator と OperatorFailureReason を使う。
OpResult RunOperator(EditorContext& ctx, std::string_view id, const OpArgs& args = {});

/// @brief 呼び出し方を渡して、RunOperator と同じ失敗の知らせ方をする。
/// @param[in] ctx 操作の名前を引く登録簿の持ち主。
/// @param[in] id 操作の ID。通知に出す名前を引く。
/// @param[in] invoke 操作を実行して結果を返す処理。
/// @return invoke の結果。
/// @note EditorApp のように、取り消し履歴を EditorContext と別に選ぶ呼び出し元のためにある。
OpResult RunNotifyingFailure(const EditorContext& ctx, std::string_view id, const std::function<OpResult()>& invoke);

} // namespace fbzz::editor
