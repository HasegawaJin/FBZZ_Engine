/// @file    TextureStore.cpp
/// @brief   TextureStore の実装: テクスチャのパス解決、同期ロード・公開、ピン留めと回収、CPU データからの生成と非同期転送。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note パスキャッシュのキーは区切りと (Windows では) 大文字小文字を正規化し、同じ実ファイルの二重ロードを防ぐ。
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../Commands/RenderThreadBoundary.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include "SkyLightingTextureBit.hpp"
#include "Textures/TextureStagingThread.hpp"
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {
/// @brief 描画スレッドへ預けた転送の番号に立てる印。描画器の転送番号は、最上位の 1 ビットと小さなフェンス値だけを使うので重ならない。
constexpr uint64_t QUEUED_UPLOAD_BIT = 1ull << 62;

/// @brief パスから、テクスチャのキャッシュ用のキー (元画像を一意に表す文字列) を作る。
/// @note Windows の '\\' とアセット記述で使う '/' を '/' へそろえ、同じ実ファイルの二重キャッシュを防ぐ。
std::string TextureSourceKey(std::string_view path)
{
    // Sprite参照はGPU上では親Textureを共有する。サブアセット名をキャッシュキーへ
    // 含めると同じ画像を重複ロードするため、ここで親パスへ正規化する。
    std::string key = NormalizeTextureKey(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

/// @brief キャッシュの検索キーを作る。法線の緑反転を使うものは、別の画像として区別する。
/// @note Windows では大文字小文字を同一視するため小文字にそろえる。ソースの解決処理へ渡す表記は従来のまま保つ。
std::string TextureCacheKey(std::string_view path, bool flipGreen = false)
{
    std::string key = TextureSourceKey(path);
#if defined(_WIN32)
    // Windows の通常のパス比較と Asset 層の ASCII casefold に揃え、stream 公開と reload のキーを共有する。
    // 非 Windows の case-sensitive なパスと、既存の Sprite/GUID/相対参照の解決順は変更しない。
    for (char& character : key) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }
#endif
    if (flipGreen) {
        key += "|flipGreen";
    }
    return key;
}

/// @brief 調査道具に出す名前。パスは大文字小文字を元のまま残し、法線の緑を反転した方だけ印を足す。
std::string TextureDebugName(std::string_view path, bool flipGreen)
{
    std::string name(path);
    if (flipGreen) {
        name += " (flipGreen)";
    }
    return name;
}
} // namespace

/// @brief 描画スレッドへ預けた 1 枚分の転送。記録側の表と、下準備の仕事か描画スレッドへ渡した命令が共有する。
/// @note 下準備のスレッドは staged だけを書く。描画スレッドへ命令を渡すのは、その仕事が終わった後。
/// @note ほかは、status を除いて描画スレッドだけが触る。記録側が texture を引き取るのは、status が COMPLETE になった後。
struct TextureStore::QueuedUpload {
    std::shared_ptr<const DecodedTextureMips> pixels; ///< 作る元の画素。作り終えたら手放す。
    std::unique_ptr<IStagedTexture> staged; ///< 確保とコピーを終え、投入を待つ実体。先に準備しなかったか、できなければ空。
    std::unique_ptr<ITexture> texture; ///< 描画スレッドが作った実体。
    uint64_t token = 0; ///< 描画器が返した転送番号。0 は完了済み。
    std::atomic<UploadStatus> status{ UploadStatus::PENDING }; ///< 転送の状況。描画スレッドが書き、記録側が読む。
};

/// @brief テクスチャを作る窓口を、リソース管理に結び付ける。
TextureStore::TextureStore(ResourceManager& manager)
    : m_registry(manager)
{
}

TextureStore::~TextureStore() = default;

/// @brief テクスチャのメモリ使用量の見積もり (幅 x 高さ x 奥行き x 1 画素のバイト数)。
/// @note ミップ分は含まない簡易値で、診断用。
std::size_t TextureStore::EstimateBytes(const ITexture& texture, std::size_t bytesPerTexel)
{
    return static_cast<std::size_t>(texture.GetWidth())
         * static_cast<std::size_t>(texture.GetHeight())
         * static_cast<std::size_t>(texture.GetDepth())
         * bytesPerTexel;
}

/// @brief 1 画素のバイト数を呼び出し側が知らないときの見積もり。
/// @note BC7 は RGBA8 の 1/4 なので、形式を知るテクスチャ自身に答えさせる。
std::size_t TextureStore::EstimateBytes(const ITexture& texture)
{
    return EstimateBytes(texture, texture.GetBytesPerTexel());
}

/// @brief テクスチャファイルを読み込む。同じファイルは 1 度だけ読み、以降は同じハンドルを返す。
/// @note 「固定」して読むので、非同期ストリーミング側の都合で破棄されない。flipGreen は法線マップの緑チャンネル反転。
ResourceHandle<TextureTag> TextureStore::Load(std::string_view path, bool flipGreen)
{
    return LoadThroughCache(path, true, flipGreen);
}

/// @brief Load と同じだが、固定しない。ストリーミングが不要と判断したときに破棄してよい。
ResourceHandle<TextureTag> TextureStore::LoadUnpinned(std::string_view path, bool flipGreen)
{
    return LoadThroughCache(path, false, flipGreen);
}

/// @brief キャッシュを通してテクスチャを読み込む共通処理。
/// @note キャッシュに生きた実体があればそれを返し、なければファイルを読んで登録する。
/// @note 読み込み時間の統計 (試行・成功・失敗回数と所要時間) も、同期読み込みの分だけ記録する。
ResourceHandle<TextureTag> TextureStore::LoadThroughCache(std::string_view path, bool pin,
                                                             bool flipGreen)
{
    const std::string sourceKey = TextureSourceKey(path);
    const std::string key = TextureCacheKey(path, flipGreen);
    // 配った先がハンドルを持ち続けるかもしれない。一度でも配ったキーは非同期側から外さない。
    if (pin) {
        m_pinnedKeys.insert(key);
    }
    // Release はパスキャッシュの項目を消さないので、載っていても実体が返却済みのことがある。その場合は読み直して項目を上書きする。
    const auto it = m_entries.find(key);
    if (it != m_entries.end() && m_registry.IsLive(it->second)) {
        return it->second;
    }

    // 所要時間の計測を始める。結果は成功・失敗のどちらでも記録する。
    const auto loadBegin = std::chrono::steady_clock::now();
    const auto recordSynchronousLoad = [&](bool succeeded) {
        const double elapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - loadBegin).count();
        ++m_loadStats.attempts;
        if (succeeded) {
            ++m_loadStats.successes;
        }
        else {
            ++m_loadStats.failures;
        }
        m_loadStats.totalMilliseconds += elapsedMs;
        m_loadStats.lastMilliseconds = elapsedMs;
        m_loadStats.maxMilliseconds = (std::max)(m_loadStats.maxMilliseconds, elapsedMs);
        m_loadStats.lastPath = key;
    };

    // `.meta` サイドカー表記と生画像パスを同じ公開 API で扱う (ResolveTextureSource が
    // 元画像へ解決)。.mat/Scene は Assets/ 起点の相対パスを保存するがテクスチャ実装は
    // 実ファイルパスを要求するため、AssetManager と同じ解決規則を通して cwd 依存をなくす。
    // 実際に読むファイルのパスを決める。
    std::string sourcePath;
    if (!ResolveTextureSource(ResolveAssetPath(sourceKey), sourcePath)) {
        recordSynchronousLoad(false);
        FBZZ_LOG_ERROR("Texture path resolution failed: %s", key.c_str());
        return ResourceHandle<TextureTag>::Null();
    }
    auto texture = CreateForPath(sourcePath, flipGreen);
    if (!texture) {
        recordSynchronousLoad(false);
        FBZZ_LOG_ERROR("Texture load failed: %s", key.c_str());
        return ResourceHandle<TextureTag>::Null();
    }

    // 読み込めたので、メモリ使用量を見積もってプールへ登録し、キャッシュに記録する。
    const std::size_t textureBytes = EstimateBytes(*texture);
    ResourceHandle<TextureTag> handle =
        m_registry.m_textures.Insert(std::move(texture), textureBytes, "Texture", __FILE__, __LINE__);
    if (auto* const loaded = m_registry.Get(handle)) {
        loaded->SetDebugName(TextureDebugName(path, flipGreen));
    }
    m_entries[key] = handle;
    recordSynchronousLoad(true);
    return handle;
}

