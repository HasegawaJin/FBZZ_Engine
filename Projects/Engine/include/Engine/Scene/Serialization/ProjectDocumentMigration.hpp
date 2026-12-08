/// @file    ProjectDocumentMigration.hpp
/// @brief   プロジェクトの Assets 配下の旧形式の文書 (.scene / .prefab / .vfx / .terrain / .mat / .meta / .animctrl) を現行形式へ一括で書き換える。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Api.hpp>

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace fbzz::scene {

/// @brief 移行が必要だった (または失敗した) 文書 1 件の結果。
struct DocumentMigrationEntry {
    std::string path;       ///< プロジェクトルートからの相対パス ("/" 区切り)。
    bool rewritten = false; ///< 現行形式で書き直したら true。dry-run では常に false。
    std::string error;      ///< 失敗の理由。空なら成功。
};

/// @brief 一括移行の結果。
struct ProjectMigrationReport {
    std::size_t scanned = 0;   ///< 調べた文書の数。
    std::size_t needed = 0;    ///< 旧形式だった文書の数。
    std::size_t rewritten = 0; ///< 書き直した文書の数。
    std::size_t failed = 0;    ///< 読めない・書けない・移行後も旧形式のままだった文書の数。
    std::vector<DocumentMigrationEntry> entries; ///< 旧形式だった文書と失敗した文書だけ。
};

/// @brief プロジェクトの Assets 配下を走査し、旧形式の文書を現行形式で書き直す。
/// @param[in] projectRoot プロジェクトルート。Assets はこの直下。
/// @param[in] apply false なら書き換えず、移行が要る文書を数えて返すだけ (dry-run)。
/// @note 対象と、中身の移行を持つ関数:
/// @note - .scene / .prefab / .vfx: MigrateSceneDocument (Scene / Prefab / Fragment)。
/// @note - .terrain (TOML): MigrateTerrainDocument。
/// @note - .terrain (バイナリ FZTN): 先頭 4 バイトで TOML と見分け、v1 を MigrateFzTerrain で現行版へ書き直す。
/// @note - .mat: MigrateMaterialDocument (旧キー grassShading を planarShading へ)。
/// @note - .meta: MigrateAssetMeta (FBX の旧 import 記録 [cache] を取り除く)。
/// @note - .animctrl: 中身は .animcontroller と同じ。.meta (GUID) ごと .animcontroller へ改名する。
/// @note 書き直した文書の TOML コメントは失われる。移行が要る文書だけを書き直し、現行形式の文書には触れない。
/// @note 書く前に結果を読み直し、移行後も旧形式のままなら書かない (壊したまま保存しない)。
/// @note 設定ファイル (ProjectSettings.toml / editor_settings.toml) の旧キーは別の移行 (Projects/DevTools/SettingsMigrate) が持つ。
FBZZ_ENGINE_API ProjectMigrationReport MigrateProjectDocuments(const std::filesystem::path& projectRoot,
                                                              bool apply);

} // namespace fbzz::scene
