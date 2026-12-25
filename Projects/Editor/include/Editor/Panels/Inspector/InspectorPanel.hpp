/// @file    InspectorPanel.hpp
/// @brief   選択 Entity のコンポーネントを表示・編集する。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once

#include <Editor/Panels/IPanel.hpp>
#include <Editor/Panels/Preview/FontPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreview.hpp>
#include <Editor/Panels/Preview/TexturePreview.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <any>
#include <memory>
#include <string>
#include <typeinfo>

namespace fbzz::scene { class GameObject; }

namespace fbzz::editor {

struct AssetInspectorState;
struct MultiSelectInspectorState;
struct InspectorPrefabOverrideCache;
struct TerrainWaterInspectorState;

class InspectorPanel : public IPanel {
public:
    InspectorPanel();
    ~InspectorPanel() override;
    InspectorPanel(const InspectorPanel&) = delete;
    InspectorPanel& operator=(const InspectorPanel&) = delete;

    void OnRegisterOperators(OperatorRegistry& registry) override;
    const char* GetWindowName() const override { return "Inspector"; }
    void OnShutdown() override;

    /// @brief 共有 DataAsset の編集を path 別に保存待ちへ登録する。
    /// @note UI の操作中は保存せず、失敗後は再編集または明示保存まで自動再試行しない。
    static void QueueDataAssetSave(const std::string& path);
    /// @brief 全パネル描画後、選択外・非表示になった DataAsset の編集を確定する。
    /// @note 現フレームに表示されたアセットの active 操作と、明示 Discard は保持する。
    static void FlushPendingDataAssetSaves(EditorContext& ctx);
    /// @note プロジェクト終了時は managed generation より先に document と保存 callback を解放する。
    static void ResetPendingDataAssetSaves();

protected:
    void OnBeforeBegin(EditorContext& ctx) override;
    void OnRenderContent(EditorContext& ctx) override;

private:
    std::any              m_componentClipboard; ///< Inspector でコピーしたコンポーネントの値。次の貼り付けで参照する。
    const std::type_info* m_componentClipboardType = nullptr; ///< コピーしたコンポーネントの実体型。貼り付け先と照合する。
    char                  m_addComponentFilter[64] = {}; ///< コンポーネント追加ポップアップの検索欄。
    bool                  m_sectionStateRestored = false; ///< 保存されていたセクション開閉状態を ImGui へ復元済みか。

    /// @brief Hierarchy の選択変更から Inspector の対象を固定する。
    /// @note IK Solver の編集中も同じオブジェクトを表示し続ける。
    bool            m_locked         = false; ///< 選択が変わっても、Inspector の表示対象を固定するか。
    scene::EntityID m_lockedEntityId = {}; ///< Inspector が表示に固定したシーンエンティティ。

    /// @brief アセット Inspector とロック対象の状態。
    /// @note Asset ロックは m_locked と無効な m_lockedEntityId と path の組み合わせで表す。
    std::string                                          m_inspectedAssetPath; ///< アセット Inspector が現在表示しているファイルのパス。
    asset::AssetHandle<asset::MaterialAsset>             m_inspectedMat; ///< 現在表示中のマテリアルアセットの参照ハンドル。

    /// @brief .mat Inspector 下部のプレビュー。
    /// @note Preview パネルとは視点と照明を共有しない。
    MaterialPreviewView m_materialPreview; ///< Inspector で材質の編集内容を描くパネル所有のプレビュー。
    TexturePreviewView  m_texturePreview; ///< 画像の Inspector 下部プレビュー。
    FontPreviewView     m_fontPreview; ///< フォントの Inspector 下部プレビュー。

    /// @note DrawAssetInspector の初回呼び出しで生成する。
    std::unique_ptr<InspectorPrefabOverrideCache> m_overrideCache; ///< Prefab Overrides 差分一覧のキャッシュ。初回描画時に生成する。
    scene::EntityID m_namingEntity = {}; ///< 名前欄を編集中の GameObject。確定時に Undo 対象を特定する。
    std::string     m_nameBeforeEdit; ///< 名前欄の編集開始時の名前。Undo の復元値になる。
    std::unique_ptr<TerrainWaterInspectorState> m_terrainWaterState; ///< Terrain / Water Inspector の UI 状態。初回描画時に生成する。
    std::unique_ptr<MultiSelectInspectorState> m_multiSelectState; ///< 複数選択 Inspector の UI 状態。初回描画時に生成する。
    std::unique_ptr<AssetInspectorState> m_assetState; ///< アセット Inspector の編集中ドラフト・Undo 追跡・読み込みキャッシュ。

