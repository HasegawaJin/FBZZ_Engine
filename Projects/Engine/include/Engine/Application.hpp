/// @file    Application.hpp
/// @brief   エンジンのエントリポイントとメインループ。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note Window / Renderer / Audio / SceneManager を一箇所で所有する Application シングルトン。
/// @note sandbox や editor は Get() から各サブシステムへアクセスする。
#pragma once
#include <Engine/Api.hpp>
#include <Core/Memory/MemorySystem.hpp>
#include "Engine/Core/Platform/Window.hpp"
#include "Graphics/RHI/UI/IImGuiRenderer.hpp"
#include "Graphics/RHI/IRenderer.hpp"
#include "Graphics/RHI/Platform/RendererBackend.hpp"
#include "Engine/Scene/SceneManager.hpp"
#include <cstdint>
#include <memory>
#include <string>

namespace fbzz::audio {
class AudioManager;
class IAudioDevice;
}
namespace fbzz::util { class SaveStore; }
namespace fbzz::renderer {
struct RenderSettings;
class ResourceManager;
}

namespace fbzz::core {

class IModule;
namespace splash_detail {
class TextureWait;
}

class Application {
public:
    /// @brief 唯一のインスタンスを返す。
    FBZZ_ENGINE_API static Application& Get();

    /// @brief デフォルト設定 (エディタモード) で初期化する。
    FBZZ_ENGINE_API bool Init();
    /// @brief Standalone モード用: ウィンドウ設定を外部から指定して初期化する。
    /// @note ProjectSettings を Application::Init() より前に読み込んでウィンドウを正しいサイズで生成するため、Window::Config を受け取るオーバーロードを別途用意する。
    /// @param[in] preferredBackend プロジェクト設定で指定された描画バックエンド。ただしコマンドライン (--renderer=dx11 / dx12) が指定されていればそちらを優先する。
    FBZZ_ENGINE_API bool Init(const Window::Config& windowConfig,
              renderer::RendererBackend preferredBackend = renderer::RendererBackend::DX12);
    /// @brief 描画器・ウィンドウ・音声などを順に破棄する。
    FBZZ_ENGINE_API void Shutdown();
    /// @brief モジュールなしでメインループを回す。Quit が呼ばれるかウィンドウが閉じられるまで戻らない。
    FBZZ_ENGINE_API void Run();
    /// @brief モジュールを動かしながらメインループを回す。
    /// @param[in] module フレームごとに更新と描画を行うモジュール。Run の間は生存していること。
    /// @return 起動処理または初回描画に失敗した場合は false。
    FBZZ_ENGINE_API bool Run(IModule& module);
    /// @brief メインループの終了を要求する。現在のフレームの後で抜ける。
    FBZZ_ENGINE_API void Quit();

    /// @brief メインループが動作中か。
    bool                    IsRunning()      const { return m_isRunning; }
    /// @brief メインウィンドウを返す。Init の後でのみ有効。
    Window&                 GetWindow()      const { return *m_window; }
    /// @brief クライアント領域の幅 [px]。ウィンドウが無ければ 0。
    uint32_t                GetWindowWidth() const { return m_window ? m_window->GetWidth() : 0u; }
    /// @brief クライアント領域の高さ [px]。ウィンドウが無ければ 0。
    uint32_t                GetWindowHeight() const { return m_window ? m_window->GetHeight() : 0u; }
    /// @brief 描画器を返す。Init の後でのみ有効。
    renderer::IRenderer&      GetRenderer()      const { return *m_renderer; }
    /// @note ホストが使用する Manager だけを非所有で登録する。終了済みなら GetResourceManager は nullptr を返す。
    FBZZ_ENGINE_API void SetResourceManager(renderer::ResourceManager* resources);
    [[nodiscard]] FBZZ_ENGINE_API renderer::ResourceManager* GetResourceManager() const;
    renderer::IImGuiRenderer& GetImGuiRenderer() const { return *m_imguiRenderer; }
    /// @brief シーンの管理を返す。Init の後でのみ有効。
    scene::SceneManager&      GetSceneManager() const { return *m_sceneManager; }
    /// @brief Audio 初期化に失敗した場合は nullptr を返し、描画・編集機能だけで起動を継続する。
    audio::AudioManager*      GetAudioManager() const { return m_audioManager.get(); }
    /// @brief 進行データ (セーブ枠ごと) と環境設定 (枠に依らず 1 本) のランタイム永続化。
    /// @note 同居させると「別のセーブをロードしたら音量設定が戻った」という不具合になるため、セーブ枠を丸ごと差し替える方とは別に持つ。
    util::SaveStore&          GetSaveStore()   const { return *m_saveStore; }
    /// @brief 環境設定の保存先を返す。
    util::SaveStore&          GetConfigStore() const { return *m_configStore; }

