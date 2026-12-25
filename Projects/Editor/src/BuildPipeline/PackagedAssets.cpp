/// @file    PackagedAssets.cpp
/// @brief   置き場・名前・拡張子から、配布物に入れないファイルを見分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "PackagedAssets.hpp"
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <array>
#include <string>

namespace fbzz::editor {
namespace {

std::string LowerPathText(const std::filesystem::path& path)
{
    return util::StringUtils::ToLower(util::path_util::ToUtf8(path));
}

} // namespace

bool IsEditorOnlyAsset(const std::filesystem::path& relative)
{
    if (relative.begin() != relative.end()) {
        const std::string topDir = LowerPathText(*relative.begin());
        // EditorConfig (レイアウト/個人設定/Play退避)・Scripts (原本、ランタイムは
        // コンパイル済みのみ読む)・Docs (孤児 meta を防ぐ) は拡張子でなく置き場ごと
        // 落とす。.playmode_snapshot.scene のように拡張子だけでは配布可否を区別できない。
        if (topDir == "editorconfig" || topDir == "scripts" || topDir == "docs") {
            return true;
        }
    }

    // "_" で始まるフォルダ/ファイルは作業用の置き場として配布から外す。DCC の原本と
    // 退避コピーが Assets に同居し (GreenWare の Assets/_src だけで 4.5GB = 97%)、
    // 拡張子だけでは規則が増えるたび漏れるため、置き場の名前を正の規約にする。
    for (const std::filesystem::path& component : relative) {
        const std::string name = LowerPathText(component);
        if (!name.empty() && name.front() == '_') {
            return true;
        }
    }

    const std::string ext = LowerPathText(relative.extension());
    static constexpr std::array kSourceExts = std::to_array<const char*>({
        ".hpp", ".h", ".cpp", ".c", ".inl", ".md", ".pdb", ".ilk", ".tlog",
        ".bat", ".cmd", ".ps1", ".py", ".sh", ".sln", ".vcxproj", ".filters", ".user",
        // DCC の原本と作業ファイル。ランタイムが読む形式ではない。
        ".blend", ".blend1", ".blend2", ".psd", ".xcf", ".npz",
    });
    if (std::find(kSourceExts.begin(), kSourceExts.end(), ext) != kSourceExts.end()) {
        return true;
    }

    // 編集ツールが原本の隣へ残す退避コピー (Boss.fbx.bak / Stage_02.scene.bak 等)。
    static constexpr std::array kBackupExts = std::to_array<const char*>({
        ".bak", ".tmp", ".orig", ".rej",
    });
    if (std::find(kBackupExts.begin(), kBackupExts.end(), ext) != kBackupExts.end()) {
        return true;
    }

    const std::string name = LowerPathText(relative.filename());
    if (name == "thumbs.db" || name == ".ds_store") {
        return true;
    }
    // シェーダーコンパイルのログ (compile_log.txt / compile_ui_log.txt)
    return ext == ".txt" && name.rfind("compile_", 0) == 0;
}

} // namespace fbzz::editor