/// @brief 読み込み済みのテクスチャを、ファイルの最新の内容で作り直す (ホットリロード)。
/// @note ハンドルは変えず、中身だけ差し替える。
/// @note 未読み込みか、実体がすでに返却されて差し替え先が無ければ通常の読み込み、失敗なら古い内容のまま。
ResourceHandle<TextureTag> TextureStore::Reload(std::string_view path, bool flipGreen)
{
    const std::string key = TextureCacheKey(path, flipGreen);
    auto it = m_entries.find(key);
    if (it == m_entries.end() || !m_registry.IsLive(it->second)) {
        return Load(path, flipGreen);
    }

    std::string sourcePath;
    if (!ResolveTextureSource(ResolveAssetPath(TextureSourceKey(path)), sourcePath)) {
        FBZZ_LOG_ERROR("TextureStore::Reload path resolution failed: %s", key.c_str());
        return it->second;
    }
    auto newTexture = CreateForPath(sourcePath, flipGreen);
    if (!newTexture) {
        FBZZ_LOG_ERROR("TextureStore::Reload failed: %s", key.c_str());
        return it->second;
    }

    // ResourcePool のスロットを置換し、RenderSystem や Material が保持するハンドルを有効なまま保つ。
    const auto* previousTexture = m_registry.Get(it->second);
    newTexture->AdoptContentVersion(previousTexture ? previousTexture->GetContentVersion() : 0);
    newTexture->SetDebugName(TextureDebugName(path, flipGreen));
    const std::size_t reloadedBytes = EstimateBytes(*newTexture);
    m_registry.m_textures.Replace(it->second, std::move(newTexture), reloadedBytes);
    return it->second;
}