    /// @brief ScriptProxy (graphics) が触る「実行中の」描画設定。所有はしない。
    /// @note Editor は Play 専用コピー、Standalone は解決済みランタイム設定を所有し、Application は非所有参照だけ預かる。
    /// @note Editor は Play 中だけ登録し、終了時に解除する。スクリプトの変更は編集用設定や品質アセットへ保存しない。
    void SetActiveRenderSettings(renderer::RenderSettings* settings) { m_activeRenderSettings = settings; }
    /// @brief 実行中の描画設定を返す。登録されていなければ nullptr。
    [[nodiscard]] renderer::RenderSettings* GetActiveRenderSettings() const { return m_activeRenderSettings; }

    /// @brief このプロセスが Editor UI をホストしているか。EditorApp::Init が立てる。
    /// @note Option 画面を持つゲームを Play するたびエディタが全画面へ飛びゲーム側の解像度へ縮むのを防ぐため、Editor は常にウィンドウモードとし窓に触る要求はここを見て握り潰す (Standalone では素通り)。
    void SetEditorHosted(bool hosted) { m_editorHosted = hosted; }
    /// @brief Editor が Application を内包して動かしているか。
    [[nodiscard]] bool IsEditorHosted() const { return m_editorHosted; }
    /// @brief 描画器の PSO 記録のファイルを、今のプロジェクトの `<ProjectRoot>/Library/PipelineCache/` へ合わせる。
    /// @note 毎フレームの開始で呼ばれる。プロジェクトが変わったときだけ描画器へ渡す。起動時の先行描画の前にも呼んでよい。
    /// @note 記録を読み戻すと、前回の起動で作った PSO を描画より先にワーカーで作り始める (Docs/design/graphics-library.md 6.1.2)。
    FBZZ_ENGINE_API void SyncPipelineCacheFile();
    /// @brief メモリ使用量の追跡を返す。
    MemorySystem&           GetMemorySystem() { return m_memorySystem; }
    /// @brief メモリ使用量の追跡を返す (const)。
    const MemorySystem&     GetMemorySystem() const { return m_memorySystem; }

private:
    FBZZ_ENGINE_API Application();
    FBZZ_ENGINE_API ~Application();

    /// @brief CPU フレームを開始し、入力を評価する。
    /// @param[in] module 入力ポーリング後に通知するモジュール。モジュールなしの実行では nullptr。
    /// @return ウィンドウを閉じる場合はフレームを取り消し、false を返す。
    [[nodiscard]] bool BeginInputFrame(IModule* module);
    /// @brief 正常に実行したフレームの計測とメモリ追跡を締める。
    void EndFrame();
    /// @brief 起動画面が残っている間、描いたフレームの表示結果を見て主ウィンドウへの引き渡しを進める。
    /// @param[in,out] textureWait 最初の画面で使う画像の待ち状態。起動中の全フレームで同じものを渡す。
    /// @note 描画スレッドの完了を待つので、起動画面が残っているフレームだけで呼ぶ。
    void HandOffStartup(splash_detail::TextureWait& textureWait);
    /// @brief 最初の画面に必要な画像がそろったかを更新し、待ち始めと待ち終わりを起動画面とログへ知らせる。
    /// @param[in,out] textureWait 前のフレームまでの待ち状態。このフレームの未公開の画像数で更新する。
    /// @note エディターではゲームの画像を待たないので、何もしない。
    void UpdateStartupTextureWait(splash_detail::TextureWait& textureWait);

    bool m_isRunning = true; ///< メインループを続けるか。false でループを抜ける。
    uint64_t m_resourceOwner = 0; ///< GPU リソースの所有者 ID。終了時に一括解放する単位。
    std::unique_ptr<Window>                   m_window; ///< メインウィンドウ。
    std::unique_ptr<renderer::IRenderer>      m_renderer; ///< 描画器。
    std::unique_ptr<renderer::IImGuiRenderer> m_imguiRenderer; ///< ImGui の描画器。
    std::unique_ptr<scene::SceneManager>      m_sceneManager; ///< シーンの管理。
    std::unique_ptr<audio::IAudioDevice>      m_audioDevice; ///< AudioManager は IAudioDevice を非所有参照するため、Device を先に宣言して後から破棄する。
    std::unique_ptr<audio::AudioManager>      m_audioManager; ///< 音声の管理。m_audioDevice を非所有参照する。
    std::unique_ptr<util::SaveStore>          m_saveStore; ///< ストアは Window / Renderer に依存しないため、コンストラクタで作る。Get() で取り出した直後から使えると呼び出し側の順序制約が減る。
    std::unique_ptr<util::SaveStore>          m_configStore; ///< エンジン設定の保存先。
    renderer::RenderSettings*                 m_activeRenderSettings = nullptr; ///< 描画設定への参照。所有はしない。未設定なら null。
    bool                                      m_editorHosted = false; ///< Editor が Application を内包して動かしているか。
    std::string                               m_pipelineCacheRoot; ///< 最後に PSO 記録のファイルを決めたプロジェクトのルート。
    uint64_t                                  m_pipelineCacheRootVersion = 0; ///< 最後に見た AssetDatabase::ProjectRootVersion。0 は未確認。
    MemorySystem                         m_memorySystem; ///< メモリ使用量の追跡。
};

} // namespace fbzz::core
