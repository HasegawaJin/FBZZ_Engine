/// @file    TextureStore.hpp
/// @brief   テクスチャの窓口: パスキャッシュ付きの読み込み、CPU データからの生成、非同期転送、公開と回収、白テクスチャ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager が 1 つだけ持ち、`resources.Textures()` で引く。実体は登録簿 (ResourceRegistry) のプールが単独所有する。
/// @note ハンドルの解決と返却 (Get / Release) は登録簿にある。ここは生成・読み込み・キャッシュ・計測だけを持つ。
/// @note 描画先の色・深度のテクスチャ、計算用・動的テクスチャは RenderTargetStore が同じプールへ登録する。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/UploadStatus.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::renderer {

class ResourceLifetime;
class ResourceManager;
class ResourceRegistry;

/// @brief TextureStore を通る同期テクスチャ読み込みの累積時間と直近の対象。
struct SynchronousTextureLoadStats {
    uint64_t attempts = 0; ///< 同期読み込みの試行数。
    uint64_t successes = 0; ///< 同期読み込みで有効なテクスチャを得た回数。
    uint64_t failures = 0; ///< 有効なテクスチャを得られなかった試行数。
    double totalMilliseconds = 0.0; ///< 同期読み込みで呼び出し元を待たせた合計時間 [ms]。
    double lastMilliseconds = 0.0; ///< 最後の読み込み試行にかかった時間 [ms]。
    double maxMilliseconds = 0.0; ///< 1 回の読み込み試行にかかった最長時間 [ms]。
    std::string lastPath; ///< 最後の読み込み試行で指定されたテクスチャパス。
};

/// @brief テクスチャの生成・読み込み・パスキャッシュを持つ窓口。
/// @note パスキャッシュ (パス → ハンドル) と «外部に配った» 印はここが持つ。Reset と終了では ResourceLifetime が畳む。
class TextureStore {
public:
    /// @param[in] manager この窓口を持つ ResourceManager。構築中でもよい (登録簿の参照を引くだけ)。
    FBZZ_GRAPHICS_API explicit TextureStore(ResourceManager& manager);
    TextureStore(const TextureStore&) = delete;
    TextureStore& operator=(const TextureStore&) = delete;

    /// @name パスからの読み込みとキャッシュ
    /// @{
    /// @brief パスキャッシュ付きで読み込む。flipGreen は法線画像の G を GPU 転送前に反転し、生画像とは別にキャッシュする。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> Load(std::string_view path, bool flipGreen = false);
    /// @note 同名ファイルを上書きした際、既存ハンドルを維持したまま GPU テクスチャを差し替える。
    /// @note IBL ベイク後もパスキャッシュが古い DDS を返し続けるため、明示的な再ロードが必要。
    /// @return 差し替えた既存のハンドル。読み直しに失敗したら元の内容のまま。載っていないか、実体が返却済みなら Load の結果。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> Reload(std::string_view path, bool flipGreen = false);
    /// @brief 取り込み設定を保存した後に呼び、読み込み済みのテクスチャへすぐに反映する。
    /// @param[in] path 元画像のパス。法線の G を反転した版も、載っていれば読み直す。
    /// @note まだ読み込んでいない画像は読まない。次の Load が新しい設定で読む。
    FBZZ_GRAPHICS_API void ReloadLoaded(std::string_view path);

    /// @note path (またはそのフォルダ配下) のテクスチャをキャッシュから外し、GPU 実体を解放する。
    /// @note Load はパスキャッシュに当たった時点で即返すため、ファイルを消してもエディタを再起動するまで古い絵が出続ける。
    /// @note       消したつもりのアセットが配布物へ持ち込まれるのを防ぐために必要。
    /// @note 既に配られたハンドルは無効になる。参照側は次のフレームで解決し直す前提
    /// @note       (UIImage / MaterialComponent は loadedTexturePath を見て再解決する)。
    /// @param[in] path Assets/ 起点の相対パス。フォルダを渡すと配下をまとめて外す。
    /// @return 外したエントリ数。
    FBZZ_GRAPHICS_API std::size_t Evict(std::string_view path);

