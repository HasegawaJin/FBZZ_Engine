/// @file    AssetThumbnailService.hpp
/// @brief   Asset Browser のサムネイルの生成・キャッシュ・GPU 資源の寿命を持つサービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/Panels/AssetBrowser/AssetBrowserThumbnail.hpp>
#include <Editor/Panels/AssetBrowser/AssetPreviewAccessLog.hpp>
#include <Editor/Panels/AssetBrowser/AssetPreviewCaches.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceOwnerBinding.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>

namespace fbzz::renderer {
class ResourceManager;
class IImGuiRenderer;
} // namespace fbzz::renderer

namespace fbzz::editor {

struct EditorContext;

/// @brief サムネイルと種別アイコンのテクスチャを持つ。パネルは描画と入力だけを行い、キャッシュの寿命はここに任せる。
/// @note ResourceManager の持ち主として自分を登録する (Update で登録)。デバイスのリセットでは ReleaseResources が
/// @note 全プレビューを返し、次の描画で作り直される。
/// @note 描画スレッド (UI スレッド) 専用。画像のデコードだけがワーカーで走り、結果は Update が受け取る。
/// @note 登録した自分のアドレスを Manager が保持するので、Update を呼んだ後は移動・コピーしない。
class AssetThumbnailService final : private renderer::IGpuResourceOwner {
public:
    AssetThumbnailService() = default;
    ~AssetThumbnailService() override;
    AssetThumbnailService(const AssetThumbnailService&) = delete;
    AssetThumbnailService& operator=(const AssetThumbnailService&) = delete;

    /// @brief 毎フレーム 1 回呼び、資源の持ち主登録・画像デコード結果の取り込み・次のデコードの開始を行う。
    /// @param[in] ctx Editor の文脈。resources / imguiRenderer / engineRoot / projectRoot を読む。
    /// @note ctx.resources が null なら何もしない。デコードは同時に 1 件だけ走る。
    void Update(EditorContext& ctx);

    /// @brief 資源の持ち主登録を外し、全プレビューと種別アイコンを返す。
    /// @note 何度呼んでもよい。呼んだ後は Update を呼ぶまで描画しても何も作らない。
    void Shutdown();

    /// @brief サムネイルが使う ResourceManager を直接指す (Update の前に資源が要るパネルの初期化用)。
    /// @param[in] resources 借用する ResourceManager。null なら資源の解放を行わない状態になる。
    void SetResources(renderer::ResourceManager* resources) { m_resources = resources; }

    /// @brief サムネイルの GPU 資源を確保・解放するために借りている ResourceManager。未設定なら null。
    [[nodiscard]] renderer::ResourceManager* Resources() const { return m_resources; }

    /// @brief サムネイルの ImGui テクスチャ ID を解決する借用インターフェース。Update で設定される。未設定なら null。
    [[nodiscard]] renderer::IImGuiRenderer* Gui() const { return m_gui; }

    /// @brief 種別ごとのプレビュー状態。Paint 関数が読み書きする。
    [[nodiscard]] assetthumbnail::AssetPreviewCaches& Caches() { return m_caches; }

    /// @brief アセットのキャッシュを「いま使った」ものとして記録する。
    /// @param[in] path キャッシュキー (アセットの絶対パス)。
    /// @note 上限 (assetthumbnail::MAX_CACHE_ENTRIES) を超えるときは、最も古いキーのプレビューを解放する。
    void Touch(const std::string& path);

    /// @brief アセットまたはフォルダーの変更に合わせて、影響するプレビューを作り直させる。
    /// @param[in] path 変更があったアセットまたはフォルダーの絶対パス。
    /// @note 配下のパスと "path::" で始まる仮想サブアセットも対象。Prefab・InstanceSet・VFX・Terrain は他のアセットに
    /// @note 依存するので、パスに関わらず全件を捨てる。
    void Reset(const std::string& path);

    /// @brief 1 つのキーのプレビューを解放して捨てる。依存先の再評価はしない。
    /// @param[in] path キャッシュキー。
    void ResetSingle(const std::string& path);

    /// @brief 全プレビューの GPU 資源を解放して捨てる (次の描画で作り直される)。
    void ClearAll();

    /// @brief 表示フォルダーの変更後に、フォルダー外のプレビューを捨て、失敗の記録と読み込み待ちを初期化する。
    /// @param[in] currentFolder いま表示しているフォルダーの絶対パス。配下にあるキーだけ残す。
    /// @note 読み込み待ちの列を空にするときは「積んである」印も落とす。印だけ残すとそのテクスチャは二度と積み直されない。
    void PruneForFolder(const std::string& currentFolder);

