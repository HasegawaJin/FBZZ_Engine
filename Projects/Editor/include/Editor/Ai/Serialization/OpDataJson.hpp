/// @file    OpDataJson.hpp
/// @brief   Operator の結果 (OpResult / OpData) と AI バスの wire 形式 (JsonValue) の相互変換。
/// @author  Hasegawa Jin
/// @date    2026-12-08
///
/// @note Op 層は JSON を知らない契約 (Editor/Op/OpData.hpp)。両方を知ってよい AI 層に変換を 1 組だけ置く。
/// @note 結果型は OpResult 1 つに統一した。バスのハンドラーは JsonValue で結果を組み立て、OkJson で OpResult へ包む。
#pragma once
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OpData.hpp>

namespace fbzz::editor::ai {

/// @brief OpData を JsonValue へ写す。Vec3 は引数側が受ける {x,y,z} で返す。
/// @param[in] data 写す値。
/// @return 同じ構造の JsonValue。オブジェクトのメンバー順を保つ。
[[nodiscard]] JsonValue OpDataToJson(const OpData& data);

/// @brief JsonValue を OpData へ写す。整数と小数の区別・null・メンバー順を保つ。
/// @param[in] value 写す値。非有限の数値もそのまま写す (入力検証ではなく結果の運搬なので)。
/// @return 同じ構造の OpData。
[[nodiscard]] OpData JsonToOpData(const JsonValue& value);

/// @brief JsonValue の結果を載せた成功の OpResult を作る。バスのハンドラーが結果を返すときの入口。
/// @param[in] value クライアントへ返す値。
[[nodiscard]] OpResult OkJson(const JsonValue& value);

/// @brief OpResult の data を wire 形式の JsonValue として取り出す。
/// @param[in] result 成功した結果。
[[nodiscard]] JsonValue ResultJson(const OpResult& result);

} // namespace fbzz::editor::ai