/// @brief 読み込み済みの版 (元の画像と、法線の緑を反転したもの) だけを、今のファイルと取り込み設定で作り直す。
void TextureStore::ReloadLoaded(std::string_view path)
{
    for (const bool flipGreen : { false, true }) {
        if (FindCached(path, flipGreen).IsValid()) {
            static_cast<void>(Reload(path, flipGreen));
        }
    }
}

/// @brief 指定パス (ファイル、またはフォルダー以下すべて) のキャッシュを破棄して、その数を返す。
/// @note アセットが削除・移動されたときに呼ばれる。
std::size_t TextureStore::Evict(std::string_view path)
{
    const std::string key = TextureCacheKey(path);
    if (key.empty()) {
        return 0;
    }

    // 区切りを含めて比較し、同じ名前で始まる隣のディレクトリを残す。
    const std::string prefix = key + "/";
    const std::string flippedKey = TextureCacheKey(path, true);
    std::vector<std::unique_ptr<ITexture>> removed;
    std::size_t evicted = 0;
    // プールは描画スレッドも引くので、止まっている間に外す。
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        std::erase_if(m_entries, [&](const auto& entry) {
            if (entry.first != key && entry.first != flippedKey && !entry.first.starts_with(prefix)) {
                return false;
            }
            removed.push_back(m_registry.m_textures.Take(entry.second));
            ++evicted;
            return true;
        });
    });
    for (auto& texture : removed) {
        Retire(std::move(texture));
    }
    return evicted;
}

/// @brief キャッシュにあるテクスチャのハンドルを返す。読み込みはしない。
/// @return 無いか、実体がすでに返却されていれば null ハンドル。
ResourceHandle<TextureTag> TextureStore::FindCached(std::string_view path,
                                                               bool flipGreen) const
{
    const auto it = m_entries.find(TextureCacheKey(path, flipGreen));
    if (it == m_entries.end() || !m_registry.IsLive(it->second)) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second;
}