    /// @brief Load と同じ読み込みとキャッシュだが、«外部に配った» 印を付けない。
    /// @note 非同期経路 (TextureAsset) だけが使う。印の無い実体は EvictStreamed で外せる。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> LoadUnpinned(std::string_view path, bool flipGreen = false);
    /// @brief 非同期経路が載せたテクスチャをキャッシュから外して返す。
    /// @return Load で配られたことがある (誰かがハンドルを持っているかもしれない) なら false で何もしない。
    FBZZ_GRAPHICS_API bool EvictStreamed(std::string_view path, bool flipGreen = false);
    /// @brief パスキャッシュに載っているテクスチャを引く。読み込みはしない。
    /// @return 生きているハンドル。載っていないか、実体が返却済みなら無効ハンドル。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> FindCached(std::string_view path,
                                                                          bool flipGreen = false) const;
    /// @brief 転送を終えたテクスチャを path のキャッシュへ載せ、以後の Load が同じ実体を返すようにする。
    /// @return キャッシュに載ったハンドル。既に同じ path が載っていれば既存を返し、uploaded は返却する。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> Publish(std::string_view path, ResourceHandle<TextureTag> uploaded,
                                                         bool flipGreen = false);
    /// @brief 同期テクスチャ読み込みの計測値を返す。
    /// @note Load 系のキャッシュミスを計測する。ResourceManager のレンダースレッドから読む。
    [[nodiscard]] const SynchronousTextureLoadStats& GetSynchronousLoadStats() const { return m_loadStats; }
    /// @}

    /// @name CPU データからの生成
    /// @{
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> Create(const uint8_t* rgba, uint32_t width, uint32_t height,
                                                        Where where = Where::current());
    /// @note CPU で焼いたミップ連鎖 (RGBA8 か BC7) からテクスチャを作る。
    /// @param[in] mips 0 段目から順。空、または未対応バックエンドでは無効ハンドルを返す。
    /// @note 縮小を CPU 側で決めたいテクスチャ (水面のさざ波勾配タイルなど) 用。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateWithMips(const TextureMipData* mips, uint32_t mipCount,
                                                                Where where = Where::current());
    /// @note CPU 生成した RGBA8 ボリュームから 3D Texture を作る。Color LUT などに使用する。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> Create3D(const uint8_t* rgba, uint32_t width, uint32_t height,
                                                          uint32_t depth, Where where = Where::current());
    /// @note 外部 (IRenderer) が生成済みの ITexture を登録簿のプールに引き取り TextureTag を返す。
    /// @note 空連動 IBL の BakeSkyLight が畳み込んだキューブ SRV ラッパーを Lit パスへ束縛可能にする。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> Register(std::unique_ptr<ITexture> texture,
                                                          Where where = Where::current());
    /// @brief 描画スレッドが完成させた空の照明を、描画中の通常テクスチャ表に触れず登録する。
    /// @param[in] texture 畳み込み済みの不変テクスチャ。窓口が所有権を引き取る。
    /// @return 照明テクスチャの世代付きハンドル。空の入力は無効ハンドル。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> RegisterSkyLighting(std::unique_ptr<ITexture> texture,
                                                                     Where where = Where::current());
    /// @}

    /// @name 非同期テクスチャ転送
    /// @see Docs/design/asset-streaming.md «GPU 転送と公開»
    /// @{
    /// @brief CreateWithMips の待たない版。返したハンドルはパスキャッシュに載らない。
    /// @param[out] outUploadToken IsUploadComplete に渡す値。0 は完了済み。
    /// @note 完了前のハンドルを描画へ渡さない。公開は完了確認後に Publish で行う。
    /// @note 完了前に Release してよい。GPU 実体の返却はバックエンドのフェンス管理が遅らせる。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> BeginUpload(const TextureMipData* mips, uint32_t mipCount,
                                                             uint64_t& outUploadToken,
                                                             Where where = Where::current());
    /// @brief BeginUpload の転送が GPU 上で終わったか。CPU は待たない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsUploadComplete(uint64_t uploadToken) const;
    /// @brief 転送中・正常完了・失敗を待機せずに調べる。
    [[nodiscard]] FBZZ_GRAPHICS_API UploadStatus GetUploadStatus(uint64_t uploadToken) const;
    /// @brief uploaded の実体を target のスロットへ移し、target の旧実体を返す (品質変更の差し替え)。
    /// @note target のハンドルは有効なまま中身だけが変わる。旧実体の GPU 返却と bindless 枠の回収は
    /// @note       バックエンドのフェンス管理が遅らせるので、記録済みの描画が読み終えるまで生きる。
    /// @return 移せなければ false (uploaded はそのまま)。
    FBZZ_GRAPHICS_API bool ReplaceContents(ResourceHandle<TextureTag> target, ResourceHandle<TextureTag> uploaded);
    /// @}

    /// @brief テクスチャ 1 枚の概算バイト数 (0 段目だけ)。無効なハンドルは 0。
    [[nodiscard]] FBZZ_GRAPHICS_API std::size_t GetBytes(ResourceHandle<TextureTag> handle) const;
    /// @note テクスチャ未設定のフォールバックが共有する 1x1 白テクスチャ。
    /// @note 呼ぶたびに Create すると «誰も返さない 1 枚» が実体ごとに増える。
    /// @note       パーティクル / トレイルは寿命が短く数も多いので、そのぶんだけ漏れ続ける。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetWhite();

    /// @brief ITexture の寸法から概算したバイト数。登録簿の生存資源の集計 (申告バイト) に使う。
    /// @param[in] texture 数える対象。
    /// @param[in] bytesPerTexel 1 テクセルあたりのバイト数。
    /// @note ミップ数はバックエンドの内側にあるため数えず、ミップ付きは過小に出る。RenderTargetStore も同じ見積もりを使う。
    static FBZZ_GRAPHICS_API std::size_t EstimateBytes(const ITexture& texture, std::size_t bytesPerTexel);
    /// @brief 1 テクセルあたりのバイト数をテクスチャ自身に尋ねる版。
    /// @note 申告しない実装は RGBA8 とみなすため、HDR は過小に出る。
    static FBZZ_GRAPHICS_API std::size_t EstimateBytes(const ITexture& texture);

