/// @file    AssetImportOperatorsInternal.hpp
/// @brief   外部ファイルを projectRoot へ取り込む Operator の登録関数と、取り込み要求の検証。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <Editor/Op/EditorOperator.hpp>

#include <filesystem>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief asset.import を登録する。
/// @param[in,out] registry 登録先のレジストリー。
/// @note RegisterAssetFileOperators が呼ぶ。AI バスの対応表も、登録簿が結線されていない文脈で同じ関数を使う。
void RegisterAssetImportOperators(OperatorRegistry& registry);

/// @brief 検証済みの取り込み要求。
struct AssetImportPlan {
    std::filesystem::path source;      ///< 取り込み元 (任意の場所のファイル)。
    std::filesystem::path destination; ///< 取り込み先 (projectRoot 配下)。
};

/// @brief 取り込み要求を検証し、実パスへ解決する。何も書かない。
/// @param[in]  ctx  projectRoot を持つ文脈。
/// @param[in]  src  取り込み元のパス。
/// @param[in]  dst  取り込み先。projectRoot 相対。
/// @param[out] plan 解決した実パス。失敗時は変更しない。
/// @return 成功なら ok の結果。失敗は NO_PROJECT / BAD_ARG / BAD_PATH / SRC_NOT_FOUND。
/// @note 取り込み先は projectRoot 配下限定 (取り込み元は任意許可)。AI バスは dryRun でも同じ検証の失敗を返すため、実行前の引数読みでもこれを呼ぶ。
[[nodiscard]] OpResult PlanAssetImport(const EditorContext& ctx, const std::string& src, const std::string& dst,
                                       AssetImportPlan& plan);

} // namespace fbzz::editor
