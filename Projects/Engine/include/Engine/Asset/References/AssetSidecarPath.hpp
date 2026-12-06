/// @file    AssetSidecarPath.hpp
/// @brief   アセットのサイドカー (.meta)・Assets ディレクトリ・.fzasset のパス規約を 1 か所に集めた関数と定数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace fbzz::asset {

/// @brief インポート設定・GUID を持つサイドカーファイルの拡張子 (ドット付き)。
/// @note const std::string& を受ける API (EndsWith など) にも渡せるよう、string_view ではなく文字配列にしている。
inline constexpr char META_EXTENSION[] = ".meta";

/// @brief FBX などから焼いた統合モデルバイナリ (FZMD) の拡張子 (ドット付き)。
inline constexpr char FZASSET_EXTENSION[] = ".fzasset";

/// @brief プロジェクトルート直下のアセットディレクトリ名。
inline constexpr char ASSETS_DIRECTORY_NAME[] = "Assets";

/// @brief アセットのサイドカー (.meta) のパスを返す。
/// @param[in] assetPath アセット本体のパス。区切り文字・相対/絶対はそのまま保たれる。
/// @return assetPath の末尾に ".meta" を付けた文字列。空の入力でも ".meta" になる。
/// @note 渡されたパスが既に ".meta" で終わっていても検査せず、さらに付ける (旧来の連結と同じ)。
[[nodiscard]] inline std::string MetaSidecarPath(std::string_view assetPath)
{
    std::string result(assetPath);
    result += META_EXTENSION;
    return result;
}

/// @brief アセットのサイドカー (.meta) のパスを std::filesystem::path で返す。
/// @param[in] assetPath アセット本体のパス。
/// @return assetPath の末尾に ".meta" を付けた path。区切り文字は変換しない。
/// @note path::string() を経由しないため、非 ASCII の Windows パスでも文字化けしない。
[[nodiscard]] inline std::filesystem::path MetaSidecarFsPath(const std::filesystem::path& assetPath)
{
    std::filesystem::path result = assetPath;
    result += META_EXTENSION;
    return result;
}

/// @brief パスが ".meta" サイドカーを指すか (末尾が ".meta" か) を返す。
/// @param[in] path 判定するパス。区切り文字は問わない。ファイル名だけでもよい。
/// @return 末尾が ".meta" (ASCII の大小文字は区別しない) なら true。MetaSidecarPath の逆の判定。
/// @note ファイルの実在は調べない。"Foo.png.meta" のような二重拡張子も true になる。
/// @note パス全体が ".meta" だけの場合も true (旧来の拡張子比較と同じ)。ステム非空が要る呼び出しは側で長さを見る。
[[nodiscard]] inline bool IsMetaSidecarPath(std::string_view path)
{
    constexpr std::string_view extension = META_EXTENSION;
    if (path.size() < extension.size()) {
        return false;
    }
    const std::string_view tail = path.substr(path.size() - extension.size());
    for (std::size_t i = 0; i < extension.size(); ++i) {
        char c = tail[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != extension[i]) {
            return false;
        }
    }
    return true;
}

/// @brief プロジェクトルートの Assets ディレクトリを path で返す。
/// @param[in] projectRoot プロジェクトルート。空なら相対の "Assets" になる。
[[nodiscard]] inline std::filesystem::path ProjectAssetsDirPath(const std::filesystem::path& projectRoot)
{
    return projectRoot / ASSETS_DIRECTORY_NAME;
}

/// @brief プロジェクトルートの Assets ディレクトリを "/" 区切りの文字列で返す。
/// @param[in] projectRoot プロジェクトルート (UTF-8)。空でも "/Assets" になる。
/// @note 空のルートを相対 "Assets" として扱いたい呼び出しは ProjectAssetsDirTextOrRelative を使う。
[[nodiscard]] inline std::string ProjectAssetsDirText(std::string_view projectRoot)
{
    std::string result(projectRoot);
    result += '/';
    result += ASSETS_DIRECTORY_NAME;
    return result;
}

/// @brief プロジェクトルートの Assets ディレクトリを文字列で返す。ルートが空なら相対の "Assets"。
/// @param[in] projectRoot プロジェクトルート (UTF-8)。未設定なら空。
[[nodiscard]] inline std::string ProjectAssetsDirTextOrRelative(std::string_view projectRoot)
{
    if (projectRoot.empty()) {
        return std::string(ASSETS_DIRECTORY_NAME);
    }
    return ProjectAssetsDirText(projectRoot);
}

} // namespace fbzz::asset
