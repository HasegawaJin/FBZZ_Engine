/// @file    AssetBrowserPanel.hpp
/// @brief   フォルダツリーとグリッド / 一覧でプロジェクトのアセットを閲覧・操作するアセットブラウザ。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Editor/Asset/Storage/AssetFileWatcher.hpp>
#include <Editor/Asset/Browser/AssetBrowserFolders.hpp>
#include <Editor/Asset/Browser/AssetQueryCache.hpp>
#include <Editor/Asset/Browser/AssetTypeFilter.hpp>
#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <Editor/Import/Queue/AssetImportQueue.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/Panels/AssetBrowser/AssetBrowserThumbnail.hpp>
#include <Editor/Panels/AssetBrowser/AssetThumbnailService.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceOwnerBinding.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <span>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <vector>
#include <array>
#include <imgui.h>
#include <Core/Util/DirectoryUtil.hpp>

namespace fbzz::renderer {
class ResourceManager;
class IImGuiRenderer;
}

namespace fbzz::editor::assetrefs { class Scan; }

namespace fbzz::editor {

/// @brief Model Import Settings で保存・適用できる名前付きインポート設定。
struct ImportPreset {
    std::string      name;    ///< プリセット名。.import_presets 配下のファイル名になる。
    FbxImportOptions options; ///< プリセットが持つ FBX インポート設定。
};

/// @brief フォルダツリーとグリッド / 一覧でアセットを閲覧・操作するパネル。
/// @note サムネイルと種別アイコンのテクスチャの寿命は AssetThumbnailService が持つ。パネルは一覧の描画と入力だけを行う。
class AssetBrowserPanel : public IPanel {
public:
    /// @brief 同時に開ける Asset Browser の枚数。2 枚目以降は既定で非表示。
    /// @note パネルは起動時に全数を作って常駐させるため、数だけ ImGui ウィンドウとファイル監視の器が増える。
    /// @note 実用上 4 枚あれば足りる。
    static constexpr std::size_t kMaxInstances = 4;

    /// @brief 指定のルートを開く Asset Browser を作る。
    /// @param[in] rootPath 閲覧のルートディレクトリの絶対パス。
    /// @param[in] instanceIndex 同時に開ける Asset Browser の何枚目か (0 が既定の 1 枚目)。ウィンドウ名と、EditorSettings 側のパネル状態の添字を決める。
    explicit AssetBrowserPanel(const std::string& rootPath, std::size_t instanceIndex = 0);
    ~AssetBrowserPanel() override;
    const char* GetWindowName() const override { return m_windowName.c_str(); }
    HotkeyScope GetHotkeyScope() const override { return HotkeyScope::AssetBrowser; }
    /// @brief 1 枚目だけを既定で表示する。2 枚目以降は View > Panels から出す。
    bool GetDefaultVisibility() const override { return m_instanceIndex == 0; }
    void OnInit(EditorContext& ctx) override;
    void OnRegisterOperators(OperatorRegistry& registry) override;
    void OnShutdown() override;
    void OnLoadSettings(const EditorSettings& settings) override;
    void OnSaveSettings(EditorSettings& settings) const override;
    /// @brief 閲覧のルートディレクトリを切り替え、一覧を読み直す。
    /// @param[in] rootPath 新しいルートの絶対パス。
    void SetRootPath(const std::string& rootPath);

private:
    struct Entry {
        std::string path; ///< 一覧項目を識別するパス。仮想サブアセットでは対応する仮想パス。
        std::string name; ///< グリッドと一覧に表示する項目名。
        std::string ext; ///< ファイル種別の判定に使う拡張子。
        bool        isDir     = false; ///< フォルダーの一覧項目か。
        bool        isMount   = false; ///< Assets 外のフォルダーに対応する仮想マウント行か。
        bool        isSubAsset = false; ///< 展開した原本に属するサブアセットの行か。
        bool        isPackageAsset = false; ///< 外側の一覧で一つのパッケージとして扱うアセットか。
        bool        hasSubAssets = false; ///< この一覧項目の下に従属アセットを展開できるか。
        bool        isSpriteSubAsset = false; ///< テクスチャから切り出された個別スプライトを表すか。
        std::string sourceAssetPath; ///< 展開されたサブエントリーの親となる原本アセットのパス。
        bool        isInstanceSet = false; ///< 一覧項目が InstanceSet アセットを表すか。
        uint32_t    spriteIndex = 0; ///< 元テクスチャのスプライト定義配列で、この行が表示する添字。
    };

    /// @note 展開した親アセットとそのサブアセットを 1 本の帯で繋ぐための隣接情報。
    /// @note グリッドは折り返すため「親 → 子 → 子 …」を 1 つの矩形では描けない。タイルごとに帯を描き、
    /// @note 同じ行で隣接する帯をセル間の中点で接合することで途切れのない 1 本に見せる
    /// @note (半透明色なので重複させると継ぎ目が濃くなる)。
    struct SubAssetBand {
        bool  active    = false; ///< このセルにサブアセットのグループ背景を描くか。
        bool  isParent  = false; ///< このセルがグループの親アセットの表示位置か。
        bool  joinLeft  = false; ///< 左のセルまでサブアセットの同じ背景を連結するか。
        bool  joinRight = false; ///< 右のセルまでサブアセットの同じ背景を連結するか。
        bool  wrapLeft  = false; ///< 左の端で、前の行から続くグループ背景として描くか。
        bool  wrapRight = false; ///< 右の端から、次の行に続くグループ背景として描くか。
        float bleed     = 0.0f; ///< 隣のセルと帯背景をつなぐための張り出し幅 [px]。

