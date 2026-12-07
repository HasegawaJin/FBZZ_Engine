/// @file    EditorSettings.hpp
/// @brief   エディター設定の永続化 (toml++ 使用)。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note 設定は 2 か所に分かれる (Load/Save が振り分ける)。`Assets/EditorConfig/editor_settings.toml`
/// @note — チーム共有 (git 追跡: ビュー/スナップ/ギズモ/ホットキー/インポート既定/ビルド設定)。
/// @note `<projectRoot>/Library/EditorLocalState.toml` — 個人の作業状態 (git 管理外、触るたびに
/// @note 書き換わる)。共有ファイルに混ぜると全員が同じ行で衝突し続ける (Unity の UserSettings/ と同じ)。
#pragma once
#include <Editor/BuildPipeline/BuildSettings.hpp>
#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <Editor/Project/EditorSettingsSections.hpp>
#include <string>

namespace fbzz::editor {

/// @brief エディター設定の全体。パネル・機能ごとの構造体 (EditorSettingsSections.hpp) を束ねる。
/// @note TOML のテーブル名とキー名は各構造体の Reflect が持つ。ここはメンバーの束ねと、保存先 2 か所への振り分けだけを行う。
struct EditorSettings {
    /// @name チーム共有 (editor_settings.toml)
    /// @{
    UiSettings           ui; ///< Editor UI の言語・スケール・マルチビューポート。
    SceneViewSettings    sceneView; ///< Scene View の表示設定。
    SnapSettings         snap; ///< 変換ギズモのスナップ設定。
    GizmoSettings        gizmo; ///< 変換ギズモの操作モード。
    GameViewSettings     gameView; ///< Game View と再生方法の設定。
    GeneralSettings      general; ///< Editor 全体の動作設定。
    TerrainToolSettings  terrainTool; ///< Terrain Tool のウィンドウ表示とブラシ設定。
    MapModeSettings      mapMode; ///< Map Mode のフィルターと作業ツール。
    HierarchySettings    hierarchy; ///< Hierarchy パネルの表示設定。
    HotkeySettings       hotkeys; ///< 既定から変更したホットキー。
    AutosaveSettings     autosave; ///< シーンのオートセーブと Fluid Editor の自動保存。
    DebugOverlaySettings debugOverlay; ///< レンダリング診断オーバーレイ。

    /// @note [import] に保存する。FBX インポートへ初期値として渡す。
    FbxImportOptions     defaultImportOptions; ///< FBX インポートへ初期値として渡す設定。EditorSettings に保存する。

    /// @note 配布ビルドの構成 (シーン一覧・出力先・製品名) は専用ファイルを増やすほどの
    /// @note 独立性がないため、エディターが覚えている他の状態と同じ 1 ファイルに集約する。
    BuildSettings        build; ///< ゲームのシーン一覧、製品名、出力先を含むチーム共有の配布ビルド設定。
    /// @}

    /// @name 共有と個人の両方にまたがる
    /// @{
    FluidEditorSettings  fluidEditor; ///< Fluid Editor の設定。共有の [fluid_editor] と個人の [fluid_editor_state]。
    /// @}

    /// @name 個人状態 (Library/EditorLocalState.toml)
    /// @{
    SceneCameraSettings       camera; ///< Scene View のデバッグカメラの設定・前回位置・ブックマーク。
    SceneFileSettings         sceneFile; ///< 次回開くシーンと最近開いたシーン。
    AssetBrowserSettings      assetBrowser; ///< Asset Browser の個人設定。
    ConsoleSettings           console; ///< Console パネルの個人設定。
    AnimationPreviewSettings  animationPreview; ///< Animation Preview パネルの個人設定。
    ProfilerSettings          profiler; ///< Profiler の収集設定と絞り込み条件。
    PanelStateSettings        panelState; ///< パネルの開閉と Inspector セクションの折り畳み状態。
    SfxEditorSettings         sfxEditor; ///< SFX Editor の個人設定。
    /// @}

    /// @note projectRoot を渡すと sceneFile.lastPath を相対パスで保存し、ロード時に絶対パスに戻す。
    /// @note 絶対パスのまま保存するとプロジェクトフォルダを移動した後に無効になるため。
    bool Load(const std::string& path, const std::string& projectRoot = "");
    bool Save(const std::string& path, const std::string& projectRoot = "") const;
    /// @note 共有設定と個人状態を結合した編集用の値。ディスクを変更しない。
    [[nodiscard]] std::string ToToml(const std::string& projectRoot = "") const;
    [[nodiscard]] bool LoadFromToml(const std::string& text, const std::string& projectRoot = "");
    /// @note 通常保存とMCPが同じキー定義を使う。sharedとlocalは実際の保存先ごとの本文。
    void SerializeToml(std::string& shared, std::string& local, const std::string& projectRoot = "") const;

};

} // namespace fbzz::editor
