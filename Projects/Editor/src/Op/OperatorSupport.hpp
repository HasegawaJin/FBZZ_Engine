/// @file    OperatorSupport.hpp
/// @brief   Operator の宣言と戻り値を組み立てる、Op 層の全領域で共有する小さな補助。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 領域ごとに同じ関数を写して持たないよう、ここに 1 つだけ置く。Op 層の内部ヘッダー (AI バスの内部は include しない)。
#pragma once

#include <Editor/Op/EditorOperator.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace fbzz::editor {

/// @brief 省略可 (required = false) の引数 1 つを宣言する。
/// @param[in] name 引数名。
/// @param[in] type 引数の型。
/// @param[in] desc 引数の説明。
/// @return required が false の引数の宣言。
/// @note 欠落と型違いの検証は exec が固定のエラー符号と文言で行うため、宣言側では必須にしない。
[[nodiscard]] inline OpParam MakeParam(const char* name, OpParamType type, const char* desc)
{
    OpParam param;
    param.name     = name;
    param.type     = type;
    param.desc     = desc;
    param.required = false;
    return param;
}

/// @brief 適用前の command だけを返す結果。適用は呼び出し側 (UndoStack::Execute) が行う。
/// @param[in] command 適用前のコマンド。
/// @return コマンドを持ち、適用済みでない結果。
[[nodiscard]] inline OpResult DeferredResult(std::unique_ptr<ICommand> command)
{
    OpResult result;
    result.command        = std::move(command);
    result.commandApplied = false;
    return result;
}

/// @brief 適用前の command と、適用前に分かる副作用の説明 (応答の detail) を返す結果。
/// @param[in] command 適用前のコマンド。
/// @param[in] detail 適用前に分かる副作用の説明。応答の detail に入る。
/// @return コマンドと detail を持ち、適用済みでない結果。
[[nodiscard]] inline OpResult DeferredResult(std::unique_ptr<ICommand> command, OpData detail)
{
    OpResult result = DeferredResult(std::move(command));
    OpData data = OpData::MakeObject();
    data.Set("detail", std::move(detail));
    result.data = std::move(data);
    return result;
}

/// @brief dryRun の応答 {"dryRun":true,"would":would}。
/// @param[in] would 実行したら何をするかの記述。AI バスの契約 (DryRunPreview) と同じ文字列を渡す。
[[nodiscard]] inline OpResult DryRunResult(std::string_view would)
{
    OpData data = OpData::MakeObject();
    data.Set("dryRun", OpData(true));
    data.Set("would", OpData(std::string(would)));
    return OpResult::Data(std::move(data));
}

} // namespace fbzz::editor