        /// @brief 左端を角丸で閉じない = 左へ帯が続いている、という意味。
        [[nodiscard]] bool OpenLeft()  const { return joinLeft  || wrapLeft; }
        /// @brief 右端を角丸で閉じない = 右へ帯が続いている、という意味。
        [[nodiscard]] bool OpenRight() const { return joinRight || wrapRight; }
    };

    void OnRenderContent(EditorContext& ctx) override;
    /// @brief インポートキューを処理する。OnRenderContent に依存せず、ウィンドウが collapsed / 非表示でも毎フレーム呼ばれる。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void OnBeforeBegin(EditorContext& ctx) override;
    /// @brief 現在のディレクトリを走査し直して一覧 (m_entries) を作り直す。
    void RefreshDirectory();
    /// @brief 左のフォルダツリーと、それを囲むナビゲーション領域を描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawFolderNavigator(EditorContext& ctx);
    /// @brief ツリーと内容領域の間の分割バーを描き、ドラッグで m_treeWidth を変える。
    /// @param[in] width 現在のツリー幅 [px]。
    /// @param[in] limit ツリー幅の上限として使える領域幅 [px]。
    /// @param[in] height 分割バーの高さ [px]。
    void DrawTreeSplitter(float width, float limit, float height);
    /// @brief フォルダアイコン付きのツリーノードを 1 つ描く。
    /// @param[in] id ImGui のノード ID。
    /// @param[in] name 表示するフォルダ名。
    /// @param[in] flags ImGui のツリーノードフラグ。
    /// @return ノードが開いていれば true。
    static bool DrawFolderNode(const char* id, const char* name, ImGuiTreeNodeFlags flags);
    /// @brief dirPath 配下のフォルダを再帰的にツリーとして描く。
    /// @param[in] dirPath 描画するディレクトリの絶対パス。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawFolderTree(const std::string& dirPath, EditorContext& ctx);
    /// @brief 左ツリーのファイル 1 行 (m_treeShowFiles が有効なときだけ描かれる葉) を描く。
    /// @param[in] e 描画する項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawTreeFileRow(const Entry& e, EditorContext& ctx);
    /// @brief グリッド表示の項目 1 つを描く。
    /// @param[in] e 描画する項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] band 項目が属するサブアセット帯の情報。
    void DrawEntry(const Entry& e, EditorContext& ctx, const SubAssetBand& band);
    /// @brief 指定ディレクトリへアセットを新規作成するメニューを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] directory 作成先ディレクトリの絶対パス。
    void DrawCreateMenu(EditorContext& ctx, const std::string& directory);
    /// @brief 指定ディレクトリを宛先とする「Create Here」と「Paste Here」のメニューを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] directory 宛先ディレクトリの絶対パス。
    void DrawFolderDestinationMenu(EditorContext& ctx, const std::string& directory);
    /// @brief アセットの場所を使うメニュー (Reveal in Explorer と Copy Path) を描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] path 対象アセットの絶対パス。
    void DrawAssetLocationMenu(EditorContext& ctx, const std::string& path);
    /// @brief プロジェクトの設定からマウント一覧 (パッケージなどの追加ルート) を更新する。
    /// @param[in] ctx パネルと操作が共有する Editor 状態。
    void UpdateMounts(const EditorContext& ctx);

    /// @brief 現在のディレクトリを、ルートを "Assets" とした表示用パスで返す。
    [[nodiscard]] std::string DisplayPath() const;
    /// @brief 現在のディレクトリの親を返す。ルートとマウントのルートの親はルートとする。
    [[nodiscard]] std::string ParentPath() const;
    /// @brief path がマウントしたルートそのものかを返す。
    /// @param[in] path 判定するパス。
    [[nodiscard]] bool        IsMountedRoot(const std::string& path) const;
    /// @brief path がルートまたはマウント配下のパスかを返す。
    /// @param[in] path 判定するパス。
    [[nodiscard]] bool        IsRootOrMountedPath(const std::string& path) const;
    /// @brief 一覧に表示する項目かを返す。ユーザーが直接編集・選択するアセットだけを表示する。
    /// @param[in] path 項目の絶対パス。
    /// @param[in] name 項目名。
    /// @param[in] isDir フォルダーなら true。
    /// @note コード生成物やインポート中間データを隠し、誤編集と一覧のノイズを防ぐ。
    [[nodiscard]] static bool ShouldDisplayEntry(
        const std::string& path, const std::string& name, bool isDir);