    /// @brief このサービスが自前で作ったテクスチャ実体 (.ico) を解放する。
    /// @param[in] path 画像原本のパス。キャッシュが無ければ何もしない。
    void ReleaseOwnedTexture(const std::string& path);

    /// @brief 画像の読み込みを待ち行列に積む。
    /// @param[in,out] preview 対象のプレビュー。queued を立て、古い結果を見分ける ticket を振る。
    /// @param[in]     path    待ち行列に積むキー (画像原本のパス)。
    void QueueTextureLoad(assetthumbnail::TexturePreview& preview, const std::string& path);

    /// @brief 重い 3D サムネイルの生成を、1 フレームにつき 1 件に制限する。
    /// @param[in] frame 現在の ImGui のフレーム番号。
    /// @return そのフレームでまだ誰も生成していなければ true (呼び出し側が生成してよい)。同じフレームで 2 度目なら false。
    [[nodiscard]] bool TryBeginColdWork(int frame);

    /// @brief 種別アイコンの ImGui テクスチャ ID を返す。未読み込みなら読み込みを試す。
    /// @param[in] icon          種別アイコン。Icon::NONE は対象外。
    /// @param[in] displaySize   表示する 1 辺 [px]。DPI を掛けた画素数に近い大きさの画像を選ぶ。
    /// @return ImGui の ImTextureID の元になるポインター。資源が無い・画像が無いときは null。
    [[nodiscard]] void* TypeIconTextureId(assetthumbnail::Icon icon, float displaySize);

private:
    void CreateResources(renderer::ResourceManager& resources) override;
    void ReleaseResources(renderer::ResourceManager& resources) override;
    void ReleaseTypeIcons();
    void ReceiveDecodedImage(EditorContext& ctx);
    void StartNextDecode(EditorContext& ctx);

    assetthumbnail::AssetPreviewCaches m_caches; ///< 種別ごとのプレビュー状態。
    assetthumbnail::AssetPreviewAccessLog m_accessLog; ///< アセットパスごとの最後のプレビュー使用順。上限に達したら古い項目の解放に使う。
    uint64_t m_ticket = 0; ///< 新規サムネイル要求を古い非同期結果と区別する連番。
    renderer::ResourceOwnerBinding m_resourceBinding; ///< サムネイルの持ち主としての登録先 Manager との結び付き。
    renderer::ResourceManager* m_resources = nullptr; ///< サムネイルの GPU リソースを確保・解放するために借りる ResourceManager。
    renderer::IImGuiRenderer* m_gui = nullptr; ///< サムネイルの ImGui テクスチャ ID を解決する借用インターフェース。
    int m_coldWorkFrame = -1; ///< 重い生成を 1 フレーム 1 件に制限するために控えた ImGui フレーム番号。
    std::string m_typeIconRoot; ///< 種別アイコンを探索したベースディレクトリ。
    std::array<renderer::ResourceHandle<renderer::TextureTag>, assetthumbnail::ICON_CACHE_SIZE> m_typeIcons{}; ///< 種別アイコンのテクスチャハンドル。添字は種別のアイコンスロット。
    std::array<bool, assetthumbnail::ICON_CACHE_SIZE> m_typeIconAttempted{}; ///< 各種別のアイコンを読み込み済みか試行した記録。
    /// @note ワーカー (std::async のスレッド) のデコード結果を受け取る口。ワーカーが書くのは戻り値だけで、メンバー変数は触らない。
    /// @note メインは wait_for(0) で完了を調べ、完了したときだけ get() する。同時に走るのは 1 件だけ (valid() の間は次を始めない)。
    /// @note 破棄時はワーカーの終了を待つ (std::async の future の性質)。
    std::future<assetthumbnail::Image> m_decodeFuture; ///< バックグラウンドのサムネイル画像読み込みを受け取る future。
    /// @note m_decodeJob* の 3 つ (パス・要求番号・原本の更新時刻) は、メインスレッドだけが読み書きする。ワーカーとは共有しない。完了時に古い結果を捨てる判断だけに使う。
    std::string m_decodeJobPath; ///< 現在のデコードジョブが対象とするアセットのパス。
    uint64_t m_decodeJobTicket = 0; ///< デコード開始時に割り当てた要求番号。
    std::filesystem::file_time_type m_decodeJobWriteTime{}; ///< デコード開始時の原本更新時刻。反映前に編集されていないか照合する。
};

} // namespace fbzz::editor