/// @brief ストリーミング (非同期読み込み) で作ったテクスチャを、キャッシュへ公開する。
/// @note すでに同期読み込みで同じ画像が配られていれば、そちらを正として、今回のものは解放する。
ResourceHandle<TextureTag> TextureStore::Publish(std::string_view path,
                                                            ResourceHandle<TextureTag> uploaded,
                                                            bool flipGreen)
{
    const std::string key = TextureCacheKey(path, flipGreen);
    const auto it = m_entries.find(key);
    // 転送中に同期 Load が同じ画像を読んでいれば、そちらが既に配られている。配られた方を正とする。
    if (it != m_entries.end() && m_registry.Get(it->second) != nullptr) {
        if (uploaded != it->second) {
            m_registry.Release(uploaded);
        }
        return it->second;
    }
    ITexture* const texture = m_registry.Get(uploaded);
    if (texture == nullptr) {
        return ResourceHandle<TextureTag>::Null();
    }
    texture->SetDebugName(TextureDebugName(path, flipGreen));
    m_entries[key] = uploaded;
    return uploaded;
}

/// @brief ストリーミングで作ったテクスチャをキャッシュから外す。固定されているものは外さず false を返す。
bool TextureStore::EvictStreamed(std::string_view path, bool flipGreen)
{
    const std::string key = TextureCacheKey(path, flipGreen);
    if (m_pinnedKeys.contains(key)) {
        return false;
    }
    const auto it = m_entries.find(key);
    if (it == m_entries.end()) {
        return true;
    }
    // プールは描画スレッドも引くので、止まっている間に外し、記録済みの描画が終わってから壊す。
    std::unique_ptr<ITexture> removed;
    if (m_registry.IsLive(it->second)) {
        render_thread_boundary::RunWhileIdle(m_registry.m_renderer,
            [&] { removed = m_registry.m_textures.Take(it->second); });
    }
    m_entries.erase(it);
    Retire(std::move(removed));
    return true;
}

/// @brief パスのキャッシュと固定の記録をすべて消す。リソースの一括解放の前に呼ぶ。
void TextureStore::ClearPathCache()
{
    m_entries.clear();
    m_pinnedKeys.clear();
    // 下準備の仕事は、描画器のデバイスを使い、転送へ書き込む。終わらせてから片付ける。
    if (m_stagingThread) {
        m_stagingThread->Drain();
    }
    // 預けた転送の実体も、プールの実体と同じ時点で壊す。後から来る命令は、画素も実体も無い転送を見て失敗を控えるだけになる。
    for (const auto& [ticket, upload] : m_queuedUploads) {
        upload->pixels.reset();
        upload->staged.reset();
        upload->texture.reset();
    }
    m_queuedUploads.clear();
}

/// @brief 画像ファイルから、GPU のテクスチャの実体を作る。
/// @note 特別な処理 (ミップの自動生成・緑反転) が要らなければ描画 API に読ませ、要るなら CPU で展開して加工してから渡す。
/// @note 法線の G 反転は元画像を変更せず、全ミップへ同じ変換を適用する。
std::unique_ptr<ITexture> TextureStore::CreateForPath(const std::string& sourcePath,
                                                                 bool flipGreen)
{
    if (!flipGreen && !SupportsAutomaticTextureMips(sourcePath)) {
        return m_registry.m_renderer.CreateNativeTexture(sourcePath);
    }
    // CPU で画像を展開し、必要ならミップを生成する。失敗したら理由をログに出す。
    DecodedTextureMips decoded;
    std::string error;
    if (!DecodeTextureFileRGBA8(sourcePath, decoded, &error)
        || !PrepareTextureMipmaps(sourcePath, decoded, ResolveTextureMipSettings(sourcePath), &error)) {
        FBZZ_LOG_ERROR("Texture decode failed: %s", error.c_str());
        return nullptr;
    }
    if (flipGreen) {
        FlipTextureGreen(decoded);
    }
    // 展開した各ミップを、描画 API へ渡す形に直して、テクスチャを作る。
    std::vector<TextureMipData> mips;
    if (!decoded.ToMipData(mips)) {
        return nullptr;
    }
    auto texture = m_registry.m_renderer.CreateNativeTextureFromDataMips(mips.data(), static_cast<uint32_t>(mips.size()));
    if (texture) {
        // 取り込み設定の最大辺に収めて縮めた画像でも、元の大きさを引けるようにする。
        texture->SetSourceSize(decoded.sourceWidth, decoded.sourceHeight);
    }
    return texture;
}