    /// @brief 項目の種別に応じた表示色を返す。
    /// @param[in] e 対象の項目。
    static ImVec4      EntryColor(const Entry& e);
    /// @brief 項目の種別を表す短い表示ラベルを返す。
    /// @param[in] e 対象の項目。
    static const char* EntryLabel(const Entry& e);
    /// @brief フォルダの色分けを反映した表示色を返す。フォルダに色が設定されていなければ EntryColor と同じ。
    /// @param[in] e 対象の項目。
    /// @param[in] ctx ユーザーが設定した色表を持つ Editor 状態。
    /// @note EntryColor は static で色表 (ctx) を引けないため分けている。
    [[nodiscard]] ImVec4 ResolveEntryColor(const Entry& e, const EditorContext& ctx) const;
    /// @brief ユーザーが設定したフォルダ色を引く。
    /// @param[in] ctx ユーザーが設定した色表を持つ Editor 状態。
    /// @param[in] folderPath 対象フォルダの絶対パス。
    /// @param[out] outColor 設定されていた色。未設定なら変更しない。
    /// @return 色が設定されていれば true。
    [[nodiscard]] static bool TryGetFolderColor(const EditorContext& ctx,
                                                const std::string& folderPath,
                                                ImVec4& outColor);
    /// @brief 右クリックメニューの "Set Color" (プリセット / 最近使った色 / カスタム / Reset) を描く。
    /// @param[in] folderPath 対象フォルダの絶対パス。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawFolderColorMenu(const std::string& folderPath, EditorContext& ctx);
    /// @note Custom ピッカーの作業色と、それがどのフォルダのものか。
    /// @note 別のフォルダでメニューを開いたときに前の編集値が残ると、関係のない色から編集を始めることになる。
    /// @note ピッカーを開くたびに現在色で初期化する。
    std::string m_folderColorPickerPath; ///< 開いているフォルダー色ピッカーの対象となる絶対パス。
    ImVec4      m_folderColorPickerValue{ 0.5f, 0.5f, 0.5f, 1.0f }; ///< ピッカーを開いた時点のフォルダー色を元に編集している RGBA 値。
    bool        m_folderColorApplyRecursive = false; ///< 次に選ぶ色を配下のフォルダにも適用するか。
    /// @brief 項目の種別アイコンを指定位置へ描く。
    /// @param[in] origin 描画する矩形の左上 (スクリーン座標)。
    /// @param[in] sz 矩形の一辺 [px]。
    /// @param[in] e 描画する項目。
    /// @param[in] hovered マウスが乗っていれば true。
    /// @param[in] colorOverride 非 null なら EntryColor の代わりにその色で描く (フォルダの色分け用)。
    void               DrawFileIconAt(ImVec2 origin, float sz, const Entry& e, bool hovered = false,
                                      const ImVec4* colorOverride = nullptr);
    /// @brief アセットのサムネイルまたは種別アイコンを指定位置へ描く。
    /// @param[in] origin 描画する矩形の左上 (スクリーン座標)。
    /// @param[in] sz 矩形の一辺 [px]。
    /// @param[in] e 描画する項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] hovered マウスが乗っていれば true。
    void               DrawAssetPreviewIconAt(ImVec2 origin, float sz, const Entry& e, EditorContext& ctx, bool hovered);
    /// @brief 原本の種別アイコン (フォルダー・スクリプト・シーンなど) を描く。
    /// @param[in] origin 描画する矩形の左上 (スクリーン座標)。
    /// @param[in] size 矩形の一辺 [px]。
    /// @param[in] entry 描画する項目。
    /// @param[in] folderTint フォルダーに掛ける色。nullptr なら既定色。
    /// @return 描けたら true。
    bool               DrawOriginalTypeIcon(ImVec2 origin, float size, const Entry& entry, const ImVec4* folderTint = nullptr);
    AssetThumbnailService m_thumbnails; ///< サムネイルの生成・キャッシュ・GPU 資源の寿命。パネルは描画と入力だけを持つ。
    /// @brief ファイル監視がイベントを取りこぼした後、一覧・プレビュー・索引を丸ごと作り直す。
    /// @note 個々のイベントに追従する仕組みは、そのイベント自体が失われると空振りする。再起動せずに復旧するための経路。
    void               ResyncAfterWatcherOverflow();

    /// @brief 展開した FBX の中身 (サブアセット) を描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawFbxContents(EditorContext& ctx);
    /// @brief 現在のディレクトリの階層をパンくずリストとして描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawBreadcrumb(EditorContext& ctx);
    /// @brief 未保存の変更がある場合の保存確認ダイアログを描く。
    void DrawSaveModifiedDialog();
    /// @brief フォルダツリーのキャッシュのうち dirPath の分を失効させる。
    /// @param[in] dirPath 失効させるディレクトリの絶対パス。
    void InvalidateTreeCache(const std::string& dirPath);
    /// @brief 一覧 (リスト) 表示を描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] filter 検索語。
    void DrawListView(EditorContext& ctx, const std::string& filter);
    /// @brief 表示順と stat キャッシュを失効させる。一覧の更新・ファイル通知でのみ呼ぶ。
    void InvalidateListCache();
    struct ListMetadata {
        uintmax_t size = 0; ///< ファイルのサイズ [bytes]。取得できたかは sizeAvailable で確認する。
        long long modified = 0; ///< 行を更新時刻順に並べるためのファイル更新時刻。
        bool sizeAvailable = false; ///< サイズを表示・比較できるファイル情報を取得できたか。
        std::string modifiedLabel; ///< 更新時刻を一覧へ表示するために整形した文字列。
    };
    /// @brief 項目のサイズと更新時刻をキャッシュ経由で返す。
    /// @param[in] entry 対象の項目。
    const ListMetadata& ListMetadataFor(const Entry& entry);
    std::unordered_map<std::string, ListMetadata> m_listMetadata; ///< 一覧行に表示するサイズと更新時刻をファイルパスごとに保持する。
    std::vector<size_t> m_listIndices; ///< 現在の表示対象エントリー列を絞り込み、ソートした後の添字列。
    std::string m_listFilter; ///< m_listIndices を作ったときに使った検索語。
    uint32_t m_listTypeFilter = 0; ///< m_listIndices を作ったときに使った種別フィルターのビットマスク。
    bool m_listGlobalSearch = false; ///< m_listIndices が全体検索の結果を指しているか。
    bool m_listCacheDirty = true; ///< 表示対象か並べ方が変わり、一覧の添字を作り直す必要があるか。
    int m_listSortColumn = -1; ///< 一覧を並べ替える列。未選択なら -1。
    bool m_listSortAscending = true; ///< 一覧のソート順を昇順にするか。
    uint64_t m_listMetadataGeneration = 0; ///< このパネルの stat キャッシュへ最後に反映した共有世代番号。

