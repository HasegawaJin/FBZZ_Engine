/// @file    TextureStore.cpp
/// @brief   TextureStore の実装: テクスチャのパス解決、同期ロード・公開、ピン留めと回収、CPU データからの生成と非同期転送。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note パスキャッシュのキーは区切りと (Windows では) 大文字小文字を正規化し、同じ実ファイルの二重ロードを防ぐ。
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "SkyLightingTextureBit.hpp"
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {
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
} // namespace

/// @brief テクスチャを作る窓口を、リソース管理に結び付ける。
TextureStore::TextureStore(ResourceManager& manager)
    : m_registry(manager)
{
}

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
    std::size_t evicted = 0;
    std::erase_if(m_entries, [&](const auto& entry) {
        if (entry.first != key && entry.first != flippedKey && !entry.first.starts_with(prefix)) {
            return false;
        }
        m_registry.m_textures.Remove(entry.second);
        ++evicted;
        return true;
    });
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
    if (m_registry.Get(uploaded) == nullptr) {
        return ResourceHandle<TextureTag>::Null();
    }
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
    m_registry.m_textures.Remove(it->second);
    m_entries.erase(it);
    return true;
}

/// @brief パスのキャッシュと固定の記録をすべて消す。リソースの一括解放の前に呼ぶ。
void TextureStore::ClearPathCache()
{
    m_entries.clear();
    m_pinnedKeys.clear();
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
UploadStatus TextureStore::GetUploadStatus(uint64_t uploadToken) const
{
    return uploadToken == 0 ? UploadStatus::COMPLETE : m_registry.m_renderer.GetUploadStatus(uploadToken);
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
