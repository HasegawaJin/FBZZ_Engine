/// @file    EngineAssetPath.cpp
/// @brief   Engine アセットルートの探索と相対パス解決の実装。
/// @author  Hasegawa Jin
/// @date    2026-09-02
#include <Engine/Util/Files/EngineAssetPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace fbzz::util {

namespace {

bool IsRegularFile(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

bool IsDirectory(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::is_directory(path, error);
}

/// @note EngineAssetRoot は Assets 自体を指すため、先頭の Assets を取り除く。
std::filesystem::path StripAssetsPrefix(const std::filesystem::path& path)
{
    auto it = path.begin();
    if (it == path.end()) {
        return {};
    }

    std::string head = it->string();
    std::transform(head.begin(), head.end(), head.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (head != "assets") {
        return {};
    }

    std::filesystem::path rest;
    for (++it; it != path.end(); ++it) {
        rest /= *it;
    }
    return rest;
}

/// @brief 実行中は配布物の場所が変わらないため、シェーダーごとに定義ファイルを探索しない。
const std::filesystem::path& StructuredPackageRoot()
{
    static const auto root = package_layout::StructuredRootFromBinary(dir_util::GetExecutableDirectory());
    return root;
}

std::filesystem::path Discover()
{
    // 開発 PC の共有 SDK を参照すると同梱漏れを見落とす。Structured では同梱版だけを使用する。
    const auto& package = StructuredPackageRoot();
    if (!package.empty()) {
        const auto staged = package_layout::Content(package) / L"EngineAssets";
        return IsDirectory(staged) ? staged : std::filesystem::path{};
    }

    const DWORD required = GetEnvironmentVariableW(L"FBZZ_ENGINE_ASSET_ROOT", nullptr, 0);
    if (required > 1) {
        std::wstring value(required, L'\0');
        const DWORD written =
            GetEnvironmentVariableW(L"FBZZ_ENGINE_ASSET_ROOT", value.data(), required);
        if (written > 0 && written < required) {
            value.resize(written);
            return std::filesystem::path(value);
        }
    }

    const std::filesystem::path executableDirectory = dir_util::GetExecutableDirectory();
    if (executableDirectory.empty()) {
        return {};
    }

    const std::filesystem::path staged = executableDirectory / L"EngineAssets";
    if (IsDirectory(staged)) {
        return staged;
    }

    // SDK Editor は `tools/<Config>/Editor` にあり、共有 asset は SDK root/share 配下にある。
    const std::filesystem::path sdk =
        executableDirectory.parent_path().parent_path().parent_path()
        / L"share" / L"fbzz" / L"Assets";
    if (IsDirectory(sdk)) {
        return sdk;
    }

    // ソースビルドの Launcher は標準シェーダーを exe 隣の assets に配置する。
    const std::filesystem::path launcherAssets = executableDirectory / L"assets";
    return IsDirectory(launcherAssets / L"Shaders") ? launcherAssets : std::filesystem::path{};
}

} // namespace

const std::filesystem::path& EngineAssetRoot()
{
    static const std::filesystem::path root = Discover();
    return root;
}

std::filesystem::path ResolveEngineAssetPath(const std::filesystem::path& requested)
{
    if (IsRegularFile(requested)) {
        return requested;
    }
    if (requested.is_absolute()) {
        return requested;
    }

    // Structured は Content が作業ディレクトリなので、配布先より上の開発プロジェクトを探さない。
    if (StructuredPackageRoot().empty()) {
        std::error_code error;
        std::filesystem::path current = std::filesystem::current_path(error);
        while (!error && current.has_relative_path()) {
            current = current.parent_path();
            const std::filesystem::path candidate = current / requested;
            if (IsRegularFile(candidate)) {
                return candidate;
            }
        }
    }

    // GameHub から起動した Editor は GameHub の CWD を引き継ぎ、Engine シェーダーは複製せず
    //       immutable な SDK 共有 asset を使う方針のため、CWD 起点の探索が届かない構成がある。
    //       最後に SDK ルートへ問い合わせて解決する。
    const std::filesystem::path& root = EngineAssetRoot();
    if (!root.empty()) {
        if (const std::filesystem::path stripped = StripAssetsPrefix(requested); !stripped.empty()) {
            const std::filesystem::path candidate = root / stripped;
            if (IsRegularFile(candidate)) {
                return candidate;
            }
        }
        const std::filesystem::path candidate = root / requested;
        if (IsRegularFile(candidate)) {
            return candidate;
        }
    }

    return requested;
}

} // namespace fbzz::util
