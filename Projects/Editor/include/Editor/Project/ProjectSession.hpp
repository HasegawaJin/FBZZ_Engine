/// @file    ProjectSession.hpp
/// @brief   プロジェクトの開閉。設定・ImGui レイアウト・管理スクリプト・Asset Browser のルート・最初のシーンを、開く順序どおりに切り替える。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

struct EditorContext;
struct EditorSettings;
class ManagedScriptEditor;
class PackageBuildService;
class ProjectSettingsAutoSave;
class SceneAutoSaveService;
class SceneDocumentService;
class ShaderHotReloadService;
class StandalonePlaySession;

/// @brief ProjectSession がパネルと EditorApp 固有の処理へ届くための呼び出し口。借用するものはすべて ProjectSession より長く生きる。
struct ProjectSessionHooks {
    EditorContext*           ctx = nullptr; ///< プロジェクトのルート・設定・シーンの状態を切り替える Editor 状態。必須。
    EditorSettings*          settings = nullptr; ///< プロジェクトごとの editor_settings.toml を読み込む先。必須。
    StandalonePlaySession*   standalonePlay = nullptr; ///< 切り替え前に止める別プロセスの Play。必須。
    PackageBuildService*     packageBuild = nullptr; ///< 切り替え前に取り消す配布ビルド。必須。
    SceneDocumentService*    sceneDocument = nullptr; ///< 保存中の拒否と最初のシーンの読み込み、タイトル更新に使う。必須。
    ProjectSettingsAutoSave* projectSettings = nullptr; ///< ProjectSettings.toml の保存先と保存済みの基準を渡す相手。必須。
    SceneAutoSaveService*    sceneAutoSave = nullptr; ///< 異常終了の検出と生存印を書く相手。必須。
    ShaderHotReloadService*  shaderHotReload = nullptr; ///< プロジェクトを開いたことを知らせる相手。必須。
    std::function<void()> applyEditorSettings; ///< 読み込んだ EditorSettings を EditorContext のライブ値へ反映する (パネルは除く)。必須。
    std::function<void(const std::string&)> setAssetBrowserRoots; ///< 開いている Asset Browser すべてへ Assets のルートを配る。必須。
    std::function<void()> loadPanelSettings; ///< 各パネルへ設定を適用し、通常の開閉状態を戻す。ルートを配った後に呼ぶ。必須。
};

/// @brief プロジェクトの開閉を担う。Editor は 1 つのプロジェクトを開いて使うが、Open を再度呼べば前のプロジェクトを閉じて切り替える。
/// @note EditorApp が所有する。C# スクリプトの編集サービスと ImGui のレイアウトファイルのパスは、プロジェクトの寿命に属するためここが持つ。
class ProjectSession {
public:
    ProjectSession();
    ~ProjectSession(); ///< ManagedScriptEditor の完全型が見える .cpp で定義する。

    /// @brief 呼び出し口を結ぶ。Open と Close はこれを済ませてから呼ぶ。
    /// @param[in] hooks 借用する Editor 状態と、パネルへ届く処理。
    void Bind(ProjectSessionHooks hooks);

    /// @brief プロジェクトを開く。開いているプロジェクトがあれば先に閉じる。
    /// @param[in] projectRoot プロジェクトのルート (UTF-8)。
    /// @param[in] projectSettingsPath ProjectSettings.toml のパス。空なら既定値のまま。
    /// @param[in] scenePath 起動時に開くシーン。保存済みの前回シーンがプロジェクト内にあればそちらを優先する。
    /// @return 開けたら true。シーン保存中・モデル変換中・SDK の選択失敗・シーン読み込み失敗では false。
    bool Open(const std::string& projectRoot, const std::string& projectSettingsPath, const std::string& scenePath);

    /// @brief 開いているプロジェクトの C# 管理スクリプトを止め、EditorContext から外す。Shutdown と Open の切り替えが共有する。
    void Close();

    /// @return C# 管理スクリプトの編集サービス。プロジェクトを開いていなければ nullptr。
    [[nodiscard]] ManagedScriptEditor* ManagedScripts() const { return m_managedScripts.get(); }
    /// @return io.IniFilename が指す ImGui レイアウトファイルのパス。プロジェクトを開くまでは空。
    [[nodiscard]] const std::string& ImGuiIniPath() const { return m_imguiIniPath; }

    /// @brief 起動時に開くシーンを決める。前回のシーンがプロジェクト内に実在すればそれ、無ければ指定、それも無ければ開始シーン。
    /// @param[in] projectRoot プロジェクトのルート。
    /// @param[in] requestedScene 呼び出し元が指定したシーン。空でもよい。
    /// @param[in] lastScene 前回開いていたシーン (保存済み設定)。相対ならルート基準。
    /// @param[in] startScene ProjectSettings の開始シーン。相対ならルート基準。
    /// @return 開くシーンのパス。決まらなければ空。
    [[nodiscard]] static std::string ChooseInitialScene(const std::string& projectRoot, const std::string& requestedScene,
                                                        const std::string& lastScene, const std::string& startScene);
    /// @brief .fbzz_proj からビルドの出力先とターゲット名を読み、EditorContext へ反映する。
    /// @param[in,out] ctx engineRoot・projectBuildRoot・standaloneTargetName・projectTargetName を更新する。projectRoot を読む。
    /// @param[in] engineRoot 選んだ SDK のルート。
    static void LoadBuildMetadata(EditorContext& ctx, const std::filesystem::path& engineRoot);

private:
    ProjectSessionHooks m_hooks; ///< パネルと EditorApp 固有の処理への呼び出し口。
    std::unique_ptr<ManagedScriptEditor> m_managedScripts; ///< C# 編集、コンパイルと Editor への公開を管理する。
    std::string m_imguiIniPath; ///< io.IniFilename が指すパス。ImGui は文字列を借用するのでここで寿命を保つ。
};

} // namespace fbzz::editor
