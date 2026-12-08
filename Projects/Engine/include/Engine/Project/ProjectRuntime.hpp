/// @file    ProjectRuntime.hpp
/// @brief   Editor PlayとStandaloneで共有するプロジェクト実行状態と更新パイプライン。
/// @author  Hasegawa Jin
/// @date    2026-06-22
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Project/ProjectSettings.hpp>
#include <Engine/Scene/SceneManager.hpp>
#include <Engine/Scene/Scripting/ScriptRuntime.hpp>
#include <memory>
#include <Physics/World/World.hpp>

#include <filesystem>
#include <cstdint>
#include <string>
#include <array>

namespace fbzz::renderer {
class IRenderer;
class ResourceManager;
}

namespace fbzz::scene {
struct UISystemContext;

/// @brief SceneManager・Physics・Game UI を一つの実行単位として所有し、共通順序で駆動する。
/// @note Module ごとに個別所有すると、LoadScene を受ける Manager と Update する Manager が分離し、Editor Play と Standalone で挙動差が出る。
class ProjectRuntime final {
public:
    /// @brief シーン管理・物理ワールド・ゲーム UI の所有者を作る。
    FBZZ_ENGINE_API ProjectRuntime();
    /// @brief 所有する実行系を破棄する。
    FBZZ_ENGINE_API ~ProjectRuntime();
    /// @note ProjectSettingsをPhysics、Scheduler、Game UIへ適用する。
    FBZZ_ENGINE_API void ApplySettings(const ProjectSettings& settings);

    /// @note EditorのScene Viewなど、Game UI以外のUI Contextへ同じ設定を適用する。
    FBZZ_ENGINE_API void ApplyAdditionalUIContext(const ProjectSettings& settings, UISystemContext& context);

    /// @note プロジェクト配下の全Sceneを共通SceneManagerへ登録する。
    FBZZ_ENGINE_API void RegisterScenes(const std::filesystem::path& projectRoot,
                        renderer::ResourceManager& resources);

    /// @note Editor所有Sceneを実行対象としてバインドする。nullptrでowned Sceneへ戻す。
    FBZZ_ENGINE_API void BindExternalScene(Scene* scene);

    /// @note Play中のLoadSceneでManagerが所有したSceneを破棄し、保留中の遷移要求も捨てる。
    /// @note EditorがStopで編集Sceneへ戻るときに呼ぶ。
    FBZZ_ENGINE_API void ReleaseOwnedScene();

    /// @note 遷移で切り替わった実行中Sceneの登録名。遷移していなければ空。
    [[nodiscard]] const std::string& ActiveSceneName() const { return m_sceneManager.ActiveSceneName(); }

    /// @note 登録済みScene名への遷移を要求する。
    FBZZ_ENGINE_API void LoadScene(const std::string& sceneName);

    /// @note 開始Sceneファイルのstemを登録名として遷移を要求する。
    FBZZ_ENGINE_API void LoadScene(const std::filesystem::path& sceneFile);

    /// @note 共通のSimulation設定を適用してSystemSchedulerを更新する。
    /// @param[in] simulating このフレームでシミュレーションを進めるか (Pause 中は false)。
    /// @param[in] playing    Play セッションが続いているか。Pause 中も true。
    /// @note 既定の true は Standalone (常に Play セッション) を指す。
    /// @note Editor は Pause を simulating=false / playing=true で表す。
    FBZZ_ENGINE_API void Update(float dt,
                const ProjectSettings& settings,
                bool simulating,
                bool singleStep = false,
                bool playing = true);

    /// @note Update後のLateUpdateフェーズを駆動する。
    FBZZ_ENGINE_API void LateUpdate(float dt);

    /// @note ScriptProxyが同じSceneManagerとViewportを参照するようRuntime Contextを有効化する。
    FBZZ_ENGINE_API void ActivateScriptRuntime(renderer::IRenderer& renderer,
                               uint32_t viewportWidth,
                               uint32_t viewportHeight);
    /// @note ヘッドレスホストはレンダラーなしで Scene と終了処理を同じように管理できる。
    FBZZ_ENGINE_API void ActivateScriptRuntime(uint32_t viewportWidth, uint32_t viewportHeight);

    /// @note Game ViewportのリサイズをScriptProxyへ反映する。
    FBZZ_ENGINE_API void UpdateScriptViewport(uint32_t viewportWidth, uint32_t viewportHeight);
    /// @note Editor は Script 更新前に Game View 内の現在位置を渡す。他のホストはクライアント座標を使う。
    FBZZ_ENGINE_API void SetUIPointerPosition(math::Vector2 position);
    /// @note 非所有 host hook の登録/解除。次の Activate でも保持し、Shutdown で解除する。
    FBZZ_ENGINE_API void SetScriptQuitHandler(ScriptRuntime::QuitHandler handler, void* context);

    /// @note ScriptProxyの参照を解除し、外部Sceneバインドを外す。
    FBZZ_ENGINE_API void Shutdown();

    /// @brief シーンの管理を返す。
    [[nodiscard]] SceneManager& GetSceneManager() { return m_sceneManager; }
    /// @brief シーンの管理を返す (const)。
    [[nodiscard]] const SceneManager& GetSceneManager() const { return m_sceneManager; }
    /// @brief 物理ワールドを返す。
    [[nodiscard]] physics::World& GetPhysicsWorld() { return m_physicsWorld; }
    /// @brief ゲーム UI の文脈を返す。初回の呼び出しで作る。
    [[nodiscard]] FBZZ_ENGINE_API UISystemContext& GetGameUIContext();
    /// @brief 現在アクティブなシーンを返す。無ければ nullptr。
    [[nodiscard]] Scene* GetActiveScene() { return m_sceneManager.GetActive(); }

private:
    struct DisplayIntent {
        uint64_t scene = 0; ///< 要求を登録した Play シーンの描画世代。一致しなければ破棄する。
        uint32_t first = 0, second = 0; ///< 要求の引数。ウィンドウモードは first (0 か 1)、クライアントサイズは first (幅) と second (高さ)、垂直同期は first (0 か 1)。
        bool pending = false; ///< 次のフレームで適用する要求が残っているか。
    };
    /// @note callback の同期処理中には Window/renderer を resize しない。次 frame に exact Scene を再照合する。
    FBZZ_ENGINE_API void ApplyDisplayIntents();
    FBZZ_ENGINE_API void BindDisplayHandler();
    std::array<DisplayIntent, 3> m_displayIntents{};
    SceneManager     m_sceneManager; ///< シーンの管理。
    physics::World   m_physicsWorld; ///< 物理ワールド。
    std::unique_ptr<UISystemContext> m_gameUICtx; ///< ゲーム UI の文脈。GetGameUIContext() で遅延生成する。
    ScriptRuntime    m_scriptRuntime; ///< C# スクリプトのランタイム。
    math::Vector2    m_uiPointerPosition; ///< UI へ渡すポインター位置。m_uiPointerFrame と同じフレームのときだけ有効。
    uint64_t         m_uiPointerFrame = UINT64_MAX; ///< m_uiPointerPosition を設定したフレーム番号。UINT64_MAX なら未設定。
};

}