private:
    /// @note Reset と終了でパスキャッシュを畳めるのは寿命の部品だけ。ハンドルを残したままキャッシュだけ落とすと二重読み込みになる。
    friend class ResourceLifetime;

    /// @brief Load と LoadUnpinned の本体。pin は «外部に配った» 印を付けるか。
    ResourceHandle<TextureTag> LoadThroughCache(std::string_view path, bool pin, bool flipGreen);
    /// @brief 法線の G 反転などを施した ITexture をパスから作る。失敗は nullptr。
    std::unique_ptr<ITexture> CreateForPath(const std::string& sourcePath, bool flipGreen);
    /// @brief パスキャッシュと «配った» 印を空にする。プールの実体は返さない。
    void ClearPathCache();

    ResourceRegistry& m_registry; ///< 実体のプールと renderer を持つ登録簿。ResourceManager の基底。
    std::unordered_map<std::string, ResourceHandle<TextureTag>> m_entries; ///< 正規化したパスのキーからハンドルを引くキャッシュ。
    /// @note 同期ロードで配ったキーは、強制破棄後も次のリセットまでストリーミング回収から保護する。
    std::unordered_set<std::string> m_pinnedKeys; ///< Load で外部へ配ったキー。EvictStreamed が外さない。
    SynchronousTextureLoadStats m_loadStats; ///< 同期読み込みの計測値。
    ResourceHandle<TextureTag> m_whiteTexture; ///< 1x1 白テクスチャ。Reset で世代が進むので、生死を見て作り直す。
};

} // namespace fbzz::renderer