    /// @brief DrawEntry から分けた、項目の種別バッジなどの重ね描き。
    /// @param[in] dl 描画先のドローリスト。
    /// @param[in] origin 項目の矩形の左上 (スクリーン座標)。
    /// @param[in] sz 矩形の一辺 [px]。
    /// @param[in] e 対象の項目。
    void DrawEntryBadges(ImDrawList* dl, ImVec2 origin, float sz, const Entry& e);
    /// @brief 項目の右クリックメニューを描く。
    /// @param[in] e 対象の項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] allowBatch true なら複数選択に対する操作も出す。
    void DrawEntryContextMenu(const Entry& e, EditorContext& ctx, bool allowBatch = true);
    /// @brief フォルダの右クリックメニューに固有の項目を描く。
    /// @param[in] folder 対象のフォルダ項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawFolderContextItems(const Entry& folder, EditorContext& ctx);
    /// @brief 名前変更・複製・削除などアセットの編集メニュー項目を描く。
    /// @param[in] e 対象の項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] canModify false なら編集系の項目を無効にする。
    void DrawAssetEditItems(const Entry& e, EditorContext& ctx, bool canModify);
    /// @brief ゴミ箱へ移動するメニュー項目を描き、選ばれたら確認ダイアログを開く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] paths 移動するアセットの絶対パス。
    /// @param[in] enabled false ならメニュー項目を無効にする。
    void DrawAssetTrashItem(EditorContext& ctx, std::vector<std::string> paths, bool enabled = true);
    /// @brief 指定フォルダへ移動し、検索を解除して一覧を読み直す。
    /// @param[in] path 開くフォルダの絶対パス。
    void OpenMenuFolder(const std::string& path);
    /// @brief アセットの親フォルダへ移動し、そのアセットのインラインリネームを始める。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] path 対象アセットの絶対パス。
    void RenameMenuAsset(EditorContext& ctx, const std::string& path);
    /// @brief アセットを編集 (名前変更・移動・削除) できるパスかを返す。
    /// @param[in] path 対象の絶対パス。
    /// @return ルート・マウントのルート・パッケージ・Library/Baked 配下・存在しないパスは false。
    [[nodiscard]] bool CanModifyAssetPath(const std::string& path) const;
    /// @note 一覧やお気に入りを更新する操作は、現在の描画で参照している行をすべて使い終えてから行う。
    std::function<void()> m_pendingMenuAction; ///< 現在の行の描画終了後に実行する、一覧やお気に入りを変更する操作。
    /// @brief リネーム中の項目の入力欄を描く。
    /// @param[in] e 対象の項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawEntryRenameLabel(const Entry& e, EditorContext& ctx);
    /// @brief path のインラインリネームを始める。作成直後やショートカット操作から、同じリネーム状態へ入るための共通入口。
    /// @param[in] path 対象アセットの絶対パス。
    /// @param[in] ctx Editor 状態。nullptr でも呼べる。
    void BeginRenameForPath(const std::string& path, EditorContext* ctx = nullptr);
    /// @brief 項目のクリックによる選択を処理する。
    /// @param[in] e 対象の項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] hov マウスが項目の上にあれば true。
    void HandleEntryClick(const Entry& e, EditorContext& ctx, bool hov);
    /// @brief 項目のダブルクリックによる展開や起動を処理する。
    /// @param[in] e 対象の項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] hov マウスが項目の上にあれば true。
    void HandleEntryDoubleClick(const Entry& e, EditorContext& ctx, bool hov);

    /// @brief request::RevealAsset (Inspector 等の参照欄クリック) を処理する。対象フォルダへ移動し、そのアセットを選択して Ping ハイライトを開始する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @note FBX の従属アセット (Foo/materials/*.mat 等) は親 FBX を展開してから選択する。
    void HandleRevealRequest(EditorContext& ctx);
    /// @brief 項目が種別フィルター (m_typeFilterMask) を通るかを返す。
    /// @param[in] e 判定する項目。
    [[nodiscard]] bool PassesTypeFilter(const Entry& e) const;
    /// @brief 選択中のアセットを Terrain のペイント素材へ割り当てる操作を描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawTerrainPaintAction(EditorContext& ctx);
    std::string m_terrainPaintStatus; ///< Terrain に素材を割り当てた操作について表示する結果や失敗理由。
    /// @brief パスの選択状態を反転する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] path 対象の絶対パス。
    void ToggleEntrySelection(EditorContext& ctx, const std::string& path);

    /// @name Ctrl+C / Ctrl+V (複数選択対応のアセットコピー&ペースト)
    /// @{
    /// @brief Ctrl+C / Ctrl+V を受け、選択群を「コピーして別フォルダへ貼り付け」る。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @note "Copy Path"/"Duplicate" はパス文字列のコピーやその場の複製に限られるため、この操作はここで受ける。
    void HandleClipboardShortcuts(EditorContext& ctx);
    /// @brief 選択中のアセットのパスを m_clipboardPaths へ控える。
    void CopySelectionToClipboard();
    /// @brief m_clipboardPaths のアセットを destination へコピーする。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] destination 貼り付け先ディレクトリの絶対パス。
    void PasteClipboardAssets(EditorContext& ctx, const std::string& destination);
    /// @brief path を destination へ貼り付けられるかを返す。
    /// @param[in] path コピー元の絶対パス。
    /// @param[in] destination 貼り付け先ディレクトリの絶対パス。
    [[nodiscard]] bool CanPasteClipboardPath(const std::string& path, const std::string& destination) const;
    std::vector<std::string> m_clipboardPaths; ///< Ctrl+C でコピー対象として控えた絶対パス。次のコピーまで有効。

