/// @file    TextureStreamChannel.cpp
/// @brief   TextureAsset の非同期経路。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#include <Engine/Asset/Streaming/TextureStreamChannel.hpp>
#include "TextureCompressionQueue.hpp"
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/Streaming/AssetStreamChannel.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <filesystem>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::asset {

namespace {

/// @brief 生画像と G 反転画像の品質段を別々に追跡する。
std::string TextureVariantKey(const std::string& sourcePath, bool flipGreen)
{
    return flipGreen ? sourcePath + "|flipGreen" : sourcePath;
}

/// @brief メインスレッドで確定させた import 設定と、GPU 実体が既にあるかの判定。
struct TextureJobContext final : AssetJobContext {
    TextureImportSettings settings; ///< メインスレッドで確定した import 設定。
    renderer::TextureMipSettings mipSettings; ///< settings から取り出した、最大辺・ミップ生成・圧縮の設定。
    bool gpuAlreadyResident = false; ///< 同じ画像が同じ品質で ResourceManager に載っていれば画素は要らない (転送もしない)。
    std::string cachePath; ///< 品質段キャッシュ (.fztc) の場所と、元画像の世代。場所が空ならキャッシュを使わない。
    uint64_t    sourceStamp = 0; ///< 元画像の世代。キャッシュが古いかの判定に使う。
    std::string packagedCachePath; ///< パッケージ済みキャッシュのパス。
};

struct DecodedTexture final : IDecodedAsset {
    std::string                   sourcePath; ///< 元画像のパス。
    TextureImportSettings         settings; ///< デコードに使った import 設定。
    std::shared_ptr<renderer::DecodedTextureMips> pixels = std::make_shared<renderer::DecodedTextureMips>(); ///< デコードした画素。GPU 実体を作る描画スレッドと共有する。
    AssetQuality                  quality = 0; ///< デコードした品質段。
    bool nativeUpload = false; ///< true ならデコードせず GPU へ直接アップロードする。

    [[nodiscard]] std::size_t CpuBytes() const override { return pixels->ByteSize(); }
};

struct TextureCandidate final : AssetCandidate<TextureAsset> {
    bool         ownsGpuHandle = false; ///< Textures().BeginUpload で作った実体か。パスキャッシュの既存を借りただけなら返さない。
    std::uint64_t queuedUpload = 0; ///< Textures().QueueUpload の番号。公開するか捨てるまで持つ。0 なら使っていない。
    bool         nativeUpload = false; ///< true ならデコードせず GPU へ直接アップロードした実体。
    AssetQuality quality = 0; ///< 候補の品質段。
};

class TextureStreamChannel final : public AssetStreamChannel<TextureAsset> {
public:
    explicit TextureStreamChannel(renderer::ResourceManager& resources) : m_resources(resources) {}

    [[nodiscard]] bool SupportsQuality() const override { return true; }
    [[nodiscard]] AssetQuality LowestQuality() const override { return texturecache::LOWEST_QUALITY; }

    [[nodiscard]] bool LoadImmediately(RawAssetHandle handle, const std::string& key) override
    {
        AssetJobInput input;
        std::string error;
        if (!Snapshot(key, input, error)) {
            return false;
        }
        const auto& context = static_cast<const TextureJobContext&>(*input.context);
        renderer::DecodedTextureMips pixels;
        if (context.gpuAlreadyResident || !ReadCachedPixels(context, 0, pixels)) {
            return AssetStreamChannel<TextureAsset>::LoadImmediately(handle, key);
        }
        if (context.settings.flipGreen) {
            renderer::FlipTextureGreen(pixels);
        }
        std::vector<renderer::TextureMipData> mips;
        if (!pixels.ToMipData(mips)) {
            return false;
        }
        const auto uploaded = m_resources.Textures().CreateWithMips(mips.data(), static_cast<uint32_t>(mips.size()));
        if (!uploaded.IsValid()) {
            return false;
        }
        RememberSourceSize(uploaded, pixels);
        auto texture = std::make_unique<TextureAsset>();
        texture->sourcePath = input.resolvedPath;
        texture->settings = context.settings;
        texture->sourceWidth = pixels.sourceWidth;
        texture->sourceHeight = pixels.sourceHeight;
        texture->gpuHandle = m_resources.Textures().Publish(input.resolvedPath, uploaded,
                                                        context.settings.flipGreen);
        return AssetStore<TextureAsset>::Get().Replace(Typed(handle), std::move(texture));
    }

    /// @note .meta の読み取りもここで行う。ワーカーへは確定した設定だけを渡す。
    [[nodiscard]] bool Snapshot(const std::string& key, AssetJobInput& out, std::string& outError) override
    {
        std::string sourcePath;
        if (!TexDescSerializer::ResolveSourcePath(AssetManager::ResolveAssetPath(key), sourcePath)
            || sourcePath.empty()) {
            outError = "Cannot resolve the texture source image: " + key;
            return false;
        }

        auto context = std::make_shared<TextureJobContext>();
        TextureAsset scratch;
        const std::string metaPath = MetaSidecarPath(sourcePath);
        bool settingsLoaded = false;
        if (util::file_io::Exists(metaPath)) {
            TexDescSerializer serializer;
            settingsLoaded = serializer.Load(metaPath, scratch);
        }
        context->settings = settingsLoaded
            ? scratch.settings
            : DefaultSettingsForType(GuessTextureType(util::path_util::GetFilename(sourcePath)));
        context->mipSettings = ToTextureMipSettings(context->settings, sourcePath);
        context->gpuAlreadyResident = IsResidentAtQuality(sourcePath, out.quality,
                                                          context->settings.flipGreen);

        // 元画像の世代はここで決める。ワーカーが読む間にファイルが差し替わっても、古い世代で書いた
        // キャッシュは次の Snapshot で食い違って捨てられる。
        {
            const std::string cacheDir = AssetManager::StreamCacheDir();
            std::error_code error;
            const auto path = util::path_util::FromUtf8(sourcePath);
            const auto size = std::filesystem::file_size(path, error);
            const auto writeTime = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(path, error);
            if (!error) {
                if (!cacheDir.empty()) {
                    context->cachePath = cacheDir + "/" + texturecache::CacheFileName(sourcePath);
                }
                context->packagedCachePath = sourcePath + ".fztc";
                context->sourceStamp = texturecache::MakeSourceStamp(
                    static_cast<uint64_t>(size), static_cast<int64_t>(writeTime.time_since_epoch().count()),
                    context->mipSettings);
            }
        }

        out.resolvedPath = std::move(sourcePath);
        out.context = std::move(context);
        return true;
    }

    [[nodiscard]] AssetDecodeResult Decode(const AssetJobInput& input) override
    {
        AssetDecodeResult result;
        const auto& context = static_cast<const TextureJobContext&>(*input.context);
        auto decoded = std::make_unique<DecodedTexture>();
        decoded->sourcePath = input.resolvedPath;
        decoded->settings = context.settings;
        decoded->quality = input.quality;
        decoded->nativeUpload = renderer::RequiresNativeTextureUpload(input.resolvedPath);
        if (!context.gpuAlreadyResident && !decoded->nativeUpload && !DecodePixels(input, context, *decoded->pixels, result.message)) {
            result.error = AssetLoadError::DecodeFailed;
            return result;
        }
        if (!context.gpuAlreadyResident && context.settings.flipGreen) {
            renderer::FlipTextureGreen(*decoded->pixels);
        }
        result.decoded = std::move(decoded);
        return result;
    }

    /// @brief 配布用、開発用の順に品質段キャッシュを探し、要る段だけを読む。
    [[nodiscard]] static bool ReadCachedPixels(const TextureJobContext& context, AssetQuality quality,
                                               renderer::DecodedTextureMips& out)
    {
        const auto read = [&](const std::string& path) {
            return !path.empty()
                && texturecache::ReadQuality(path, context.sourceStamp, quality, out, nullptr, context.mipSettings.maxSize);
        };
        return read(context.packagedCachePath) || read(context.cachePath);
    }

    /// @brief ワーカー: 品質段キャッシュから要る段だけを読む。無ければ元画像を全体展開してキャッシュを作る。
    /// @note 元画像の展開、最大辺に収める縮小、ミップ生成は、同期経路と共通の DecodeTextureFileRGBA8 / PrepareTextureMipmaps を通す。
    /// @note 圧縮する画像は、今回は RGBA8 のまま表示に回し、圧縮済みのキャッシュは別スレッドで作る。
    bool DecodePixels(const AssetJobInput& input, const TextureJobContext& context,
                      renderer::DecodedTextureMips& out, std::string& outError)
    {
        if (ReadCachedPixels(context, input.quality, out)) {
            return true;
        }
        renderer::DecodedTextureMips full;
        if (!renderer::DecodeTextureFileRGBA8(input.resolvedPath, full, &outError)
            || !renderer::PrepareTextureMipmaps(input.resolvedPath, full, context.mipSettings, &outError)) {
            return false;
        }

        const bool needsCompression = context.mipSettings.format != renderer::TexturePixelFormat::RGBA8;
        if (!context.cachePath.empty() && needsCompression) {
            // 圧縮を待つと画像が何十秒も出ない。RGBA8 を先に見せ、次の読み込みから圧縮済みのキャッシュに替える。
            m_compression.Request({ input.resolvedPath, context.cachePath, context.sourceStamp, context.mipSettings });
        }
        else if (!context.cachePath.empty()
            && !texturecache::Write(context.cachePath, context.sourceStamp, full, texturecache::LOWEST_QUALITY)) {
            // 任意のキャッシュ処理に失敗しても、正常にデコード済みの元画像のテクスチャは利用できるようにする。
            FBZZ_LOG_WARN("TextureStreamChannel: cache write failed source='%s' cache='%s'; using decoded pixels",
                input.resolvedPath.c_str(), context.cachePath.c_str());
        }
        out = texturecache::SelectQuality(full, input.quality);
        return true;
    }

    [[nodiscard]] renderer::ResourceEpoch DeviceEpoch() const override { return m_resources.Lifetime().CurrentEpoch(); }

    [[nodiscard]] std::unique_ptr<IAssetCandidate> BeginUpload(
        IDecodedAsset& decoded, std::uint64_t& outToken, std::string& outError) override
    {
        auto& texture = static_cast<DecodedTexture&>(decoded);
        outToken = 0;
        auto candidate = std::make_unique<TextureCandidate>();
        candidate->quality = texture.quality;
        candidate->asset = std::make_unique<TextureAsset>();
        candidate->asset->sourcePath = texture.sourcePath;
        candidate->asset->settings = texture.settings;
        candidate->asset->sourceWidth = texture.pixels->sourceWidth;
        candidate->asset->sourceHeight = texture.pixels->sourceHeight;
        if (texture.nativeUpload) {
            // ネイティブ形式は Publish 時にロードする。キャンセル可能な候補から共有パスキャッシュへ先に公開しない。
            candidate->nativeUpload = true;
            return candidate;
        }

        // ワーカーが動いている間に同期 Textures().Load が同じ品質で読んでいれば、その実体を使う。
        if (IsResidentAtQuality(texture.sourcePath, texture.quality, texture.settings.flipGreen)) {
            candidate->asset->gpuHandle = m_resources.Textures().FindCached(
                texture.sourcePath, texture.settings.flipGreen);
            if (candidate->asset->sourceWidth == 0) {
                if (const renderer::ITexture* resident = m_resources.Get(candidate->asset->gpuHandle)) {
                    candidate->asset->sourceWidth = resident->GetSourceWidth();
                    candidate->asset->sourceHeight = resident->GetSourceHeight();
                }
            }
            return candidate;
        }

        std::vector<renderer::TextureMipData> mips;
        if (!texture.pixels->ToMipData(mips)) {
            outError = "There are no decoded pixels: " + texture.sourcePath;
            return nullptr;
        }
        // 描画スレッドがあれば、そこで作る。走行中に品質を替えるたびに、ゲームの更新を止めないため。
        candidate->queuedUpload = m_resources.Textures().QueueUpload(texture.pixels);
        if (candidate->queuedUpload != 0) {
            outToken = candidate->queuedUpload;
            return candidate;
        }
        candidate->asset->gpuHandle = m_resources.Textures().BeginUpload(
            mips.data(), static_cast<uint32_t>(mips.size()), outToken);
        if (!candidate->asset->gpuHandle.IsValid()) {
            outError = "Failed to submit the GPU transfer: " + texture.sourcePath;
            return nullptr;
        }
        candidate->ownsGpuHandle = true;
        RememberSourceSize(candidate->asset->gpuHandle, *texture.pixels);
        // 画素は公開まで残す。転送中にデバイスが作り直されたら、ここから転送し直す。
        return candidate;
    }

    [[nodiscard]] bool IsUploadComplete(std::uint64_t token) const override
    {
        return m_resources.Textures().IsUploadComplete(token);
    }

    [[nodiscard]] renderer::UploadStatus GetUploadStatus(std::uint64_t token) const override
    {
        return m_resources.Textures().GetUploadStatus(token);
    }

    /// @note 描画スレッドで作った実体だけが、公開のときに描画スレッドの区切りを必要とする。
    [[nodiscard]] bool CanPublish(const IAssetCandidate& candidate) const override
    {
        const auto& texture = static_cast<const TextureCandidate&>(candidate);
        return texture.queuedUpload == 0 || m_resources.Textures().CanPublishWithoutWaiting();
    }

    void SubmitQueuedUploads() override { m_resources.Textures().SubmitQueuedUploads(); }

    [[nodiscard]] bool Publish(RawAssetHandle handle, IAssetCandidate& candidate) override
    {
        auto& texture = static_cast<TextureCandidate&>(candidate);
        if (!texture.asset) {
            return false;
        }
        if (texture.nativeUpload) {
            // キューブと HDR は RGBA8 に潰さず既存形式で転送する。利用権が寿命を守るため固定しない。
            texture.asset->gpuHandle = m_resources.Textures().LoadUnpinned(
                texture.asset->sourcePath, texture.asset->settings.flipGreen);
            const auto* native = m_resources.Get(texture.asset->gpuHandle);
            if (!native) {
                return false;
            }
            texture.asset->sourceWidth = native->GetSourceWidth();
            texture.asset->sourceHeight = native->GetSourceHeight();
        }
        if (texture.queuedUpload != 0 && !PublishQueued(handle, texture)) {
            return false;
        }
        if (texture.ownsGpuHandle) {
            const auto uploaded = texture.asset->gpuHandle;
            const TextureAsset* current = TypedGet(handle);
            bool adopted = false;
            if (current && current->settings.flipGreen == texture.asset->settings.flipGreen
                && m_resources.Get(current->gpuHandle) != nullptr
                && m_resources.Textures().ReplaceContents(current->gpuHandle, uploaded)) {
                // 品質変更・再読み込み: 配ってあるハンドルはそのまま、中身だけ新しい実体へ移る。
                texture.asset->gpuHandle = current->gpuHandle;
                adopted = true;
            } else {
                // パスキャッシュへ載せた時点で所有は ResourceManager へ移る (同期経路と同じ)。
                // 既に同期経路の実体が載っていればそちらが正で、こちらの転送物は返される。
                texture.asset->gpuHandle = m_resources.Textures().Publish(
                    texture.asset->sourcePath, uploaded, texture.asset->settings.flipGreen);
                adopted = texture.asset->gpuHandle == uploaded;
            }
            texture.ownsGpuHandle = false;
            RememberResidentQuality(texture, adopted);
        }
        return AssetStreamChannel<TextureAsset>::Publish(handle, candidate);
    }

    void Discard(IAssetCandidate& candidate, bool deviceStillValid) override
    {
        auto& texture = static_cast<TextureCandidate&>(candidate);
        // 転送中でも Release してよい。GPU 実体の返却はバックエンドのフェンス管理が遅らせる。
        // デバイスが作り直された後のハンドルは既に無効なので触らない。
        if (texture.ownsGpuHandle && deviceStillValid && texture.asset) {
            m_resources.Release(texture.asset->gpuHandle);
        }
        texture.ownsGpuHandle = false;
        // 描画スレッドが作っている途中でもよい。作り直された後の番号は、もう表に無い。
        m_resources.Textures().CancelQueued(texture.queuedUpload);
        texture.queuedUpload = 0;
    }

    [[nodiscard]] std::uint64_t EstimateResidentBytes(RawAssetHandle handle) const override
    {
        const TextureAsset* asset = TypedGet(handle);
        return asset ? m_resources.Textures().GetBytes(asset->gpuHandle) : 0;
    }

protected:
    /// @note 同じ GPU 実体を指す最後のスロットだけがパスと品質を返す。直接 Load の固定はその時点で確認する。
    [[nodiscard]] bool ReleaseResident(RawAssetHandle handle) override
    {
        const TextureAsset* asset = TypedGet(handle);
        if (!asset) {
            return true;
        }
        // 同じパスで別の世代が公開済みなら、古い CPU スロットだけを返す。
        auto& textures = m_resources.Textures();
        if (textures.FindCached(asset->sourcePath, asset->settings.flipGreen) != asset->gpuHandle) {
            return true;
        }

        // 元画像と .meta のような別名は GPU 実体を共有する。互いの退役を待たせず、
        // 別のスロットが残る間はパスキャッシュと常駐品質を維持する。
        for (const auto& slot : AssetStore<TextureAsset>::Get().slots) {
            if (slot.occupied && slot.asset && slot.asset.get() != asset
                && slot.asset->gpuHandle == asset->gpuHandle) {
                return true;
            }
        }
        if (!textures.EvictStreamed(asset->sourcePath, asset->settings.flipGreen)) {
            return false;
        }
        m_residentQuality.erase(TextureVariantKey(asset->sourcePath, asset->settings.flipGreen));
        return true;
    }

private:
    /// @brief 描画スレッドで作った実体を公開し、候補のハンドルを決める。
    /// @return 実体が無ければ false。
    [[nodiscard]] bool PublishQueued(RawAssetHandle handle, TextureCandidate& texture)
    {
        // 品質変更・再読み込みでは、配ってあるハンドルをそのままにして中身だけを差し替える。
        const TextureAsset* current = TypedGet(handle);
        const bool sameVariant = current && current->settings.flipGreen == texture.asset->settings.flipGreen;
        const auto target = sameVariant ? current->gpuHandle : renderer::ResourceHandle<renderer::TextureTag>::Null();
        bool adopted = false;
        texture.asset->gpuHandle = m_resources.Textures().PublishQueued(
            texture.queuedUpload, target, texture.asset->sourcePath, texture.asset->settings.flipGreen, adopted);
        if (!texture.asset->gpuHandle.IsValid()) {
            return false;
        }
        texture.queuedUpload = 0;
        RememberResidentQuality(texture, adopted);
        return true;
    }

    /// @brief パスキャッシュに載った実体の品質段を控える。
    /// @param[in] adopted この候補の実体が載ったか。先に載っていた同期経路の実体を使ったなら、控えを消して最高品質として扱う。
    void RememberResidentQuality(const TextureCandidate& texture, bool adopted)
    {
        const std::string variantKey = TextureVariantKey(texture.asset->sourcePath, texture.asset->settings.flipGreen);
        if (adopted) {
            m_residentQuality[variantKey] = texture.quality;
        }
        else {
            m_residentQuality.erase(variantKey);
        }
    }

    /// @brief 転送したテクスチャに、縮める前の画像の大きさを控える。
    /// @note 同じ画像を同期 Load で引いた側も、Sprite の矩形を元の大きさで換算できるようにする。
    void RememberSourceSize(renderer::ResourceHandle<renderer::TextureTag> handle, const renderer::DecodedTextureMips& pixels)
    {
        if (renderer::ITexture* texture = m_resources.Get(handle)) {
            texture->SetSourceSize(pixels.sourceWidth, pixels.sourceHeight);
        }
    }

    /// @brief パスキャッシュの実体がその品質で作られたものか。同期経路で載ったものは最高品質として扱う。
    [[nodiscard]] bool IsResidentAtQuality(const std::string& sourcePath, AssetQuality quality,
                                           bool flipGreen) const
    {
        if (!m_resources.Textures().FindCached(sourcePath, flipGreen).IsValid()) {
            return false;
        }
        const auto it = m_residentQuality.find(TextureVariantKey(sourcePath, flipGreen));
        const AssetQuality resident = it != m_residentQuality.end() ? it->second : 0;
        return resident == quality;
    }

    renderer::ResourceManager& m_resources; ///< リソース管理。所有はしない。
    TextureCompressionQueue m_compression; ///< 圧縮済みキャッシュを裏で作る。複数のワーカーから依頼できる。
    std::unordered_map<std::string, AssetQuality> m_residentQuality; ///< この経路がパスキャッシュへ載せた実体の品質段。載っていなければ同期経路の最高品質。
};

} // namespace

std::shared_ptr<IAssetStreamChannel> CreateTextureStreamChannel(renderer::ResourceManager& resources)
{
    return std::make_shared<TextureStreamChannel>(resources);
}

} // namespace fbzz::asset
