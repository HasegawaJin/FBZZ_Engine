/// @file    ProjectResolver.hpp
/// @brief   .fbzz_proj と ProjectSettings から起動対象を解決するユーティリティ。
/// @author  Hasegawa Jin
/// @date    2026-06-03

/// @note Sandbox と EditorLauncher の両方が同じ「プロジェクトパス → 設定ファイル → 開始シーン」解決を必要とするため、
/// @note 重複を避けて Engine に集約し、どちらの起動バイナリからも参照できるようにする。
#pragma once
#include <Engine/Api.hpp>

#include <filesystem>
#include <string>

namespace fbzz {

/// @note 起動時に解決済みのプロジェクトパスを保持する値型。
struct LaunchProject {
    std::filesystem::path root; ///< プロジェクトのルートディレクトリ。
    std::filesystem::path projectFile; ///< プロジェクト定義ファイル (.fbzz_proj) のパス。
    std::filesystem::path settingsFile; ///< ProjectSettings ファイルのパス。
    std::filesystem::path sceneFile; ///< 開始シーンのファイルパス。
};

/// @note .fbzz_proj / ProjectSettings / 開始シーンのパス解決とエラーメッセージ保持を担当する。
class ProjectResolver {
public:
    /// @brief Standalone が --project の指定なしで起動するプロジェクトを選ぶ。
    /// @param[in] binaryDirectory 実行ファイルを格納するディレクトリ。
    /// @return .fbzz_proj の親ディレクトリ。配布情報が欠けている場合や未検出時は空パス。
    [[nodiscard]] FBZZ_ENGINE_API static std::filesystem::path FindStandaloneRoot(const std::filesystem::path& binaryDirectory);

    /// @note 指定パスから .fbzz_proj / ProjectSettings / start_scene を解決する。
    [[nodiscard]] FBZZ_ENGINE_API bool Resolve(const std::filesystem::path& projectPath);

    /// @note 解決済みプロジェクト情報を返す。
    [[nodiscard]] const LaunchProject& Get() const { return m_project; }

    /// @note Resolve() 失敗時に MessageBox へ表示する wide string を返す。
    [[nodiscard]] const std::wstring& ErrorMessage() const { return m_errorMessage; }

private:
    LaunchProject m_project; ///< 解決済みのプロジェクト情報。
    std::wstring  m_errorMessage; ///< Resolve が失敗した理由。成功時は空。
};

} // namespace fbzz