    /// @brief FBX または Sprite Texture の従属アセットを列挙して、展開時のグリッドに挿入する行を返す。
    /// @param[in] sourceAssetPath 原本アセットのパス。
    std::vector<Entry> GetAssetSubEntries(const std::string& sourceAssetPath);
    /// @}

    /// @name 生成物の取り出し (Library/Baked 配下から Assets へ複製)
    /// @{
    /// @brief Library/Baked 配下のパスかを返す。取り出し対象かどうかは拡張子ではなく場所で決まる。
    /// @param[in] absPath 判定する絶対パス。
    /// @note Extract メニューとコピー&ペーストの両方がこの 1 つの判定を共有する。
    [[nodiscard]] static bool IsBakedLibraryPath(const std::string& absPath);
    /// @brief Library/Baked に隔離された実ファイルのサブアセットかを返す。仮想サブアセット (Sprite / ::mesh::) と、既に Assets に居るものは対象外。
    /// @param[in] e 判定する項目。
    [[nodiscard]] static bool IsExtractableSubAsset(const Entry& e);
    /// @brief サブアセットを Assets 側へ複製する。元ファイルと参照は変更しない。
    /// @param[in] e 取り出す項目。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @return 作成された絶対パス。失敗時は空。
    [[nodiscard]] std::string ExtractSubAsset(const Entry& e, EditorContext& ctx) const;

    /// @}
    /// @name エクスプローラーからの外部ファイル D&D 取り込み
    /// @{
    /// @note ドロップ位置のフォルダへ入れるには、フォルダの矩形が分かる描画フェーズで当たり判定する
    /// @note 必要があるため、コピーは即時ではなく OnRenderContent 末尾へ遅延する。
    struct ExternalDrop {
        std::vector<std::string> files; ///< OS から取り込む外部ファイルの絶対パス。
        ImVec2                   point{ 0.0f, 0.0f }; ///< ドロップを確定したクライアント座標。
        std::string              targetDir; ///< 描画中にヒットした取り込み先フォルダー。空なら現在表示中のフォルダー。
        bool                     active = false; ///< 描画中の当たり判定を待つドロップがあるか。
        bool                     hit    = false; ///< 最初にヒットしたフォルダーを採用済みか。
    };
    ExternalDrop m_externalDrop; ///< OS から受け付け、描画中に対象フォルダーを決める外部ファイルドロップ。

    /// @note ASSET_PATH の移動は一覧の描画が終わってから実行する。
    /// @note DrawEntry が参照している m_entries を移動直後に RefreshDirectory で差し替えると、
    /// @note 同じフレームの参照が無効化され、選択や表示が不定になる。
    struct PendingAssetMove {
        std::vector<std::string> sourcePaths; ///< コピーではなく移動するアセットの元パス。
        std::string              targetDir; ///< 移動先のディレクトリパス。
        bool active = false; ///< 描画完了後に確定するアセット移動が保留中か。
    };
    PendingAssetMove m_pendingAssetMove; ///< すべての行を描画した後に実行する Asset Browser 内の移動要求。

    bool   m_extDragActive = false; ///< ドラッグ中 (ドロップ確定前) のライブハイライト状態。OnBeforeBegin で ctx から取り込む。
    ImVec2 m_extDragPoint{ 0.0f, 0.0f }; ///< OS からドラッグ中のカーソルのクライアント座標。

    /// @brief ctx.droppedExternalFiles を受理し、遅延解決用の m_externalDrop へ移す。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void AcceptExternalDrop(EditorContext& ctx);
    /// @brief 描画済みフォルダアイテムの矩形にドロップ位置が入るか判定し、入れば取り込み先に採用する。
    /// @param[in] folderAbs フォルダの絶対パス。
    /// @param[in] mn 矩形の左上 (スクリーン座標)。
    /// @param[in] mx 矩形の右下 (スクリーン座標)。
    void ConsiderExternalDropTarget(const std::string& folderAbs, const ImVec2& mn, const ImVec2& mx);
    /// @brief 解決済み (無ければ現在フォルダ) の取り込み先へ実際にコピーし、m_externalDrop をクリアする。
    void FinalizeExternalDrop();
    /// @brief 描画中に受け付けた AssetBrowser 内移動を、全アイテム描画後に確定するよう予約する。
    /// @param[in] payloadPath ASSET_PATH の中身。複数選択ドラッグなら運んでいる全件を移す。
    /// @param[in] targetDir 移動先のディレクトリパス。
    void QueueAssetMove(const std::string& payloadPath, const std::string& targetDir);
    /// @brief e のドラッグ元として ASSET_PATH を出す。e が選択に含まれていれば選択全体を運ぶ。
    /// @pre BeginDragDropSource() が true を返した内側で呼ぶ。
    void PublishAssetDrag(const Entry& e, EditorContext& ctx);
    /// @brief 全項目の描画後に、保留中のアセット移動を確定する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void FinalizePendingAssetMove(EditorContext& ctx);
    /// @brief sources を destDirUtf8 へコピーする共通処理。同名は採番し、Assets 配下の自己コピーは除外する。
    /// @param[in] sources コピー元の絶対パス。
    /// @param[in] destDirUtf8 コピー先ディレクトリの絶対パス (UTF-8)。
    void CopyExternalFilesInto(const std::vector<std::string>& sources, const std::string& destDirUtf8);
    /// @}

