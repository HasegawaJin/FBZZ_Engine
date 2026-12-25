/// @file    StreamedTextureResolver.cpp
/// @brief   描画側のテクスチャ参照を AssetStreamer の利用権へ結ぶ。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace fbzz::asset {

namespace {

/// @note 自動選択で落とす最低の段。経路の最低品質 (テクスチャは 4) と揃える。
constexpr AssetQuality kAutoQualityLowest = 4;

} // namespace

StreamedTextureResolver& StreamedTextureResolver::Engine()
{
    // 台帳を先に構築させる。静的変数は構築の逆順に壊れるので、利用権を持つこちらが先に壊れ、
    // 利用権の解放が壊れた台帳を触らない。
    (void)AssetStreamer::Engine();
    static StreamedTextureResolver resolver;
    return resolver;
}

StreamedTextureResolver::Entry* StreamedTextureResolver::Acquire(const TextureReferenceKey& reference)
{
    // 繰り返し使う参照は文字列を複製せずに利用権を引く。
    auto it = m_entries.find(reference);
    if (it == m_entries.end()) {
        // Sprite 参照は親テクスチャを共有する。接尾辞込みで要求すると同じ画像を Sprite の数だけ読む。
        std::string texturePath;
        std::string spriteToken;
        std::string key(reference.text);
        const auto& target = ParseSpriteReference(reference.text, texturePath, spriteToken) ? texturePath : key;
        auto lease = AssetStreamer::Engine().Request<TextureAsset>(target);
        if (!lease.IsHeld()) {
            return nullptr;
        }
        it = m_entries.emplace(std::move(key), Entry{ std::move(lease) }).first;
        it->second.transient = m_transientSession;
    }
    it->second.lastUsedFrame = m_frame;
    return &it->second;
}

const TextureAsset* StreamedTextureResolver::Complete(Entry& entry)
{
    AssetStreamer& streamer = AssetStreamer::Engine();
    if (const TextureAsset* ready = streamer.TryGet(entry.lease.Handle())) {
        return ready;
    }
    if (m_missPolicy == MissPolicy::Placeholder || entry.syncFailed) {
        return nullptr;
    }
    if (streamer.GetStatus(entry.lease.Handle()).state == AssetLoadState::Failed) {
        return nullptr;
    }
    // MissPolicy::Synchronous を明示した場合だけ未完成の要求をその場で完了させる。
    // 先読みが済んでいればここへは来ない (公開済みを返す)。
    if (!streamer.CompleteNow(entry.lease.Handle())) {
        entry.syncFailed = true;
        return nullptr;
    }
    return streamer.TryGet(entry.lease.Handle());
}

AssetQuality StreamedTextureResolver::QualityForScreenSize(uint32_t textureWidth, uint32_t textureHeight,
                                                           float screenPixels, AssetQuality lowest)
{
    const uint32_t longest = (std::max)(textureWidth, textureHeight);
    if (!(screenPixels > 0.0f) || !std::isfinite(screenPixels) || longest == 0) {
        return 0;
    }
    const float ratio = static_cast<float>(longest) / (std::max)(screenPixels, 1.0f);
    if (ratio <= 1.0f) {
        return 0;
    }
    // 1 段の余裕: 拡大縮小や UV の繰り返しで画面上のテクセル密度は物体の大きさより高くなりがちで、
    // ぴったりの段を選ぶとぼけが目に見える。
    const int level = static_cast<int>(std::floor(std::log2(ratio))) - 1;
    return static_cast<AssetQuality>(std::clamp(level, 0, static_cast<int>(lowest)));
}

renderer::ResourceHandle<renderer::TextureTag> StreamedTextureResolver::ResolveGpu(
    renderer::ResourceManager& resources, std::string_view reference, float screenPixels)
{
    return ResolveGpu(resources, TextureReferenceKey(reference), screenPixels);
}

renderer::ResourceHandle<renderer::TextureTag> StreamedTextureResolver::ResolveGpu(
    renderer::ResourceManager& resources, const TextureReferenceKey& reference, float screenPixels)
{
    if (reference.text.empty()) {
        return {};
    }
    Entry* entry = Acquire(reference);
    if (!entry) {
        if (m_missPolicy == MissPolicy::Placeholder) {
            return resources.Textures().GetWhite();
        }
        TextureImportSettings settings;
        const bool flipGreen = GetCachedTextureImportSettings(reference.text, settings)
            && settings.flipGreen;
        return resources.Textures().Load(reference.text, flipGreen);
    }
    // 同じテクスチャを貼った物体のうち最も大きく映るものに合わせる。1 つでも大きさ不明なら最高品質。
    if (!(screenPixels > 0.0f) || !std::isfinite(screenPixels)) {
        entry->screenSizeKnown = false;
    }
    else {
        entry->maxScreenPixels = (std::max)(entry->maxScreenPixels, screenPixels);
    }
    const TextureAsset* asset = Complete(*entry);
    return asset ? asset->gpuHandle : resources.Textures().GetWhite();
}

