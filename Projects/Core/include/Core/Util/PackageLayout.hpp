/// @file    PackageLayout.hpp
/// @brief   構造化配布で Editor と実行時が共通して参照する配置と保存 ID の契約。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace fbzz::util::package_layout {

/// @brief ゲーム本体と DLL を同じフォルダーから読み込む。
[[nodiscard]] inline std::filesystem::path Binary(const std::filesystem::path& root)
{
    return root / L"Data/Binaries/Win64";
}

/// @brief シーンに保存された Assets と Library/Baked の相対参照を解決する起点。
[[nodiscard]] inline std::filesystem::path Content(const std::filesystem::path& root)
{
    return root / L"Data/Content";
}

/// @brief 配布時に固定したゲーム設定と入力定義の格納先。
[[nodiscard]] inline std::filesystem::path Config(const std::filesystem::path& root)
{
    return root / L"Data/Config";
}

/// @brief ゲームとランタイムの配布情報およびビルドレポートの格納先。
[[nodiscard]] inline std::filesystem::path Manifest(const std::filesystem::path& root)
{
    return root / L"Data/Manifest";
}

/// @brief 同梱ライブラリのライセンスと告知文の格納先。
[[nodiscard]] inline std::filesystem::path Licenses(const std::filesystem::path& root)
{
    return root / L"Data/Licenses";
}

/// @brief 既存プロジェクトの Data ディレクトリを配布物と取り違えないよう両方の定義を調べる。
[[nodiscard]] inline bool HasMetadata(const std::filesystem::path& root)
{
    std::error_code error;
    return !root.empty()
        && std::filesystem::is_regular_file(Manifest(root) / L"game.manifest.toml", error)
        && std::filesystem::is_regular_file(Content(root) / L".fbzz_proj", error);
}

/// @brief ディレクトリ末尾の区切りを取り除く。ドライブルートは保持する。
[[nodiscard]] inline std::filesystem::path NormalizeDirectory(const std::filesystem::path& directory)
{
    auto path = directory.lexically_normal();
    if (path.has_relative_path() && path.filename().empty()) {
        path = path.parent_path();
    }
    return path;
}

/// @brief ゲーム本体の配置から配布先を逆引きする。開発版と従来配置では空パスを返す。
[[nodiscard]] inline std::filesystem::path StructuredRootFromBinary(const std::filesystem::path& binaryDir)
{
    const auto path = NormalizeDirectory(binaryDir);
    const auto root = path.parent_path().parent_path().parent_path();
    if (path == Binary(root) && HasMetadata(root)) {
        return root;
    }
    return {};
}

/// @brief プロジェクトの配置から配布先を逆引きする。開発版と従来配置では空パスを返す。
[[nodiscard]] inline std::filesystem::path StructuredRootFromContent(const std::filesystem::path& contentDir)
{
    const auto path = NormalizeDirectory(contentDir);
    const auto root = path.parent_path().parent_path();
    if (path == Content(root) && HasMetadata(root)) {
        return root;
    }
    return {};
}

namespace detail {

/// @brief 拡張子が付いた場合も含め、英大文字に統一した保存先名が Windows の予約名か判定する。
[[nodiscard]] inline bool IsReservedProjectName(std::string_view name)
{
    const auto base = name.substr(0, name.find('.'));
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") {
        return true;
    }
    return base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT"))
        && base[3] >= '1' && base[3] <= '9';
}

} // namespace detail

/// @brief プロジェクトごとの保存先を、予約名や親階層を含まない単一のディレクトリ名に制限する。
[[nodiscard]] inline bool IsSafeProjectId(std::string_view id)
{
    constexpr size_t MAX_ID_LENGTH = 96;
    if (id.empty() || id.size() > MAX_ID_LENGTH || id.front() == '.' || id.back() == '.') {
        return false;
    }
    std::string name;
    for (char character : id) {
        if (character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
        const bool alphanumeric = (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9');
        if (!alphanumeric && character != '_' && character != '-' && character != '.') {
            return false;
        }
        name.push_back(character);
    }
    return !detail::IsReservedProjectName(name);
}

} // namespace fbzz::util::package_layout
