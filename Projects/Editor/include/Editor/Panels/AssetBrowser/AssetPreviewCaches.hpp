/// @file    AssetPreviewCaches.hpp
/// @brief   Asset Browser のサムネイルが保持する、アセット種別ごとのプレビュー状態とキャッシュの束。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/Panels/AssetBrowser/AssetPreviewRetryPolicy.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::assetthumbnail {

struct ThumbnailBase {
    renderer::ResourceHandle<renderer::RenderTargetTag> thumbnailRT; ///< サムネイル画像を出力するレンダーターゲットのハンドル。
    bool thumbnailRendered = false; ///< 現在の資源に描画済みのサムネイル画像があるか。
    bool failed = false; ///< サムネイルの描画または入力の読み込みに失敗したか。
    bool pending = false; ///< サムネイルを作るための非同期ロードや描画が終わっていないか。
    bool unsupported = false; ///< このアセットのサムネイル表示が非対応か。
    uint32_t streamRevision = 0; ///< サムネイルが参照したストリーミング資源の変更番号。
    PreviewRetry retry; ///< 一時的な失敗の後に再描画を予約する状態。
};
struct TexturePreview {
    renderer::ResourceHandle<renderer::TextureTag> handle; ///< 画像プレビューに使う GPU テクスチャのハンドル。
    uint32_t width = 0; ///< 読み込んだ画像の幅 [px]。
    uint32_t height = 0; ///< 読み込んだ画像の高さ [px]。
    bool failed = false; ///< 画像データまたは GPU テクスチャを取得できなかったか。
    bool queued = false; ///< 画像読み込みを m_texLoadQueue に登録済みか。
    bool unsupported = false; ///< この画像形式をプレビューできないか。
    uint64_t ticket = 0; ///< 古い画像の非同期ロード結果を破棄するための要求番号。
    std::filesystem::file_time_type lastWriteTime{}; ///< このテクスチャを読み込んだ時点の原本の更新時刻。
    /// @note .ico のように ResourceManager のパスキャッシュを通らず、このパネルが
    /// @note Textures().Create で作った実体を持つ場合だけ true。破棄時に解放が要る。
    bool ownsTexture = false; ///< このパネルが作成し、キャッシュ失効時に自ら解放するテクスチャか。
    PreviewRetry retry; ///< 画像ロードが一時的に失敗した場合の再試行状態。
};
struct MaterialPreview : ThumbnailBase {
    asset::MaterialAssetAuthoring asset; ///< 描画プレビューに使っているマテリアルのオーサリングデータ。
    std::filesystem::file_time_type lastWriteTime{}; ///< マテリアルを読み込んだ時点の .mat の更新時刻。
    std::filesystem::file_time_type shaderLastWriteTime{}; ///< GPU キャッシュの構築時に控えたシェーダーの更新時刻。
    renderer::ResourceHandle<renderer::TextureTag> previewTexture; ///< テクスチャを代表画像として使う場合の描画ハンドル。
    std::string previewTexturePath; ///< 代表画像として使った実テクスチャのパス。
    uint32_t previewTextureWidth = 0; ///< 代表画像の幅 [px]。
    uint32_t previewTextureHeight = 0; ///< 代表画像の高さ [px]。
    /// @note シェーダー / Material CB / テクスチャは Inspector の Material Preview と同じ
    /// @note MaterialPreviewCore が組み立てる。ここは焼き直しの間だけ持つキャッシュ。
    matpreview::GpuData gpu; ///< サムネイルの焼き直しに使うシェーダー、定数バッファ、テクスチャ。
    bool loaded = false; ///< 現在の .mat のプレビュー用データを読み込めたか。
    /// @note Inspector が最後に通知した編集リビジョン (EditorContext::materialPreviewRevisions)。
    /// @note 0 = 未編集。ディスク由来のサムネイルと未保存編集の反映を区別するために持つ。
    uint64_t liveRevision = 0; ///< 編集中の未保存データから描画した場合のリビジョン。0 はディスク由来。
};
struct MeshPreview : ThumbnailBase {
    asset::AssetLease<asset::Model> lease; ///< サムネイルの生成に使うモデルアセットの寿命を保持する。
    asset::Model* model = nullptr; ///< lease が生存中にプレビューで使う、借用モデルのポインター。
    std::filesystem::file_time_type lastWriteTime{}; ///< このサムネイルを作ったときの元メッシュの更新時刻。
};
struct InstanceSetPreview : ThumbnailBase {
    std::filesystem::file_time_type lastWriteTime{}; ///< このサムネイルを作ったときの InstanceSet の更新時刻。
};
struct PrefabPreview : ThumbnailBase {
    asset::AssetLease<asset::Model> lease; ///< Prefab の表示に選んだモデルを保持するアセットリース。
    asset::Model* model = nullptr; ///< lease が維持する、サムネイル描画用の借用モデル。
    std::string   meshPath; ///< Prefab 内からサムネイル用に解決したメッシュパス。
    std::filesystem::file_time_type lastWriteTime{}; ///< 表示用メッシュを調べたときの .prefab の更新時刻。
    bool parsed = false; ///< 現在の Prefab を解析済みか。
    bool hasMesh = false; ///< Prefab 内にサムネイルへ使えるメッシュが見つかったか。
};
/// @note .vfx: 主役エミッターの .mat から素材テクスチャ 1 枚を引いて「何の絵か」を出す。
/// @note 粒子は時間と GPU パスの産物で 1 枚絵にはならないため焼かない。素材が分かるだけでも
/// @note 拡張子アイコンより一覧性が上がる、という割り切り。中身を確かめる導線は Inspector の
/// @note «Open in Prefab Mode» が持つ。
struct VfxPreview {
    bool failed = false; ///< VFX の代表画像を解決する処理に失敗したか。
    std::filesystem::file_time_type lastWriteTime{}; ///< 代表画像を解決したときの .vfx の更新時刻。
    std::string texturePath; ///< VFX の代表画像に使うテクスチャの実ファイルパス。
    bool parsed = false; ///< 現在の .vfx を解析済みか。
    bool hasTexture = false; ///< 代表画像に使えるテクスチャが解決できたか。
};
struct CurveAssetPreview {
    asset::ParticleCurveAsset asset; ///< 縮小表示するカーブの読み込み済みデータ。
    std::filesystem::file_time_type lastWriteTime{}; ///< カーブを読み込んだときのアセットの更新時刻。
    bool parsed = false; ///< 現在のカーブアセットを読み込み済みか。
    bool valid = false; ///< 縮小表示できるカーブのデータを取得できたか。
};
struct TerrainPreview {
    MaterialPreview mat; ///< Terrain の代表マテリアルのプレビュー状態。
    std::filesystem::file_time_type lastWriteTime{}; ///< Terrain の代表マテリアルを調べたときのアセットの更新時刻。
    bool parsed = false; ///< 現在の Terrain アセットを解析済みか。
    bool hasMaterial = false; ///< Terrain の表示に使えるマテリアルが見つかったか。
};
struct ModelAssetPreview : ThumbnailBase {
    asset::AssetLease<asset::ModelAsset> lease; ///< サムネイルの準備と描画中に元の ModelAsset の寿命を維持する。
    asset::AssetHandle<asset::ModelAsset> handle; ///< ストリーミング済みの ModelAsset を参照するためのハンドル。
    std::filesystem::file_time_type lastWriteTime{}; ///< ModelAsset のサムネイルを作ったときのファイルの更新時刻。
    std::vector<MaterialPreview> slotMaterials; ///< ModelAsset の materialSlotIndex を添字とするマテリアルごとのプレビュー状態。
    bool materialsLoaded = false; ///< 各マテリアルスロットのプレビュー入力を取得済みか。
};
struct TexDescPreview {
    asset::AssetLease<asset::TextureAsset> lease; ///< プレビュー表示中に TextureAsset の読み込みを保持する。
    asset::AssetHandle<asset::TextureAsset> handle; ///< ストリーミング対象の TextureAsset を参照するためのハンドル。
    bool pending = false; ///< TextureAsset のストリーミング結果がまだ届いていないか。
    bool unsupported = false; ///< この TextureAsset の表示形式に非対応か。
    uint32_t streamRevision = 0; ///< 現在のプレビューが参照した TextureAsset のストリーミング版。
    uint32_t width  = 0; ///< TextureAsset のプレビュー対象画像の幅 [px]。
    uint32_t height = 0; ///< TextureAsset のプレビュー対象画像の高さ [px]。
    std::filesystem::file_time_type lastWriteTime{}; ///< プレビュー開始時に控えた TextureAsset 記述ファイルの更新時刻。
    bool failed = false; ///< TextureAsset の読み込みまたは用意に失敗したか。
    PreviewRetry retry; ///< TextureAsset の読み込みを再試行する状態。
};
/// @note 画像の .meta から Sprite 切り抜き情報を保持し、グリッド描画中の再解析を避ける。
struct SpritePreview {
    asset::TextureImportSettings settings; ///< スプライトの切り抜き矩形等を取得したテクスチャのインポート設定。
    std::filesystem::file_time_type lastWriteTime{}; ///< スプライト設定を読み込んだときの元画像の .meta の更新時刻。
    bool loaded = false; ///< 現在の .meta からプレビュー設定を読み込めたか。
};