/// @brief RGBA8 (1 画素 4 バイト) の画素データから、テクスチャを作る。
ResourceHandle<TextureTag> TextureStore::Create(const uint8_t* rgba, uint32_t width, uint32_t height,
                                                          Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeTextureFromData(rgba, width, height);
    if (!texture) {
        FBZZ_LOG_ERROR("TextureStore::Create failed (%ux%u)", width, height);
        return ResourceHandle<TextureTag>::Null();
    }
    // サイズを先に控える理由: 引数の評価順は未規定で、std::move した後に
    // *texture を読むと空のポインタを参照しうる。
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "TextureFromData", where.file_name(), static_cast<int>(where.line()));
}

/// @brief あらかじめ用意したミップの並びから、テクスチャを作る。
ResourceHandle<TextureTag> TextureStore::CreateWithMips(
    const TextureMipData* mips, uint32_t mipCount, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeTextureFromDataMips(mips, mipCount);
    if (!texture) {
        FBZZ_LOG_ERROR("TextureStore::CreateWithMips failed (%u levels)", mipCount);
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "TextureFromDataMips", where.file_name(), static_cast<int>(where.line()));
}

/// @brief 非同期アップロードを開始する。テクスチャの実体はすぐ作られるが、中身の転送は GPU 側で進む。
/// @note outUploadToken に「転送の完了を問い合わせる番号」を返す。
ResourceHandle<TextureTag> TextureStore::BeginUpload(
    const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken, Where where)
{
    outUploadToken = 0;
    auto texture = m_registry.m_renderer.CreateNativeTextureFromDataMipsAsync(mips, mipCount, outUploadToken);
    if (!texture) {
        FBZZ_LOG_ERROR("TextureStore::BeginUpload failed (%u levels)", mipCount);
        outUploadToken = 0;
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "TextureStreamed", where.file_name(), static_cast<int>(where.line()));
}

/// @brief 転送が完了したかを返す。
bool TextureStore::IsUploadComplete(uint64_t uploadToken) const
{
    return GetUploadStatus(uploadToken) == UploadStatus::COMPLETE;
}

/// @brief 転送の状況を返す。番号 0 (転送なし) は完了扱い。
/// @note 描画スレッドへ預けた転送は、最後に控えた状況を待たずに返す。まだ終わっていなければ、調べ直す仕事を 1 つだけ預ける。
UploadStatus TextureStore::GetUploadStatus(uint64_t uploadToken) const
{
    if ((uploadToken & QUEUED_UPLOAD_BIT) == 0) {
        return uploadToken == 0 ? UploadStatus::COMPLETE : m_registry.m_renderer.GetUploadStatus(uploadToken);
    }
    const auto it = m_queuedUploads.find(uploadToken);
    if (it == m_queuedUploads.end()) {
        return UploadStatus::FAILED;
    }
    auto status = it->second->status.load(std::memory_order_acquire);
    if (status != UploadStatus::PENDING || it->second.use_count() > 1) {
        return status;
    }
    // 下準備の仕事や渡した命令が生きている間は、それらも転送を共有している。表だけになったら、前の仕事は終わったか、フレームごと捨てられている。
    // 読んだ直後に終わった仕事の結果を取りこぼさないよう、もう一度読む。完了した転送へ仕事を預けると、公開と同時に触ってしまう。
    std::atomic_thread_fence(std::memory_order_acquire);
    status = it->second->status.load(std::memory_order_acquire);
    if (status == UploadStatus::PENDING) {
        static_cast<void>(RecordAdvance(it->second));
    }
    return status;
}

/// @brief 画素からテクスチャを作る仕事を、描画スレッドへ預ける。
uint64_t TextureStore::QueueUpload(std::shared_ptr<const DecodedTextureMips> pixels)
{
    if (!pixels) {
        return 0;
    }
    auto upload = std::make_shared<QueuedUpload>();
    upload->pixels = std::move(pixels);
    if (!StageAhead(upload) && !RecordAdvance(upload)) {
        return 0;
    }
    const uint64_t ticket = ++m_queuedUploadCount | QUEUED_UPLOAD_BIT;
    m_queuedUploads.emplace(ticket, std::move(upload));
    return ticket;
}

