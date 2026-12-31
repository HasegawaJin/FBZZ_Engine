/// @file    SymbolArchive.hpp
/// @brief   配布した実行ファイルを後から調べられるよう、同じビルドの PDB と組で手元に残す。
/// @author  Hasegawa Jin
/// @date    2026-12-31
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace fbzz::editor {

/// @brief 残す実行ファイル 1 つと、その PDB の探し場所。
struct SymbolSource {
    std::filesystem::path image;        ///< 配布物に入った EXE または DLL。アイコンを焼いた後の実物を渡す。
    std::filesystem::path pdbDirectory; ///< 同じビルドの PDB が置かれているフォルダー。
};

/// @brief 実行ファイルと PDB を、デバッガーがそのまま読めるシンボルストアの配置で追加する。
/// @param[in] sources 対象の一覧。PDB の名前は実行ファイルに記録された名前を使う。
/// @param[in] store 保管先のルート。無ければ作る。前に残した別のビルドのファイルは消さない。
/// @param[out] reason 失敗した実行ファイルの名前と理由を格納する。成功時は変更しない。
/// @return 全件の PDB が実行ファイルと同じビルドで、保管できたら true。
/// @note 照合は保管より先に全件へ行う。1 件でも合わなければ何も書かない。
/// @see Docs/design/crash-report.md
[[nodiscard]] bool ArchivePackageSymbols(const std::vector<SymbolSource>& sources,
                                         const std::filesystem::path& store, std::string& reason);

} // namespace fbzz::editor
