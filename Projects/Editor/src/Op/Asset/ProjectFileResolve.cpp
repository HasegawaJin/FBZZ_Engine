/// @file    ProjectFileResolve.cpp
/// @brief   projectRoot 配下のファイルへパスを解決する Op 層の補助の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include "ProjectFileResolve.hpp"

#include <Editor/EditorContext.hpp>
#include <Core/Logger/Logger.hpp>

#include <system_error>

namespace fbzz::editor {

bool ResolveProjectAssetFile(const EditorContext& ctx, const std::string& requested,
                             std::filesystem::path& outPath, std::string& outRelative)
{
    namespace fs = std::filesystem;
    if (ctx.projectRoot.empty() || requested.empty()) {
        return false;
    }
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    if (ec || root.empty()) {
        FBZZ_LOG_WARN("Project path resolution failed: root=%s error=%s", ctx.projectRoot.c_str(), ec.message().c_str());
        return false;
    }
    const fs::path candidate = fs::weakly_canonical(root / fs::path(requested), ec);
    if (ec || candidate.empty()) {
        FBZZ_LOG_WARN("Project path resolution failed: requested=%s error=%s", requested.c_str(), ec.message().c_str());
        return false;
    }
    // 既存リンクは解決済み。未作成の出力先を再び filesystem へ問い合わせない。
    const fs::path relative = candidate.lexically_relative(root);
    if (relative.empty() || relative.is_absolute() || relative.begin()->generic_string() == "..") {
        FBZZ_LOG_WARN("Project path is outside root: root=%s candidate=%s relative=%s", root.generic_string().c_str(), candidate.generic_string().c_str(), relative.generic_string().c_str());
        return false;
    }
    outPath = candidate;
    outRelative = relative.generic_string();
    return true;
}

} // namespace fbzz::editor
