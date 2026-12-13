/// @file    ProjectSettings.hpp
/// @brief   プロジェクト共通設定の定義と永続化。
/// @author  Hasegawa Jin
/// @date    2026-05-23

/// @note タグ名・レイヤー名など、エディタとランタイムで共有する軽量設定。
/// @note 読み書きは bool で成否を返し、例外は使わない。
#pragma once
#include <Engine/Api.hpp>
#include <array>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Engine/Audio/Playback/AudioBus.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Core/Platform/SplashSettings.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Platform/RendererBackend.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {
struct IReflector;
} // namespace fbzz::scene

namespace fbzz {

struct PhysicsSettings {
    int           hz       = 60; ///< 物理シミュレーションの更新頻度 [Hz]。
    int           substeps = 1; ///< 1 更新あたりのサブステップ数。
    math::Vector3 gravity  = { 0.0f, -9.81f, 0.0f }; ///< 重力加速度 (ワールド空間 [m/s^2])。

    /// @brief レイヤー同士がぶつかるか。既定は «全部ぶつかる»。
    /// @note 親の剛体だけを除外する当たりにも使うため、BroadPhase の layerFilter へ渡す値を保持する。
    /// @note 衝突解決は 1 組に 1 回のため、除外関係は対称に保持する。
    LayerCollisionMatrix collisionMatrix;
};

struct AudioSettings {
    float masterVolume = 1.0f; ///< 全体の音量。0..1。Master バスの音量へ反映する。

    int voiceLimit = 48; ///< 同時 voice の上限。超過時は優先度の低い音を畳んで場所を空ける。

    std::vector<audio::BusDesc> buses = audio::DefaultBusLayout(); ///< 先頭は必ず Master。旧キー bgmVolume / seVolume は読まず、移行は SettingsMigrate が行う。

    /// @brief masterVolume を反映した AudioManager::ApplyBusLayout 用の構成。
    [[nodiscard]] FBZZ_ENGINE_API std::vector<audio::BusDesc> BuildBusLayout() const;
};

struct ScreenSettings {
    int width  = 1920; ///< 画面の横解像度 [px]。
    int height = 1080; ///< 画面の縦解像度 [px]。
};

struct AppSettings {
    int targetFps = 60; ///< 0 は無制限。
    /// @note 描画バックエンドは EditorLauncher が Application::Init より前に起動プロジェクトから読む。
    /// @note --renderer= があれば優先。起動後のプロジェクト切り替えではバックエンドを変更しない。
    renderer::RendererBackend rendererBackend = renderer::RendererBackend::DX12;
};

/// @brief 配布ゲームのウィンドウ設定。
/// @note Application::Init より前に読み、正しいサイズとタイトルで生成する。
struct WindowSettings {
    std::string title      = "FBZZ Game"; ///< ウィンドウのタイトル。
    int         width      = 1920; ///< クライアント領域の幅 [px]。
    int         height     = 1080; ///< クライアント領域の高さ [px]。
    bool        fullscreen = false; ///< true ならフルスクリーンで起動する。
};

struct UISettings {
    std::string defaultFontPath = "Assets/Fonts/Default/Roboto/Roboto-VariableFont_wdth,wght"; ///< UI の既定フォントのパス (拡張子なし、プロジェクト相対)。
};

/// @brief カーソルの «絵» だけを持つ設定。拘束と表示はここには置かない。
/// @note 実行中の cursor.Push 要求はスクリプトが正本。ここには差し替え可能な絵だけを残す。
struct CursorAppearance {
    struct ShapeImage {
        std::string path; ///< プロジェクト相対パス。空なら OS の既定矢印。
        float       hotspotX = 0.0f; ///< 画像左上から実際に指す点までの画素。
        float       hotspotY = 0.0f; ///< 画像左上から実際に指す点までの縦方向の画素。
    };

    bool hardwareCursor = true; ///< false なら OS 既定の矢印を使う。
    std::array<ShapeImage, core::kCursorShapeCount> shapes{};