/// @brief GPU メモリの確保と画素のコピーを、専用のスレッドへ任せる。
/// @note 大きな画像の確保は、OS が GPU メモリを用意するのを 10 ms 以上待つことがある。描画スレッドで待つと、その間の画面が止まる。
/// @note 仕事が終わると、次に状況を聞かれたときに、投入の命令を描画スレッドへ預ける。
bool TextureStore::StageAhead(const std::shared_ptr<QueuedUpload>& upload)
{
    IRenderer& renderer = m_registry.m_renderer;
    if (renderer.IsRenderThread() || !renderer.CanStageTextures()) {
        return false;
    }
    if (!m_stagingThread) {
        m_stagingThread = std::make_unique<TextureStagingThread>();
    }
    // 取り消しは描画スレッドで画素を手放すので、仕事の側でも画素を共有しておく。
    m_stagingThread->Push([&renderer, upload, pixels = upload->pixels] {
        std::vector<TextureMipData> mips;
        if (upload->status.load(std::memory_order_acquire) == UploadStatus::PENDING && pixels->ToMipData(mips)) {
            upload->staged = renderer.StageNativeTexture(mips.data(), static_cast<uint32_t>(mips.size()));
        }
    });
    return true;
}

/// @brief 転送を 1 段進める命令を、描画スレッドへ預ける。
/// @note 頂点バッファーに触れない命令なので、そう分類して、バッファーの読み取りの使い回しを妨げない。
bool TextureStore::RecordAdvance(const std::shared_ptr<QueuedUpload>& upload) const
{
    IRenderer& renderer = m_registry.m_renderer;
    const buffer_state_detail::BufferStatePreservingTransferScope transfer(renderer);
    return renderer.RecordResourceUpdate([&renderer, upload] { Advance(renderer, *upload); });
}

/// @brief 描画スレッドで、実体をまだ作っていなければ作り、転送の状況を控える。
void TextureStore::Advance(IRenderer& renderer, QueuedUpload& upload)
{
    // 初回は実体を作って転送を始める。画素は転送用のメモリへ写し終えているので、ここで手放す。
    if (const auto pixels = std::exchange(upload.pixels, nullptr)) {
        std::vector<TextureMipData> mips;
        if (const auto staged = std::exchange(upload.staged, nullptr)) {
            upload.texture = renderer.CreateNativeTextureFromStaged(*staged, upload.token);
        }
        else if (pixels->ToMipData(mips)) {
            upload.texture = renderer.CreateNativeTextureFromDataMipsAsync(mips.data(), static_cast<uint32_t>(mips.size()), upload.token);
        }
        if (upload.texture) {
            upload.texture->SetSourceSize(pixels->sourceWidth, pixels->sourceHeight);
        }
        else {
            FBZZ_LOG_ERROR("TextureStore::QueueUpload failed to create the texture");
        }
    }

    // 転送の番号を調べられるのは描画スレッドだけなので、記録側が待たずに読める値へ写す。書いた後は、実体に触らない。
    auto status = UploadStatus::FAILED;
    if (upload.texture) {
        status = upload.token == 0 ? UploadStatus::COMPLETE : renderer.GetUploadStatus(upload.token);
    }
    upload.status.store(status, std::memory_order_release);
}

/// @brief 預けた仕事を、描画スレッドが空いていればすぐに始めさせる。
void TextureStore::SubmitQueuedUploads()
{
    if (!m_queuedUploads.empty()) {
        render_thread_boundary::PublishPendingCommands(m_registry.m_renderer);
    }
}

/// @brief PublishQueued が、いま待たずに済むか。
bool TextureStore::CanPublishWithoutWaiting() const
{
    return render_thread_boundary::IsIdle(m_registry.m_renderer);
}