    /// @name Type フィルタ (種別は AssetTypeFilter)
    /// @{
    /// @note bit N (N >= 1) = AssetTypeFilter N が有効。0 なら絞り込みなし。
    uint32_t m_typeFilterMask = 0; ///< 表示対象に含めるアセット種別のビット集合。0 なら絞り込みなし。

    /// @brief 指定の種別が種別フィルターで有効かを返す。
    /// @param[in] type 判定する種別。
    [[nodiscard]] bool IsTypeFilterActive(AssetTypeFilter type) const {
        return (m_typeFilterMask & (1u << static_cast<int>(type))) != 0;
    }
    /// @brief 指定の種別の有効・無効を切り替える。
    /// @param[in] type 切り替える種別。
    void ToggleTypeFilter(AssetTypeFilter type) {
        m_typeFilterMask ^= (1u << static_cast<int>(type));
    }
    /// @brief 有効な種別 1 つ 1 つを、その種別の色のピルとして並べるフィルターバーを描く。何も有効でなければ 1 行ぶんも占有しない。
    void DrawFilterChips();
    /// @brief Filters ボタンのドロップダウン (色付きチェックリスト) を描く。
    void DrawFilterMenu();
    /// @}

    /// @name ソート方法
    /// @{
    /// @brief 一覧の並べ方。
    enum class SortMode { NameAsc=0, NameDesc, Type, Modified };
    SortMode m_sortMode = SortMode::NameAsc; ///< このパネルの一覧の並べ方。パネルインスタンスごとに復元する。
    /// @}

    /// @name 表示モード
    /// @{
    /// @brief 項目の表示形式。
    enum class ViewMode { Grid = 0, List };
    ViewMode m_viewMode = ViewMode::Grid; ///< グリッドと詳細一覧のどちらを表示するか。パネルインスタンスごとに復元する。
    /// @}

    /// @name Save Modified ダイアログ状態
    /// @{
    bool m_showSaveModifiedDialog = false; ///< 変更済みアセットをまとめて保存するダイアログを表示するか。
    std::vector<std::string> m_saveModifiedExcluded; ///< 「変更を保存」ダイアログで今回の保存から外したアセットパス。
    int m_saveModifiedFailures = 0; ///< 直近の一括保存で書き出しに失敗した件数。
    /// @}

    /// @name パネルの識別と表示対象
    /// @{
    /// @note このパネルが何枚目か。ウィンドウ名と保存先スロットを決めるだけで、
    /// @note 中身の挙動は 1 枚目と完全に同じ。
    std::size_t           m_instanceIndex = 0; ///< 各 Asset Browser の設定を EditorSettings の配列から引く添字。0 はインポート処理も担当する。
    std::string           m_windowName; ///< ImGui のパネル識別と表示に使う、インスタンスごとのウィンドウ名。
    /// @brief ファイル監視・インポート・未変換ファイルの走査を担当する 1 枚目かを返す。
    [[nodiscard]] bool    IsAssetPipelineOwner() const { return m_instanceIndex == 0; }
    uint64_t              m_appliedRefreshGeneration = 0; ///< 最後に反映した ctx.assetBrowserRefreshGeneration。

    std::string           m_rootPath; ///< このパネルで開くプロジェクトの Assets ルートパス。
    std::string           m_currentPath; ///< 現在このパネルで表示しているフォルダーの絶対パス。
    std::string           m_pendingNavigate; ///< 描画ループが現在の行を使い終えた後に移動するフォルダー。
    std::vector<AssetMount> m_mounts; ///< Assets 外からツリー上に取り込む、現在のマウントの一覧。
    std::vector<Entry>    m_entries; ///< 現在のフォルダーの一覧と、展開したサブアセットの表示行。
    std::array<char, 256> m_searchBuf = {}; ///< このパネルの検索欄が編集中の文字列バッファ。
    /// @}

    /// @name Reveal / Ping (参照欄からの「このアセットを見せろ」要求)
    /// @{
    /// @note 次に描くフレームで表示範囲へスクロールさせる対象 (絶対パス)。
    /// @note ImGui の SetScrollY はフレーム末尾で反映されるため、グリッドは要求フレームでは旧スクロール
    /// @note 位置のまま描かれる。行位置だけ先に決めておき、スクロールは 1 フレーム遅らせる。
    std::string m_scrollToPath; ///< 次の描画で表示範囲までスクロールするアセットの絶対パス。
    std::string m_pingPath; ///< Ping ハイライトの対象アセットの絶対パス。一定時間だけ枠を光らせて視線を誘導する。開始時刻は m_pingStartTime。
    float       m_pingStartTime = 0.0f; ///< アセットの Ping 強調表示を始めた ImGui の時刻 [s]。
    /// @}

    /// @name 横断検索
    /// @{
    /// @note 横断検索を切っている間、検索欄は現在フォルダのエントリを名前で絞るだけで、別フォルダのアセットは探さない。
    /// @note 横断検索では索引と一致判定を AssetSearch (Editor/Asset/Browser/AssetSearch.hpp) と共用し、Search パネル / アセットピッカーと同じ結果・同じ並び順にする。
    bool m_searchAllFolders = false; ///< 検索範囲を現在のフォルダーから共有のアセット索引全体へ広げるか。