    /// @brief 絶対 projectRoot から画像を読み、Play 開始時と配布ゲーム起動時に OS へ適用する。
    FBZZ_ENGINE_API void Apply(const std::string& projectRoot) const;
};

struct ProjectMetadataSettings {
    std::string name; ///< プロジェクト名。
    std::string defaultScene = "Assets/Scenes/Main.scene"; ///< 既定のシーンのパス (プロジェクト相対)。
};

struct RuntimeSettings {
    std::string startScene = "Assets/Scenes/Main.scene"; ///< 配布ゲームが最初に開くシーンのパス (プロジェクト相対)。
};

/// @brief ゲーム固有の設定をひとまとめにするサブ構造体。
/// @note タグ・レイヤー名・シーンパス等を game に集約し、エンジン側の誤った依存を防ぐ。
struct GameProjectConfig {
    ProjectMetadataSettings      project; ///< プロジェクトのメタ情報。
    RuntimeSettings              runtime; ///< 実行時の設定。
    std::vector<std::string>    tags = {
        "Untagged", "Respawn", "Finish", "EditorOnly",
        "MainCamera", "Player", "GameController"
    };
    std::array<std::string, 32> layerNames = {
        "Default", "TransparentFX", "Ignore Raycast", "", "Water", "UI",
        "", "", "", "Static", "", "", "", "", "", "",
        "", "", "", "", "", "", "", "", "", "",
        "", "", "", "", "", ""
    };
};

struct ProjectSettings {
    GameProjectConfig            game; ///< タグ・レイヤー・シーンパス等のゲーム固有設定。
    PhysicsSettings              physics; ///< 物理の設定。
    renderer::RenderSettings     render; ///< 描画の設定。
    scene::DebugViewSettings     debugView; ///< 診断表示の既定。TOML では [render] の showColliders / showUIRects / showDecalBounds と同じ鍵で読み書きする。
    std::string                  renderPipelineAssetPath; ///< 読込時は AssetManager が初期化されるまでこの参照を解決しない。render は割り当て解除やアセット欠落時にも使う代替設定。
    AudioSettings                audio; ///< 音声の設定。
    UISettings                   ui; ///< UI の設定。
    ScreenSettings               screen; ///< 画面の設定。
    AppSettings                  app; ///< アプリケーションの設定。
    WindowSettings               window; ///< 配布ゲームのウィンドウの設定。
    core::SplashSettings         splash; ///< Standalone の起動画面の設定。
    CursorAppearance             cursor; ///< カーソルの絵だけ。拘束と表示はスクリプトが持つ。

    FBZZ_ENGINE_API static ProjectSettings Default();
    FBZZ_ENGINE_API bool Load(const std::string& path);
    /// @note 設定値だけを読む。入力バインドやディスクを変更せず、呼び出し側の編集用コピーへ適用できる。
    /// @note 読めない型の render.hybrid / render.pipelineAsset があれば何も適用せず false を返す。
    [[nodiscard]] FBZZ_ENGINE_API bool LoadFromToml(std::string_view text);
    FBZZ_ENGINE_API bool Save(const std::string& path) const;
    /// @brief Save が書く TOML 本文。既定値や空配列も含め全キーを列挙する。
    /// @note エディターの自動保存が «前回保存した内容と違うか» の比較や、設定ドキュメントの編集 (Inspect / Patch) にも使う (構造体に == が無いため)。
    [[nodiscard]] FBZZ_ENGINE_API std::string ToToml() const;

    /// @brief 読み込みと書き出しで共通の、キー名とファイル上の構造の唯一の定義。
    /// @param[in,out] reflector TomlReadReflector なら値を上書きし、TomlWriteReflector なら書き出す。
    /// @note render.hybrid と physics.ignoreCollisions は Reflect で表せないため LoadFromToml / ToToml が別に扱う。値の範囲は Reflect の外 (ProjectSettings.cpp の Sanitize) で丸める。
    FBZZ_ENGINE_API void Reflect(scene::IReflector& reflector);
};

} // namespace fbzz