const TextureAsset* StreamedTextureResolver::ResolveAsset(renderer::ResourceManager& /*resources*/,
                                                          std::string_view reference)
{
    if (reference.empty()) {
        return nullptr;
    }
    Entry* entry = Acquire(TextureReferenceKey(reference));
    if (entry) {
        entry->screenSizeKnown = false;
    }
    return entry ? Complete(*entry) : nullptr;
}

uint64_t StreamedTextureResolver::ResolveContentRevision(renderer::ResourceManager& resources, std::string_view reference)
{
    if (!ResolveAsset(resources, reference)) {
        return 0;
    }
    Entry* entry = Acquire(TextureReferenceKey(reference));
    return entry ? AssetStreamer::Engine().GetStatus(entry->lease.Handle()).publishedRevision : 0;
}
renderer::ResourceHandle<renderer::TextureTag> StreamedTextureResolver::ResolveGpuWithSourceSize(
    renderer::ResourceManager& resources, std::string_view reference,
    uint32_t& outSourceWidth, uint32_t& outSourceHeight)
{
    outSourceWidth = 0;
    outSourceHeight = 0;
    renderer::ResourceHandle<renderer::TextureTag> handle;
    if (const TextureAsset* asset = ResolveAsset(resources, reference)) {
        handle = asset->gpuHandle;
        outSourceWidth = asset->sourceWidth;
        outSourceHeight = asset->sourceHeight;
    } else {
        handle = ResolveGpu(resources, reference);
    }
    if ((outSourceWidth == 0 || outSourceHeight == 0) && resources.Get(handle) != nullptr) {
        outSourceWidth = resources.Get(handle)->GetSourceWidth();
        outSourceHeight = resources.Get(handle)->GetSourceHeight();
    }
    return handle;
}

std::size_t StreamedTextureResolver::PendingTextureCountThisFrame() const
{
    const auto& streamer = AssetStreamer::Engine();
    std::size_t pending = 0;
    for (const auto& item : m_entries) {
        const Entry& entry = item.second;
        // 前の画面で使った画像と、公開済みの画像のミップ更新は起動を止めない。
        if (entry.lastUsedFrame != m_frame || streamer.TryGet(entry.lease.Handle())) {
            continue;
        }

        // 失敗やキャンセルには待てば届く実体がない。通常の代替表示に任せる。
        switch (streamer.GetStatus(entry.lease.Handle()).state) {
        case AssetLoadState::Queued:
        case AssetLoadState::Decoding:
        case AssetLoadState::WaitingDependencies:
        case AssetLoadState::UploadQueued:
        case AssetLoadState::Uploading:
            ++pending;
            break;
        default:
            break;
        }
    }
    return pending;
}

void StreamedTextureResolver::EndFrame()
{
    AssetStreamer& streamer = AssetStreamer::Engine();
    for (auto& [reference, entry] : m_entries) {
        // このフレームに引かれたものだけ決め直す。引かれなかったものは直前の品質のまま猶予を待つ。
        if (entry.lastUsedFrame == m_frame) {
            AssetQuality quality = 0;
            if (entry.screenSizeKnown) {
                if (const TextureAsset* asset = streamer.TryGet(entry.lease.Handle()); asset
                    && asset->settings.mipmaps
                    && GetTextureTypeTraits(asset->settings.type).mipStreamable) {
                    // 品質段は、最大辺に収めて縮めた後の画像を半分ずつにしたもの。元画像の大きさで選ぶと、縮めた分をもう一度落とす。
                    const renderer::TextureExtent loaded = renderer::FitTextureExtent(
                        { asset->sourceWidth, asset->sourceHeight }, asset->settings.maxSize);
                    quality = QualityForScreenSize(loaded.width, loaded.height,
                                                   entry.maxScreenPixels, kAutoQualityLowest);
                    if (quality != 0 && !renderer::SupportsAutomaticTextureMips(asset->sourcePath)) {
                        quality = 0;
                    }
                }
            }
            if (quality != entry.appliedQuality) {
                entry.lease.SetDesiredQuality(quality);
                entry.appliedQuality = quality;
            }
        }
        else if (m_transientSession && !entry.transient) {
            // 一時シーンを表示したフレームは、裏にある編集シーンの未使用期間に数えない。
            ++entry.lastUsedFrame;
        }
        entry.maxScreenPixels = 0.0f;
        entry.screenSizeKnown = true;
    }

    ++m_frame;
    if (m_releaseAfterFrames == 0) {
        return;
    }
    for (auto it = m_entries.begin(); it != m_entries.end(); ) {
        if (m_frame - it->second.lastUsedFrame > m_releaseAfterFrames) {
            it = m_entries.erase(it);
        }
        else {
            ++it;
        }
    }
}

void StreamedTextureResolver::BeginTransientSession()
{
    AssetStreamer::Engine().BeginTransientSession();
    m_transientSession = true;
}

void StreamedTextureResolver::EndTransientSession()
{
    if (!m_transientSession) {
        return;
    }

    // 描画用の最終利用権がここで返る。編集時から使っている同じ画像はそのまま残す。
    m_transientSession = false;
    std::erase_if(m_entries, [](const auto& item) { return item.second.transient; });
    AssetStreamer::Engine().EndTransientSession();
}

void StreamedTextureResolver::Reset()
{
    m_transientSession = false;
    m_entries.clear();
}

} // namespace fbzz::asset
