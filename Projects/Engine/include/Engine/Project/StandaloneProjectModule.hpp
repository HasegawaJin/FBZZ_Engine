/// @file    StandaloneProjectModule.hpp
/// @brief   Standaloneプロジェクト共通のゲーム更新・描画モジュール。
/// @author  Hasegawa Jin
/// @date    2026-06-22
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Core/Platform/IModule.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <Engine/Project/ProjectRuntime.hpp>

#include <filesystem>

namespace fbzz::renderer {
class IRenderer;
class ResourceManager;
}

namespace fbzz::scene {

/// @brief Standalone の起動がどこまで進んだかを持ち、起動の失敗と起動中に閉じる操作を区別する。
/// @note 開始シーンは最初の Update で読み込むので、その前に起動画面を閉じると確認されないまま終わる。閉じる操作は失敗ではない。
class StandaloneStartupState {
public:
    /// @brief OnInit の始めに呼ぶ。初期化を終えるまでは成功とみなさない。
    void BeginInit() { m_stage = Stage::INITIALIZING; }
    /// @brief OnInit を最後まで終えたときに呼ぶ。以後は最初の Update で開始シーンを確かめる。
    void FinishInit() { m_stage = Stage::WAITING_FOR_START_SCENE; }
    /// @brief 最初の Update で開始シーンを確かめる必要があるか。
    [[nodiscard]] bool WaitingForStartScene() const { return m_stage == Stage::WAITING_FOR_START_SCENE; }
    /// @brief 最初の Update で開始シーンを確かめた結果を記録する。
    /// @param[in] loaded 開始シーンが有効なシーンとして読み込めたか。
    void ResolveStartScene(bool loaded) { m_stage = loaded ? Stage::STARTED : Stage::START_SCENE_FAILED; }
    /// @brief ホストが終了コードを決めるための判定。
    /// @return 初期化を終え、開始シーンの読み込みにも失敗していなければ true。開始シーンを確かめる前に閉じられた場合も true。
    [[nodiscard]] bool Succeeded() const
    {
        return m_stage == Stage::WAITING_FOR_START_SCENE || m_stage == Stage::STARTED;
    }

private:
    /// @brief 起動の段階。
    enum class Stage {
        INITIALIZING, ///< OnInit の途中、または OnInit が失敗した。
        WAITING_FOR_START_SCENE, ///< OnInit を終え、最初の Update で開始シーンを確かめるのを待っている。
        STARTED, ///< 開始シーンを読み込めた。
        START_SCENE_FAILED, ///< 開始シーンを読み込めなかった。
    };

    Stage m_stage = Stage::INITIALIZING; ///< 今の起動の段階。OnInit の前は初期化前として失敗扱いにする。
};

/// @brief Sandbox と GameHub 生成プロジェクトで共通の Standalone 実行ループを提供する。
/// @note 各プロジェクトが初期化・更新・描画・終了処理を複製すると、片方で修正したランタイム不具合がもう片方に残るため、実行経路全体を Engine 側に集約する。
class StandaloneProjectModule final : public core::IModule {
public:
    /// @brief プロジェクトの Assets ルートと開始シーンを使って Standalone 実行を構成する。
    /// @param[in,out] settings 非 const。`graphics` プロキシ (Option 画面) が実行中に `settings.render` を書き換えるため可変で握る。配布ゲームは ProjectSettings をファイルへ書き戻さないので、書き換えはプロセスが生きている間だけ効く。
    FBZZ_ENGINE_API StandaloneProjectModule(renderer::IRenderer& renderer,
                            renderer::ResourceManager& resources,
                            std::filesystem::path projectRoot,
                            std::filesystem::path startSceneFile,
                            ProjectSettings& settings);

    /// @note エディターの Play からシーンファイルを直接選べる。ProjectSettings の変更や、同名ファイルの候補検索は不要。
    FBZZ_ENGINE_API StandaloneProjectModule(renderer::IRenderer& renderer,
                            renderer::ResourceManager& resources,
                            std::filesystem::path projectRoot,
                            std::filesystem::path startSceneFile,
                            ProjectSettings& settings,
                            bool exactStartScene);

    [[nodiscard]] FBZZ_ENGINE_API bool OnInit() override;
    FBZZ_ENGINE_API void OnUpdate(float dt) override;
    FBZZ_ENGINE_API void OnLateUpdate(float dt) override;
    FBZZ_ENGINE_API void OnRender() override;
    FBZZ_ENGINE_API void OnShutdown() override;
    /// @brief ホストは Application::Run の後に参照し、起動失敗と通常終了を区別する。
    /// @return 初期化と開始シーンの読み込みに失敗していなければ true。最初の Update の前に起動画面や窓を閉じた場合も true。
    [[nodiscard]] bool StartedSuccessfully() const { return m_startup.Succeeded(); }

private:
    renderer::IRenderer&       m_renderer; ///< 描画器。所有はしない。
    renderer::ResourceManager& m_resources; ///< リソース管理。所有はしない。
    std::filesystem::path      m_projectRoot; ///< プロジェクトのルートディレクトリ。
    std::filesystem::path      m_startSceneFile; ///< 開始シーンのファイルパス。
    ProjectSettings&           m_settings; ///< プロジェクト設定。所有はしない。
    ProjectRuntime             m_runtime; ///< プロジェクトの実行系。
    bool                       m_managedLoaded = false; ///< C# のマネージドゲームを読み込み済みか。OnShutdown で解放する。
    bool                       m_exactStartScene = false; ///< 開始シーンを指定されたパスのまま使うか。
    StandaloneStartupState     m_startup; ///< 起動がどこまで進んだか。初期化の失敗・開始シーンの失敗・確認前の終了を区別する。
};

}