/// @brief アセットパスをキーにした、種別ごとのプレビュー状態の束。
/// @note AssetBrowser のファイルアイコン内 Preview 状態。専用 Preview ペインを持たず、
/// @note グリッドの視線移動だけで Texture / Material を確認できるようにする。
/// @note 寿命と GPU 資源の解放は AssetThumbnailService が持つ。種別ごとの描画は各 Paint 関数が読み書きする。
struct AssetPreviewCaches {
    std::unordered_map<std::string, TexturePreview>       textures; ///< 画像原本のパスごとのテクスチャ読み込み状態と表示用ハンドル。
    std::deque<std::string>                               textureLoadQueue; ///< プレビューテクスチャの読み込みを順番に行う保留パス。
    std::unordered_map<std::string, MaterialPreview>      materials; ///< マテリアルパスごとのサムネイル資源とキャッシュ。
    std::unordered_map<std::string, MeshPreview>          meshes; ///< メッシュパスごとのサムネイル資源とモデル借用情報。
    std::unordered_map<std::string, InstanceSetPreview>   instanceSets; ///< InstanceSet パスごとのレンダー済みサムネイル資源。
    std::unordered_map<std::string, PrefabPreview>        prefabs; ///< Prefab パスごとの表示用メッシュとサムネイル資源。
    std::unordered_map<std::string, VfxPreview>           vfxs; ///< VFX パスごとに代表テクスチャを解決した結果。
    std::unordered_map<std::string, CurveAssetPreview>    curves; ///< カーブアセットパスごとの解析済みデータ。
    std::unordered_map<std::string, TerrainPreview>       terrains; ///< Terrain パスごとの代表マテリアルの解析結果。
    std::unordered_map<std::string, ModelAssetPreview>    models; ///< モデルアセットパスごとのサムネイルと各マテリアルスロットの状態。
    std::unordered_map<std::string, TexDescPreview>       textureDescriptors; ///< テクスチャ記述アセットのパスごとのロード状態と表示寸法。
    std::unordered_map<std::string, SpritePreview>        sprites; ///< スプライト原本のパスごとの切り出し設定キャッシュ。
};

} // namespace fbzz::editor::assetthumbnail