/// @brief 転送を終えた実体を、target の中身か、path の新しいハンドルとして公開する。
ResourceHandle<TextureTag> TextureStore::PublishQueued(uint64_t ticket, ResourceHandle<TextureTag> target,
                                                       std::string_view path, bool flipGreen, bool& adopted)
{
    adopted = false;
    const auto queued = m_queuedUploads.find(ticket);
    if (queued == m_queuedUploads.end()
        || queued->second->status.load(std::memory_order_acquire) != UploadStatus::COMPLETE) {
        return ResourceHandle<TextureTag>::Null();
    }
    std::unique_ptr<ITexture> texture = std::move(queued->second->texture);
    m_queuedUploads.erase(queued);

    // 転送中に同期 Load が同じ画像を読んでいれば、そちらが既に配られている。配られた方を正とする。
    const ITexture* previous = m_registry.Get(target);
    const std::string key = TextureCacheKey(path, flipGreen);
    const auto resident = m_entries.find(key);
    if (!previous && resident != m_entries.end() && m_registry.Get(resident->second) != nullptr) {
        Retire(std::move(texture));
        return resident->second;
    }

    // プールは描画スレッドも引くので、止まっている間に書き換える。差し替えでは、版の番号を前の実体から続ける。
    const std::size_t bytes = EstimateBytes(*texture);
    if (previous) {
        texture->AdoptContentVersion(previous->GetContentVersion());
        texture->SetDebugName(TextureDebugName(path, flipGreen));
        std::unique_ptr<ITexture> replaced;
        render_thread_boundary::RunWhileIdle(m_registry.m_renderer,
            [&] { replaced = m_registry.m_textures.Exchange(target, texture, bytes); });
        Retire(std::move(replaced));
        adopted = true;
        return target;
    }
    ResourceHandle<TextureTag> published;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        published = m_registry.m_textures.Insert(std::move(texture), bytes, "TextureStreamed", __FILE__, __LINE__);
    });
    if (auto* const created = m_registry.Get(published)) {
        created->SetDebugName(TextureDebugName(path, flipGreen));
    }
    m_entries[key] = published;
    adopted = true;
    return published;
}

/// @brief 預けた転送を、公開せずに捨てる。
void TextureStore::CancelQueued(uint64_t ticket)
{
    const auto it = m_queuedUploads.find(ticket);
    if (it == m_queuedUploads.end()) {
        return;
    }
    // まだ始めていない下準備は、状況を見て飛ばす。始めた後なら、出来た実体は最後の共有者が壊す。GPU は知らない実体なので、どのスレッドでもよい。
    it->second->status.store(UploadStatus::FAILED, std::memory_order_release);
    // 作っている途中でもよいように、作る命令の後ろへ、壊す命令を並べる。
    IRenderer& renderer = m_registry.m_renderer;
    const buffer_state_detail::BufferStatePreservingTransferScope transfer(renderer);
    static_cast<void>(renderer.RecordResourceUpdate([upload = std::move(it->second)] {
        upload->pixels.reset();
        upload->texture.reset();
    }));
    m_queuedUploads.erase(it);
}

/// @brief 表から外した実体を、記録済みの命令の後ろで、描画スレッドに壊させる。
/// @note テクスチャの破棄は、描画スレッドが持つ状態の追跡・記述子の空き・解放待ちの列を書き換える。
///       記録済みの命令が古い記述子の番号を使っていても、実体はその後まで残る。描画スレッドの無い構成では、ここで壊す。
void TextureStore::Retire(std::unique_ptr<ITexture> texture) const
{
    if (!texture) {
        return;
    }
    IRenderer& renderer = m_registry.m_renderer;
    const buffer_state_detail::BufferStatePreservingTransferScope transfer(renderer);
    std::shared_ptr<ITexture> retired = std::move(texture);
    static_cast<void>(renderer.RecordResourceUpdate([retired = std::move(retired)]() mutable { retired.reset(); }));
}