    std::vector<Entry> m_searchResults; ///< 横断検索の結果を Entry へ変換したもの。m_entries の代わりに描画される。

    /// @note m_searchResults を組み直した時点の検索語とフィルタ。
    /// @note 毎フレーム再検索しないための差分検知に使う。
    std::string m_searchResultsQuery; ///< m_searchResults を組み立てたときの検索語。
    int         m_searchResultsTypeFilter = -1; ///< m_searchResults を組み立てたときの種別フィルター。
    uint64_t m_searchIndexRevision = 0; ///< 検索結果を構築したときの AssetSearch 索引の更新番号。
    AssetQueryCache m_searchQuery; ///< 検索語と索引の版から以前のアセットクエリ結果を再利用するキャッシュ。

    /// @brief 横断検索が有効か (トグル ON かつ検索語が空でない) を返す。
    [[nodiscard]] bool IsGlobalSearchActive() const;

    /// @brief 描画対象のエントリ列を返す。横断検索中は m_searchResults、それ以外は m_entries。
    [[nodiscard]] const std::vector<Entry>& VisibleEntries() const;

    /// @brief 検索語 / タイプフィルタが変わっていれば m_searchResults を組み直す。
    void RefreshSearchResults();
    /// @}

    /// @name 表示サイズと状態
    /// @{
    float                 m_iconSize  = 84.0f; ///< グリッドで使うアセットサムネイルの基準寸法 [px]。
    float                 m_treeWidth = 180.0f; ///< 左側のフォルダーツリーの現在の幅 [px]。
    /// @note 左の階層ツリーにファイルも並べるか。既定 OFF。
    /// @note ファイルを全部並べると数百行になり、木を畳んで俯瞰する用途が壊れるため、
    /// @note ファイルまで一気に辿りたいときだけ出す。
    bool                  m_treeShowFiles  = false; ///< 左側のフォルダーツリーにファイル行も表示するか。
    bool                  m_resetScroll    = false; ///< ディレクトリ切り替え後に右ペインのスクロールを先頭へ戻す要求。
    bool                  m_assetExpandDirty  = false; ///< 展開したサブアセットの一覧を次の更新で作り直す必要があるか。
    /// @}

    /// @name fzasset 展開状態
    /// @{
    std::unordered_set<std::string> m_expandedAssets; ///< 子エントリーを開いて表示しているアセットのパス集合。
    std::unordered_set<std::string> m_packageAssetPaths; ///< パッケージとして表示しているアセットのパス集合。

    /// @note FBX サブエントリのキャッシュ。従属フォルダの再走査を抑える。
    struct AssetSubItems {
        std::vector<Entry>                  items; ///< 原本を展開したときの表示用サブエントリー。
        std::filesystem::file_time_type     lastWriteTime{}; ///< 一覧を構築したときの原本ファイルの更新時刻。
        std::filesystem::file_time_type     animDirTime{}; ///< 一覧を構築したときの FBX のアニメーション出力フォルダーの更新時刻。
        std::filesystem::file_time_type     materialDirTime{}; ///< 一覧を構築したときの FBX のマテリアル出力フォルダーの更新時刻。
        std::filesystem::file_time_type     textureDirTime{}; ///< 一覧を構築したときの FBX のテクスチャ出力フォルダーの更新時刻。
        std::filesystem::file_time_type     mergedMeshTime{}; ///< 一覧を構築したときの FBX の結合メッシュの更新時刻。
    };
    std::unordered_map<std::string, AssetSubItems> m_assetSubItemsCache; ///< FBX やスプライトの原本パスごとのサブエントリーキャッシュ。
    /// @}

    /// @name 複数選択
    /// @{
    /// @note ctx.selectedAssetPath は Inspector の単一表示用に維持し、
    /// @note パネルローカルの m_selectedPaths で複数選択状態を保持する。
    std::unordered_set<std::string> m_selectedPaths; ///< このパネルで現在複数選択しているアセットのパス集合。
    std::string                     m_lastClickedPath; ///< 直近にクリックしたアセットのパス。選択操作で起点にする。
    /// @}

    /// @name 左ペインツリーキャッシュ
    /// @{
    /// @note DrawFolderTree が毎フレーム dir_util::ListAll を呼ぶ問題を解消する。
    /// @note RefreshDirectory() や AssetFileWatcher イベントで対象ディレクトリを無効化する。
    std::unordered_map<std::string, std::vector<Entry>> m_treeCache; ///< フォルダーパスごとのツリーの子エントリー。ファイル通知で失効する。
    /// @}

    std::string    m_selectedFbxPath; ///< 選択中のメッシュ系アセット (FBX など) のパス。DrawFbxContents が中身 (サブアセット) を表示する。空なら表示しない。
    asset::Model*  m_selectedModel = nullptr; ///< 選択したアセットの操作に使う借用モデル。選択先が変われば差し替える。