    /// @brief 選択中のアセットの Inspector を描く。パスから種別を引き、下の種別ごとの描画関数へ振り分ける。
    /// @param[in,out] ctx エディターの文脈。
    /// @param[in] assetPath 選択中のアセットのパス。原本 (モデル・画像) なら隣の .meta を描く。
    void DrawAssetInspector(EditorContext& ctx, const std::string& assetPath);
    /// @brief エンジンのコンポーネントのカードを、分類ごとに集める。C# とスクリプトのカードは含まない。
    /// @param[in,out] go 対象の GameObject。
    /// @param[in,out] ctx エディターの文脈。
    /// @note ctx.inspectorComponentCollector があれば描かずに登録し、呼び出し側が保存済みの順で描く。
    void DrawNativeComponentCards(scene::GameObject& go, EditorContext& ctx);
    /// @brief Play / Pause 中の実行用オブジェクトを描き、値の編集をその場で実行中のシーンへ反映する。
    /// @param[in,out] go 実行用シーンの GameObject。
    /// @param[in,out] ctx エディターの文脈。
    /// @note 名前・Prefab・コンポーネントの追加と削除は出さない。停止すると実行用シーンごと破棄される。
    void DrawPlayInspector(scene::GameObject& go, EditorContext& ctx);
    /// @brief Terrain / Water Inspector の UI 状態を返す。未生成なら作る。
    TerrainWaterInspectorState& TerrainWaterState();

    /// @name 種別ごとのアセット Inspector
    /// 実装は InspectorPanel_Asset<種別>.cpp。引数の absPath は描く対象のファイル (原本の場合は隣の .meta)、ext はその小文字の拡張子。
    /// @{
    /// @brief .mat (マテリアル) の Inspector。編集内容は編集の終わりで保存する。
    void DrawMaterialAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief .vfx (エフェクト) の Inspector。
    void DrawVfxAssetInspector(EditorContext& ctx, const std::string& absPath);
    /// @brief .animcontroller の Inspector。編集は Animation Graph で行う。
    void DrawAnimatorControllerAssetInspector(EditorContext& ctx, const std::string& absPath);
    /// @brief モデル原本 (.fbx .obj .gltf .glb) の Inspector。
    void DrawModelSourceAssetInspector(EditorContext& ctx, const std::string& absPath, const std::string& ext);
    /// @brief 統合モデルバイナリ (.fzasset) の Inspector。
    void DrawBakedModelAssetInspector(EditorContext& ctx, const std::string& absPath);
    /// @brief .anim (アニメーションクリップ) の Inspector。
    void DrawAnimationAssetInspector(EditorContext& ctx, const std::string& absPath);
    /// @brief 原本の隣の .meta サイドカー (モデル・画像・音声のインポート設定) の Inspector。
    void DrawImportSettingsAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief 画像 (.png .jpg .jpeg .bmp .tga .dds .hdr .exr) の Inspector。
    void DrawTextureAssetInspector(EditorContext& ctx, const std::string& absPath, const std::string& ext, AssetInspectorState& inspectorState);
    /// @brief .mask (アバターマスク) の Inspector。
    void DrawAvatarMaskAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief .terrain (地形) の Inspector。
    void DrawTerrainAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief .fzdata (共有データアセット) の Inspector。
    void DrawDataAssetInspector(EditorContext& ctx, const std::string& absPath);
    /// @brief 音声ファイル (.wav .mp3 .ogg .flac) の Inspector。
    void DrawAudioClipAssetInspector(const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief .synth (シンセ定義) の Inspector。
    void DrawSynthAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief フォント (.ttf .ttc .otf) の Inspector。
    void DrawFontAssetInspector(EditorContext& ctx, const std::string& absPath, const std::string& ext);
    /// @brief .curve / .gradient の Inspector。
    void DrawCurveAssetInspector(const std::string& absPath, const std::string& ext, AssetInspectorState& inspectorState);
    /// @brief .physmat (共有物理マテリアル) の Inspector。編集は離したときに保存する。
    void DrawPhysicsMaterialAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState);
    /// @brief 速度場 (.fga と、速度場として焼いた .png) の Inspector。
    void DrawVelocityFieldAssetInspector(const std::string& absPath, const std::string& ext, AssetInspectorState& inspectorState);
    /// @}
};

} // namespace fbzz::editor