/// @brief target のテクスチャの中身を、uploaded の中身で入れ替える。uploaded のハンドルはこの処理で消費される。
/// @note ストリーミングで高解像度版が届いたとき、使っている側のハンドルを変えずに差し替える。
bool TextureStore::ReplaceContents(ResourceHandle<TextureTag> target, ResourceHandle<TextureTag> uploaded)
{
    if (target == uploaded || m_registry.Get(target) == nullptr || m_registry.Get(uploaded) == nullptr) {
        return false;
    }
    const auto previousVersion = m_registry.Get(target)->GetContentVersion();
    std::unique_ptr<ITexture> texture = m_registry.m_textures.Take(uploaded);
    texture->AdoptContentVersion(previousVersion);
    // 新しい実体には転送用の仮の名前が付いている。target がパスで載っていれば、その名前へ付け直す。
    for (const auto& [key, resident] : m_entries) {
        if (resident == target) {
            texture->SetDebugName(key);
            break;
        }
    }
    const std::size_t bytes = EstimateBytes(*texture);
    // 旧実体はここで破棄される。DX12Texture のデストラクタが資源と bindless 枠をフェンス付きで返すので、
    // このフレームまでに記録した描画は旧実体を読み終えてから回収される。新しい実体の枠は次に
    // 添字を引いたときに新しく割り当たる (公開中の枠を上書きしない)。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    m_registry.m_textures.Replace(target, std::move(texture), bytes);
    return true;
}

/// @brief 3D テクスチャ (幅 x 高さ x 奥行きの画素の並び。体積データ用) を作る。
ResourceHandle<TextureTag> TextureStore::Create3D(
    const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeTexture3DFromData(rgba, width, height, depth);
    if (!texture) {
        FBZZ_LOG_ERROR("TextureStore::Create3D failed (%ux%ux%u)", width, height, depth);
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "Texture3DFromData", where.file_name(), static_cast<int>(where.line()));
}

/// @brief 他の場所で作られたテクスチャの実体を、管理下に引き取って登録する。
/// @note 登録の前に、GPU が使用中の処理が終わるのを待つ。
ResourceHandle<TextureTag> TextureStore::Register(std::unique_ptr<ITexture> texture, Where where)
{
    m_registry.m_renderer.WaitForCpuFrame();
    if (!texture) {
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "AdoptedTexture", where.file_name(), static_cast<int>(where.line()));
}

/// @brief 空のライティング (環境光) 用のキューブテクスチャを登録する。
/// @note 通常のテクスチャと区別するため、ハンドルの id に専用のビットを立てる。
/// @note キューブは 6 面あるので、メモリ使用量は 1 面の 6 倍で見積もる。
ResourceHandle<TextureTag> TextureStore::RegisterSkyLighting(std::unique_ptr<ITexture> texture, Where where)
{
    assert(m_registry.m_renderer.IsRenderThread());
    if (!texture) {
        return {};
    }

    const auto bytes = EstimateBytes(*texture) * 6u;
    std::lock_guard lock(m_registry.m_skyLightingMutex);
    auto handle = m_registry.m_skyLightingTextures.Insert(std::move(texture), bytes, "SkyLightingTexture",
        where.file_name(), static_cast<int>(where.line()));
    handle.id |= SKY_LIGHTING_TEXTURE_BIT;
    return handle;
}

/// @brief テクスチャのメモリ使用量の見積もりを返す。空のライティング用は 6 面ぶん。
std::size_t TextureStore::GetBytes(ResourceHandle<TextureTag> handle) const
{
    if ((handle.id & SKY_LIGHTING_TEXTURE_BIT) != 0) {
        handle.id &= ~SKY_LIGHTING_TEXTURE_BIT;
        std::lock_guard lock(m_registry.m_skyLightingMutex);
        const ITexture* texture = m_registry.m_skyLightingTextures.Get(handle);
        return texture ? EstimateBytes(*texture) * 6u : 0;
    }
    const ITexture* texture = m_registry.m_textures.Get(handle);
    return texture ? EstimateBytes(*texture) : 0;
}

/// @brief 1x1 の白いテクスチャを返す。リセットで無効になっていたら、作り直す。
/// @note テクスチャ未指定のマテリアルが、掛け算しても色を変えない「何も無い」代わりに使う。
ResourceHandle<TextureTag> TextureStore::GetWhite()
{
    // Reset() はスロットの世代を進めるため、控えたハンドルの生死で作り直しを判断する。
    if (m_registry.Get(m_whiteTexture) == nullptr) {
        static constexpr uint8_t kWhite[4] = { 255, 255, 255, 255 };
        m_whiteTexture = Create(kWhite, 1, 1);
    }
    return m_whiteTexture;
}

} // namespace fbzz::renderer
