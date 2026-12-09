/// @file    FbxImportPresetOptions.hpp
/// @brief   FBX 取り込みプリセット (.import_presets/*.toml) の [options] を FbxImportOptions へ読む。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#pragma once
#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <string>

namespace fbzz::editor {

/// @brief プリセット TOML の本文から [options] を読み、存在するキーだけ options を上書きする。
/// @param[in] tomlText プリセットファイルの本文。
/// @param[in,out] options 読み込み先。TOML に無いキーの値は変えない。
/// @return TOML として解釈できたら true。
bool ParseFbxImportPresetOptions(const std::string& tomlText, FbxImportOptions& options);

} // namespace fbzz::editor
