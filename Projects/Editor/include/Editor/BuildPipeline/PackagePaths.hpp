/// @file    PackagePaths.hpp
/// @brief   ビルド中と公開後の配置を同じ規則で求める。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#pragma once

#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Editor/BuildPipeline/BuildSettings.hpp>

namespace fbzz::editor {

/// @brief 一時出力と最終出力の間で、ルート以外の構造を変えない。
struct PackagePaths {
    std::filesystem::path entry;    ///< 利用者が起動する実行ファイル。
    std::filesystem::path runtime;  ///< DLL と同じ階層に置くゲーム本体。
    std::filesystem::path content;  ///< .fbzz_proj と Assets の起点。
    std::filesystem::path manifest; ///< 配布マニフェストとレポートの格納先。
    std::filesystem::path licenses; ///< 同梱ライセンスの格納先。

    /// @brief 開始時の設定から各ファイルの出力先を固定する。
    [[nodiscard]] static PackagePaths For(const std::filesystem::path& root, const BuildSettings& settings)
    {
        const auto entry = root / util::path_util::FromUtf8(settings.productName + ".exe");
        if (settings.packageLayout == "structured") {
            return { entry, util::package_layout::Binary(root) / L"GameRuntime.exe",
                     util::package_layout::Content(root), util::package_layout::Manifest(root),
                     util::package_layout::Licenses(root) };
        }
        return { entry, entry, root, root, root / L"EngineLicenses" };
    }

    /// @brief Editor に同梱したランチャーを使う。作業フォルダーの同名ファイルは参照しない。
    [[nodiscard]] static std::filesystem::path LauncherTemplate()
    {
        return util::dir_util::GetExecutableDirectory() / L"FBZZPackageLauncher.exe";
    }
};

} // namespace fbzz::editor
