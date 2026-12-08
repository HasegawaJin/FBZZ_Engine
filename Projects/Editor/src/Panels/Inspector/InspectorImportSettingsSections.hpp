/// @file    InspectorImportSettingsSections.hpp
/// @brief   .meta サイドカー用 Inspector の、モデル / テクスチャごとの描画関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;

namespace inspector_import {

/// @brief モデル (.fbx.meta) の Import Settings 一式 (設定項目・クリップ表・サブアセット選択・Apply 帯) を描く。
/// @param[in,out] ctx        編集要求の送り先を持つエディター文脈。
/// @param[in]     absPath    .meta の絶対パス。ImGui ID と Dirty 登録のキーになる。
/// @param[in]     sourcePath .meta の元になった原本 (.fbx) のパス。
/// @param[in,out] state      draft とスキャン結果のキャッシュ。
void DrawModelImportSettings(EditorContext& ctx, const std::string& absPath, const std::string& sourcePath,
                             ModelImportInspectorState& state);

/// @brief テクスチャ (.tex) の Import Settings 一式 (種別・Sprite・圧縮・ミップ・サンプラー・Apply 帯) を描く。
/// @param[in,out] ctx        編集要求と GPU リソースを持つエディター文脈。
/// @param[in]     absPath    .tex の絶対パス。
/// @param[in]     sourcePath .tex の元画像のパス。
/// @param[in,out] state      draft と Slice 入力値のキャッシュ。
void DrawTextureImportSettings(EditorContext& ctx, const std::string& absPath, const std::string& sourcePath,
                               TextureImportInspectorState& state);

} // namespace inspector_import
} // namespace fbzz::editor
