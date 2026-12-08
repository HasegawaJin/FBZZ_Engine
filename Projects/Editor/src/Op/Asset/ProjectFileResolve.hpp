/// @file    ProjectFileResolve.hpp
/// @brief   projectRoot 配下のファイルへパスを解決する Op 層の補助。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <filesystem>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief projectRoot 相対のパスを、projectRoot 配下の絶対パスへ解決する。外へ出るパスは拒否する。
/// @param[in]  ctx        projectRoot を持つ文脈。
/// @param[in]  requested  projectRoot 相対のパス。
/// @param[out] outPath    解決した絶対パス。失敗時は変更しない。
/// @param[out] outRelative projectRoot からの相対パス (区切りは '/')。失敗時は変更しない。
/// @return 解決できて projectRoot 配下なら true。
/// @note 未作成の末尾と親を許可し、既存リンクの解決後に境界を検証する。
/// @note Operator は editor.op.invoke からも呼ばれるため、AI バスと同じ境界検査を Operator 側が持つ。バスもこれを使う。
/// @see https://learn.microsoft.com/en-us/cpp/standard-library/path-class?view=msvc-170#lexically_relative lexical 相対化。
[[nodiscard]] bool ResolveProjectFile(const EditorContext& ctx, const std::string& requested,
                                           std::filesystem::path& outPath, std::string& outRelative);

} // namespace fbzz::editor
