/// @file    IblImporter.cpp
/// @brief   .ibl バイナリ → IblAsset (4 つの DDS を GPU にロード)。
/// @author  Hasegawa Jin
/// @date    2026-06-23
#include <Engine/Asset/Lighting/IblImporter.hpp>
#include <Engine/Asset/Storage/BinaryReader.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <filesystem>
#include <cstring>

namespace fbzz::asset {

std::unique_ptr<IblAsset> IblImporter::Import(
    const std::string&         absPath,
    renderer::ResourceManager* resources)
{
    if (!resources) {
        FBZZ_LOG_WARN("IblImporter: ResourceManager is null [%s]", absPath.c_str());
        return nullptr;
    }

    BinaryReader reader;
    if (!reader.Open(absPath)) {
        FBZZ_LOG_ERROR("IblImporter: cannot open the file [%s]", absPath.c_str());
        return nullptr;
    }

    FzIblHeader header{};
    if (!reader.ReadBytes(&header, sizeof(header))) {
        FBZZ_LOG_ERROR("IblImporter: failed to read the header [%s]", absPath.c_str());
        return nullptr;
    }

    // マジック検証
    if (std::strncmp(header.magic, "FZIBL", 5) != 0) {
        FBZZ_LOG_ERROR("IblImporter: invalid magic number [%s]", absPath.c_str());
        return nullptr;
    }

    // DDS パスは .ibl と同一ディレクトリからの相対パスで格納されている
    namespace fs = std::filesystem;
    const fs::path dir = util::path_util::FromUtf8(absPath).parent_path();

    auto resolve = [&](const char* rel) -> std::string {
        return util::path_util::ToUtf8(dir / util::path_util::FromUtf8(rel));
    };

    const std::string envPath      = resolve(header.envCubemapPath);
    const std::string irrPath      = resolve(header.irradiancePath);
    const std::string prefilterPath = resolve(header.prefilteredPath);
    const std::string brdfPath     = resolve(header.brdfLutPath);

    auto asset = std::make_unique<IblAsset>();
    asset->prefilteredMipCount = header.prefilteredMipCount;

    auto& streamer = AssetStreamer::Engine();
    const auto load = [&](size_t index, const std::string& path) {
        auto& lease = asset->textureLeases[index];
        lease = streamer.Request<TextureAsset>(path);
        if (!lease.IsHeld() || !streamer.CompleteNow(lease.Handle())) {
            return renderer::ResourceHandle<renderer::TextureTag>{};
        }
        const auto* texture = streamer.TryGet(lease.Handle());
        return texture ? texture->gpuHandle : renderer::ResourceHandle<renderer::TextureTag>{};
    };
    asset->environmentCubemap = load(0, envPath);
    asset->irradianceCubemap = load(1, irrPath);
    asset->prefilteredCubemap = load(2, prefilterPath);
    asset->brdfLut = load(3, brdfPath);

    if (!asset->IsValid()) {
        FBZZ_LOG_WARN("IblImporter: some DDS loads failed [%s]", absPath.c_str());
    }

    return asset;
}

} // namespace fbzz::asset