    /// @note リネームの状態。
    /// @note m_renameBuffer は「拡張子を除いた名前」だけを持つ。
    /// @note 拡張子はアセットの種類そのもので、リネームのついでに変えてよいものではない。.mat を .txt に
    /// @note されるとインポータもシリアライザも解決できなくなり、壊れたと気づくのはずっと後になる。
    std::string m_renamingPath; ///< 編集中の名前を確定したら変更する、元のアセットパス。
    char        m_renameBuffer[256] = {}; ///< 拡張子を除いた新しい名前を編集するための入力バッファ。
    std::string m_renameExtension; ///< 改名時に維持する拡張子。フォルダーなら空。
    bool        m_renameNeedFocus   = false; ///< 新しく表示したインラインの改名入力欄へフォーカスを移す要求。
    std::string m_pendingRenamePath; ///< 遅延リネームの対象パス。選択済みの項目を再クリックして 0.5s 経過するとリネームを始める。
    float       m_pendingRenameTimer = 0.0f; ///< 遅延リネームを予約した ImGui の時刻 [s]。
    ImVec2      m_pendingRenameMouse{ 0.0f, 0.0f }; ///< 遅延リネームを待ち始めたときのカーソル位置。ここから動いたら取り消す。
    bool        m_entryDragStarted    = false; ///< 項目で、マウス押下→リリースの間にドラッグが発生したか。
    bool        m_treeRowDragStarted  = false; ///< フォルダツリーのファイル行で、押下→リリースの間にドラッグが発生したか。
    bool        m_doubleClickConsumed = false; ///< ダブルクリックを処理済みか。2 回目のリリースで余分な選択をしないために使う。

    AssetFileWatcher m_watcher; ///< Assets 配下のファイル変更を監視する。

    /// @note モデルのインポート設定ウィンドウの状態。
    struct ImportSettingsState {
        std::string      path; ///< 設定ダイアログが対象にしているモデル原本のパス。
        FbxImportOptions options; ///< ダイアログから確定するまで編集している FBX インポート設定。
        bool             open         = false; ///< モデルインポート設定を開く保留要求。
        bool             visible      = false; ///< モデルインポート設定ダイアログを開いているか。
        bool             needsInit    = false; ///< 新しい原本の設定値にダイアログを初期化する必要があるか。
        bool             fromWatcher  = false; ///< ファイル監視が検出したモデルの確認としてダイアログを開いたか。
        /// @note テクスチャ設定はここには持たない。モデル用の状態に同居させると同じウィンドウで
        /// @note 両方を描く死んだ分岐が残るため、TextureImportSettingsState / 専用ウィンドウに完全分離する。
    };
    ImportSettingsState m_importSettings; ///< 現在のモデルインポート設定ダイアログの状態。

    struct TextureImportSettingsState {
        std::string                  path; ///< 設定ダイアログが対象にしている画像原本のパス。
        bool                         open         = false; ///< テクスチャインポート設定を開く保留要求。
        bool                         visible      = false; ///< テクスチャインポート設定ダイアログを開いているか。
        bool                         needsInit    = false; ///< 新しい画像の設定値にダイアログを初期化する必要があるか。
        bool                         fromWatcher  = false; ///< ファイル監視が検出したテクスチャの確認としてダイアログを開いたか。
        asset::TextureImportSettings settings; ///< ダイアログから確定するまで編集しているテクスチャインポート設定。
    };
    TextureImportSettingsState m_textureImportSettings; ///< 現在のテクスチャインポート設定ダイアログの状態。
    /// @brief 取り込み設定の確認ダイアログを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawImportSettingsModal(EditorContext& ctx);
    /// @brief Texture Import Settings ウィンドウを描く。DrawImportSettingsModal から、表示中のときだけ呼ばれる。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawTextureImportWindow(EditorContext& ctx);
    /// @brief Model Import Settings ウィンドウを描く。DrawImportSettingsModal から、表示中のときだけ呼ばれる。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawModelImportWindow(EditorContext& ctx);

    /// @note 取り込みの待ち行列 (確認待ち・実行待ち・再インポートの猶予) とバックグラウンドのバッチ。
    /// @note パネルは確認ダイアログの描画と、結果を受けた一覧・サムネイルの更新だけを行う。
    AssetImportQueue m_importQueue; ///< モデル・テクスチャの取り込み待ちと、モデルのバックグラウンドインポート。

    /// @note FBX Scan は Assimp でパースするため、レンダースレッドで同期実行せずバックグラウンドで走らせる。
    /// @note レンダースレッドを長くブロックすると GPU のタイムアウト (TDR) を起こすため。
    std::future<FbxScanResult>  m_scanFuture; ///< 未インポート原本の非同期走査の結果を受け取る future。
    FbxScanResult               m_scanResult; ///< プロジェクト内の原本走査で直近に得られた検出結果。
    bool                        m_scanPending = false; ///< 非同期の原本走査から受け取る結果があるか。
    std::vector<ImportPreset>   m_importPresets; ///< Model Import Settings に出す、プロジェクト内のプリセット一覧。
    int                         m_importPresetSel = -1; ///< m_importPresets の選択中の添字。未選択は -1。
    char                        m_importPresetNameBuf[64] = {}; ///< 新規プリセット名の入力欄。

    /// @note Find References ポップアップの状態。
    struct FindRefsState {
        std::string targetPath; ///< 参照元を検索している対象アセットのパス。
        std::shared_ptr<assetrefs::Scan> scan; ///< 参照検索の進捗と結果。結果の表示中は共有所有で維持する。
        bool open = false; ///< 参照検索のウィンドウを表示するか。
    };
    FindRefsState m_findRefs; ///< 参照検索ウィンドウと、そこで表示する検索結果の状態。
    /// @brief アセットの参照元の検索を始め、結果ウィンドウを開く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] path 参照元を探す対象アセットの絶対パス。
    void StartFindReferences(EditorContext& ctx, const std::string& path);
    /// @brief 参照元の検索結果ウィンドウを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawFindRefsPopup(EditorContext& ctx);
};

} // namespace fbzz::editor
