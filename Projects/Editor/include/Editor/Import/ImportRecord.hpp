/// @file    ImportRecord.hpp
/// @brief   原本のインポート済み判定と、インポート記録 (.meta の [cache]) の鮮度判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <string>

namespace fbzz::editor::importrecord {

/// @brief 判定の副産物として、import 記録へ書き足す必要がある更新の種類。
enum class ImportRecordUpdate {
    None,         ///< 記録は触らない。
    WriteRecord,  ///< 記録が無い、または旧形式。今の原本の中身ハッシュと設定ハッシュで書き直す。
    RefreshStamp, ///< 触られただけで中身は同じ。次回から読まずに済むよう、サイズと更新時刻だけ今の値にする。
};

/// @brief 原本に対応する生成物が既にあるか。
/// @param[in] absPath 原本の絶対パス。画像は .meta サイドカー、モデルは Library/Baked の .fzasset の有無を見る。
/// @return 生成物があれば true。
[[nodiscard]] bool IsAlreadyImported(const std::string& absPath);

/// @brief 生成物はあるが、原本・import 設定・インポータ版のどれかが焼いた時と違う場合 true。
/// @note 比較は .meta の [cache] に記録した fingerprint で行う (mtime 比較ではない)。
/// @note 判定だけを行い、記録は書き換えない。書き足すべき更新は recordUpdate に返すので、呼び出し側が ApplyImportRecordUpdate で反映する。
/// @param[in]  absPath      原本の絶対パス。
/// @param[out] recordUpdate 判定の結果として必要になった import 記録の更新。
[[nodiscard]] bool IsOutdated(const std::string& absPath, ImportRecordUpdate& recordUpdate);

/// @brief IsOutdated が返した import 記録の更新を反映する。
/// @param[in] absPath 原本の絶対パス。
/// @param[in] update  IsOutdated が返した更新の種類。
void ApplyImportRecordUpdate(const std::string& absPath, ImportRecordUpdate update);

} // namespace fbzz::editor::importrecord
