/// @file    TextureStore.cpp
/// @brief   TextureStore の実装: テクスチャのパス解決、同期ロード・公開、ピン留めと回収、CPU データからの生成と非同期転送。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note パスキャッシュのキーは区切りと (Windows では) 大文字小文字を正規化し、同じ実ファイルの二重ロードを防ぐ。
#include <Graphics/Renderer/Resources/TextureStore.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "SkyLightingTextureBit.hpp"
#include <Graphics/Renderer/Resources/AssetPathService.hpp>
#include <Graphics/Renderer/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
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
/// @note Windows の '\\' とアセット記述で使う '/' を同一キーにし、同じ実ファイルの二重キャッシュを防ぐ。
std::string TextureSourceKey(std::string_view path)
{
    // Sprite参照はGPU上では親Textureを共有する。サブアセット名をキャッシュキーへ
    // 含めると同じ画像を重複ロードするため、ここで親パスへ正規化する。
    std::string key = NormalizeTextureKey(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

/// @note Source resolver へ渡す表記は従来のまま保ち、検索 identity の casefold と区別する。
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

TextureStore::TextureStore(ResourceManager& manager)
    : m_registry(manager)
{
}

std::size_t TextureStore::EstimateBytes(const ITexture& texture, std::size_t bytesPerTexel)
{
    return static_cast<std::size_t>(texture.GetWidth())
         * static_cast<std::size_t>(texture.GetHeight())
         * static_cast<std::size_t>(texture.GetDepth())
         * bytesPerTexel;
}

ResourceHandle<TextureTag> TextureStore::Load(std::string_view path, bool flipGreen)
{
    return LoadThroughCache(path, true, flipGreen);
}

ResourceHandle<TextureTag> TextureStore::LoadUnpinned(std::string_view path, bool flipGreen)
{
    return LoadThroughCache(path, false, flipGreen);
}

ResourceHandle<TextureTag> TextureStore::LoadThroughCache(std::string_view path, bool pin,
                                                             bool flipGreen)
{
    const std::string sourceKey = TextureSourceKey(path);
    const std::string key = TextureCacheKey(path, flipGreen);
    // 配った先がハンドルを持ち続けるかもしれない。一度でも配ったキーは非同期側から外さない。
    if (pin) {
        m_pinnedKeys.insert(key);
    }
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        return it->second;
    }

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

    const std::size_t textureBytes = EstimateBytes(*texture);
    ResourceHandle<TextureTag> handle =
        m_registry.m_textures.Insert(std::move(texture), textureBytes, "Texture", __FILE__, __LINE__);
    m_entries[key] = handle;
    recordSynchronousLoad(true);
    return handle;
}

ResourceHandle<TextureTag> TextureStore::Reload(std::string_view path, bool flipGreen)
{
    const std::string key = TextureCacheKey(path, flipGreen);
    auto it = m_entries.find(key);
    if (it == m_entries.end()) {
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

ResourceHandle<TextureTag> TextureStore::FindCached(std::string_view path,
                                                               bool flipGreen) const
{
    const auto it = m_entries.find(TextureCacheKey(path, flipGreen));
    return it != m_entries.end() ? it->second : ResourceHandle<TextureTag>::Null();
}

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

void TextureStore::ClearPathCache()
{
    m_entries.clear();
    m_pinnedKeys.clear();
}

/// @brief 法線の G 反転は元画像を変更せず、全ミップへ同じ変換を適用する。
std::unique_ptr<ITexture> TextureStore::CreateForPath(const std::string& sourcePath,
                                                                 bool flipGreen)
{
    if (!flipGreen && !SupportsAutomaticTextureMips(sourcePath)) {
        return m_registry.m_renderer.CreateNativeTexture(sourcePath);
    }
    DecodedTextureRGBA8 decoded;
    std::string error;
    if (!DecodeTextureFileRGBA8(sourcePath, decoded, &error)
        || !PrepareTextureMipmaps(sourcePath, decoded, ResolveTextureMipSettings(sourcePath), &error)) {
        FBZZ_LOG_ERROR("Texture decode failed: %s", error.c_str());
        return nullptr;
    }
    if (flipGreen) {
        FlipTextureGreen(decoded);
    }
    std::vector<TextureMipData> mips;
    if (!decoded.ToMipData(mips)) {
        return nullptr;
    }
    return m_registry.m_renderer.CreateNativeTextureFromDataMips(mips.data(), static_cast<uint32_t>(mips.size()));
}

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

ResourceHandle<TextureTag> TextureStore::CreateWithMips(
    const TextureMipData* mips, uint32_t mipCount, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeTextureFromDataMips(mips, mipCount);
    if (!texture) {
        FBZZ_LOG_ERROR("TextureStore::CreateWithMips failed (%u 段)", mipCount);
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "TextureFromDataMips", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> TextureStore::BeginUpload(
    const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken, Where where)
{
    outUploadToken = 0;
    auto texture = m_registry.m_renderer.CreateNativeTextureFromDataMipsAsync(mips, mipCount, outUploadToken);
    if (!texture) {
        FBZZ_LOG_ERROR("TextureStore::BeginUpload failed (%u 段)", mipCount);
        outUploadToken = 0;
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "TextureStreamed", where.file_name(), static_cast<int>(where.line()));
}

bool TextureStore::IsUploadComplete(uint64_t uploadToken) const
{
    return GetUploadStatus(uploadToken) == UploadStatus::COMPLETE;
}

UploadStatus TextureStore::GetUploadStatus(uint64_t uploadToken) const
{
    return uploadToken == 0 ? UploadStatus::COMPLETE : m_registry.m_renderer.GetUploadStatus(uploadToken);
}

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

ResourceHandle<TextureTag> TextureStore::Register(std::unique_ptr<ITexture> texture, Where where)
{
    m_registry.m_renderer.WaitForCpuFrame();
    if (!texture) {
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateBytes(*texture);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "AdoptedTexture", where.file_name(), static_cast<int>(where.line()));
}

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
