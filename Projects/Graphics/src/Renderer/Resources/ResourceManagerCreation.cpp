/// @file    ResourceManagerCreation.cpp
/// @brief   ResourceManager の生成と読み込み: Create*・Load*・Reload*・Register*。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer の非公開生成 API を呼び、できた実体を登録簿 (各 ResourcePool) へ入れてハンドルを返す。
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "SkyLightingTextureBit.hpp"
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include "ResourceManagerLifetime.hpp"
#include "../Materials/MaterialTransferPayload.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/Renderer/Shaders/BuiltinShader.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Renderer/Resources/AssetPathService.hpp>
#include <cstdint>
#include <functional>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/RendererFactory.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <tuple>
#include <utility>

namespace fbzz::renderer {

namespace {
/// @note 表面宣言だけで標準 PBR と認定せず、実際にロードした PS に正規化可能な定数を要求する。
ShaderCapabilities LoadedShaderCapabilities(const IShader& shader, const std::string& path)
{
    if (IsErrorShader(path)) {
        ShaderCapabilities result;
        const bool skinned = path == ERROR_SKINNED_SHADER;
        result.vertex = skinned ? ShaderVertexContract::STANDARD_SKINNED : ShaderVertexContract::STANDARD_SURFACE;
        result.surface = ShaderSurfaceContract::UNLIT;
        result.opacity = ShaderOpacityContract::OPAQUE_OUTPUT;
        result.preview = skinned ? ShaderPreviewKind::SKINNED : ShaderPreviewKind::SURFACE;
        return result;
    }
    auto capabilities = ResolveShaderCapabilities(path);
    if (!capabilities.IsStandardPbr()) {
        return capabilities;
    }
    const auto& descriptor = shader.GetDescriptor();
    const auto matches = [&](std::string_view name, uint8_t columns) {
        const auto* variable = descriptor.FindVar(name);
        return variable && variable->IsWritable() && variable->varType == ShaderVarType::Float
            && variable->varClass == (columns == 1 ? ShaderVarClass::Scalar : ShaderVarClass::Vector)
            && variable->rows == 1 && variable->columns == columns && variable->elements == 0
            && variable->size == static_cast<uint32_t>(columns) * sizeof(float)
            && variable->offset <= descriptor.cbufferSize
            && static_cast<uint32_t>(columns) * sizeof(float) <= descriptor.cbufferSize - variable->offset;
    };
    if (!matches("albedo", 4) || !matches("metallic", 1) || !matches("roughness", 1)
        || !matches("uvTiling", 2) || !matches("uvOffset", 2) || !matches("alphaCutoff", 1)) {
        FBZZ_LOG_WARN("Shader capability contract does not match loaded constants: %s", path.c_str());
        return {};
    }
    return capabilities;
}
} // namespace

namespace {
/// @note Resolve an asset identity before the backend derives cache filenames; a derived GUID still identifies the original HLSL.
std::string ResolveShaderSource(const std::string& reference)
{
    if (!reference.starts_with("guid:")) {
        return reference;
    }
    const std::string source = ResolveAssetPath(reference);
    if (source.empty() || source.starts_with("guid:")) {
        FBZZ_LOG_ERROR("Shader asset reference is unresolved: %s", reference.c_str());
        return {};
    }
    return source;
}
} // namespace

ResourceHandle<ShaderTag> ResourceManager::LoadShader(std::string_view path)
{
    // LoadTexture と同様にパス区切りを統一し、大文字小文字の違いによる同一シェーダーの
    // 二重ロードを防ぐ。バックエンドの IShader 内部も同様に正規化する。
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    auto it = m_shaderCache.find(key);
    if (it != m_shaderCache.end()) {
        return it->second;
    }

    const std::string source = ResolveShaderSource(key);
    if (source.empty()) {
        return ResourceHandle<ShaderTag>::Null();
    }
    auto shader = m_renderer.CreateNativeShader(source);
    if (!shader) {
        FBZZ_LOG_ERROR("Shader load failed: %s", key.c_str());
        return ResourceHandle<ShaderTag>::Null();
    }

    // 0 バイトとして登録: シェーダーバイトコードの実サイズはバックエンドの内側にあり、
    // ITexture/IBuffer のように寸法から復元することもできない。
    const auto capabilities = LoadedShaderCapabilities(*shader, key);
    ResourceHandle<ShaderTag> handle = m_shaders.Insert(std::move(shader), 0, "Shader", __FILE__, __LINE__);
    m_shaderCache[key] = handle;
    m_shaderCapabilities[(static_cast<uint64_t>(handle.gen) << 32) | handle.id] = capabilities;
    return handle;
}

ResourceHandle<ShaderTag> ResourceManager::ReloadShader(std::string_view path)
{
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    auto it = m_shaderCache.find(key);
    if (it == m_shaderCache.end()) {
        return LoadShader(path);
    }

    const std::string source = ResolveShaderSource(key);
    if (source.empty()) {
        return it->second;
    }
    auto newShader = m_renderer.CreateNativeShader(source);
    if (!newShader) {
        FBZZ_LOG_ERROR("ReloadShader failed: %s", key.c_str());
        return it->second;
    }
    const auto capabilities = LoadedShaderCapabilities(*newShader, key);
    if (!m_renderer.PrepareShaderReload()) {
        FBZZ_LOG_WARN("ReloadShader: renderer rejected reload of %s", key.c_str());
        return it->second;
    }
    m_shaders.Replace(it->second, std::move(newShader));
    m_shaderCapabilities[(static_cast<uint64_t>(it->second.gen) << 32) | it->second.id] = capabilities;
    ++m_shaderVersion;
    return it->second;
}

bool ResourceManager::ReloadAllShaders()
{
    std::vector<std::pair<ResourceHandle<ShaderTag>, std::unique_ptr<IShader>>> pending;
    std::vector<ShaderCapabilities> capabilities;
    pending.reserve(m_shaderCache.size());
    for (const auto& [path, handle] : m_shaderCache) {
        const std::string source = ResolveShaderSource(path);
        if (source.empty()) {
            return false;
        }
        auto newShader = m_renderer.CreateNativeShader(source);
        if (!newShader) {
            FBZZ_LOG_WARN("ReloadAllShaders: failed to reload %s; keeping all previous shaders", path.c_str());
            return false;
        }
        capabilities.push_back(LoadedShaderCapabilities(*newShader, path));
        pending.emplace_back(handle, std::move(newShader));
    }
    if (pending.empty()) {
        return true;
    }
    if (!m_renderer.PrepareShaderReload()) {
        FBZZ_LOG_WARN("ReloadAllShaders: renderer rejected reload; keeping all previous shaders");
        return false;
    }
    std::size_t index = 0;
    for (auto& [handle, shader] : pending) {
        m_shaders.Replace(handle, std::move(shader));
        m_shaderCapabilities[(static_cast<uint64_t>(handle.gen) << 32) | handle.id] = capabilities[index++];
    }
    ++m_shaderVersion;
    FBZZ_LOG_INFO("ResourceManager: %zu shader(s) hot-reloaded", pending.size());
    return true;
}

ResourceHandle<TextureTag> ResourceManager::LoadTexture(std::string_view path, bool flipGreen)
{
    return m_textureCache.Load(path, true, flipGreen);
}

ResourceHandle<TextureTag> ResourceManager::LoadTextureUnpinned(std::string_view path, bool flipGreen)
{
    return m_textureCache.Load(path, false, flipGreen);
}

ResourceHandle<TextureTag> ResourceManager::ReloadTexture(std::string_view path, bool flipGreen)
{
    return m_textureCache.Reload(path, flipGreen);
}

std::size_t ResourceManager::EvictTexture(std::string_view path)
{
    return m_textureCache.Evict(path);
}

ResourceHandle<TextureTag> ResourceManager::CreateTexture(const uint8_t* rgba, uint32_t width, uint32_t height,
                                                          Where where)
{
    auto texture = m_renderer.CreateNativeTextureFromData(rgba, width, height);
    if (!texture) {
        FBZZ_LOG_ERROR("ResourceManager::CreateTexture failed (%ux%u)", width, height);
        return ResourceHandle<TextureTag>::Null();
    }
    // サイズを先に控える理由: 引数の評価順は未規定で、std::move した後に
    // *texture を読むと空のポインタを参照しうる。
    const std::size_t bytes = EstimateTextureBytes(*texture);
    return m_textures.Insert(std::move(texture), bytes, "TextureFromData", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> ResourceManager::CreateTextureWithMips(
    const TextureMipData* mips, uint32_t mipCount, Where where)
{
    auto texture = m_renderer.CreateNativeTextureFromDataMips(mips, mipCount);
    if (!texture) {
        FBZZ_LOG_ERROR("ResourceManager::CreateTextureWithMips failed (%u 段)", mipCount);
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateTextureBytes(*texture);
    return m_textures.Insert(std::move(texture), bytes, "TextureFromDataMips", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> ResourceManager::BeginTextureUpload(
    const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken, Where where)
{
    outUploadToken = 0;
    auto texture = m_renderer.CreateNativeTextureFromDataMipsAsync(mips, mipCount, outUploadToken);
    if (!texture) {
        FBZZ_LOG_ERROR("ResourceManager::BeginTextureUpload failed (%u 段)", mipCount);
        outUploadToken = 0;
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateTextureBytes(*texture);
    return m_textures.Insert(std::move(texture), bytes, "TextureStreamed", where.file_name(), static_cast<int>(where.line()));
}

bool ResourceManager::IsUploadComplete(uint64_t uploadToken) const
{
    return GetUploadStatus(uploadToken) == UploadStatus::COMPLETE;
}

UploadStatus ResourceManager::GetUploadStatus(uint64_t uploadToken) const
{
    return uploadToken == 0 ? UploadStatus::COMPLETE : m_renderer.GetUploadStatus(uploadToken);
}

ResourceHandle<TextureTag> ResourceManager::FindCachedTexture(std::string_view path, bool flipGreen) const
{
    return m_textureCache.Find(path, flipGreen);
}

ResourceHandle<TextureTag> ResourceManager::PublishTexture(std::string_view path, ResourceHandle<TextureTag> uploaded,
                                                            bool flipGreen)
{
    return m_textureCache.Publish(path, uploaded, flipGreen);
}

bool ResourceManager::ReplaceTextureContents(ResourceHandle<TextureTag> target, ResourceHandle<TextureTag> uploaded)
{
    if (target == uploaded || Get(target) == nullptr || Get(uploaded) == nullptr) {
        return false;
    }
    const auto previousVersion = Get(target)->GetContentVersion();
    std::unique_ptr<ITexture> texture = m_textures.Take(uploaded);
    texture->AdoptContentVersion(previousVersion);
    const std::size_t bytes = EstimateTextureBytes(*texture);
    // 旧実体はここで破棄される。DX12Texture のデストラクタが資源と bindless 枠をフェンス付きで返すので、
    // このフレームまでに記録した描画は旧実体を読み終えてから回収される。新しい実体の枠は次に
    // 添字を引いたときに新しく割り当たる (公開中の枠を上書きしない)。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    m_textures.Replace(target, std::move(texture), bytes);
    return true;
}

bool ResourceManager::EvictStreamedTexture(std::string_view path, bool flipGreen)
{
    return m_textureCache.EvictStreamed(path, flipGreen);
}

ResourceHandle<TextureTag> ResourceManager::CreateTexture3D(
    const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth, Where where)
{
    auto texture = m_renderer.CreateNativeTexture3DFromData(rgba, width, height, depth);
    if (!texture) {
        FBZZ_LOG_ERROR("ResourceManager::CreateTexture3D failed (%ux%ux%u)", width, height, depth);
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateTextureBytes(*texture);
    return m_textures.Insert(std::move(texture), bytes, "Texture3DFromData", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<BufferTag> ResourceManager::CreateVertexBuffer(const void* data, size_t bytes, uint32_t stride,
                                                              Where where)
{
    ResourceHandle<BufferTag> handle = m_buffers.Insert(
        m_renderer.CreateNativeVertexBuffer(data, bytes, stride), bytes,
        "VertexBuffer", where.file_name(), static_cast<int>(where.line()));
    RegisterBufferMetadata(handle, bytes, stride, data != nullptr && bytes != 0, false, false);
    return handle;
}

ResourceHandle<BufferTag> ResourceManager::CreateGpuWritableVertexBuffer(size_t bytes, uint32_t stride,
                                                                         Where where)
{
    ResourceHandle<BufferTag> handle = m_buffers.Insert(
        m_renderer.CreateNativeGpuWritableVertexBuffer(bytes, stride), bytes,
        "GpuWritableVertexBuffer", where.file_name(), static_cast<int>(where.line()));
    RegisterBufferMetadata(handle, bytes, stride, false, true, false);
    return handle;
}

ResourceHandle<BufferTag> ResourceManager::CreateIndexBuffer(const void* data, uint32_t count, Where where)
{
    const size_t sizeBytes = static_cast<size_t>(count) * sizeof(uint32_t);
    ResourceHandle<BufferTag> handle = m_buffers.Insert(
        m_renderer.CreateNativeIndexBuffer(data, count), sizeBytes,
        "IndexBuffer", where.file_name(), static_cast<int>(where.line()));
    RegisterBufferMetadata(handle, sizeBytes, sizeof(uint32_t), data != nullptr && count != 0,
                           false, true);
    return handle;
}

ResourceHandle<ConstantBufferTag> ResourceManager::CreateConstantBuffer(size_t sizeBytes, Where where)
{
    return m_constantBuffers.Insert(m_renderer.CreateNativeConstantBuffer(sizeBytes), sizeBytes,
                                    "ConstantBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<PipelineStateTag> ResourceManager::CreatePipelineState(const PipelineStateDesc& desc, Where where)
{
    // PSO は状態の束で、専有メモリと呼べる実体を持たない。
    return m_pipelineStates.Insert(m_renderer.CreateNativePipelineState(desc), 0,
                                   "PipelineState", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<RenderTargetTag> ResourceManager::CreateRenderTarget(uint32_t width, uint32_t height, uint32_t colorCount,
                                                                    Where where)
{
    return CreateRenderTarget(width, height, RenderTargetDesc{ colorCount, Format::RGBA16F, true }, where);
}

ResourceHandle<RenderTargetTag> ResourceManager::CreateRenderTarget(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc,
                                                                    Where where)
{
    const uint32_t colorCount = desc.colorCount;
    auto rt = m_renderer.CreateNativeRenderTarget(width, height, desc);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }

    std::vector<ResourceHandle<TextureTag>> colors;
    colors.reserve(colorCount);
    for (uint32_t i = 0; i < colorCount; ++i) {
        auto colorTexture = m_renderer.CreateNativeTextureFromRenderTarget(
            *rt,
            i,
            RenderTargetTextureKind::Color);
        const std::size_t colorBytes = colorTexture ? EstimateTextureBytes(*colorTexture) : 0;
        colors.push_back(m_textures.Insert(std::move(colorTexture), colorBytes,
                                           "RenderTargetColorTexture", where.file_name(), static_cast<int>(where.line())));
    }

    // 深度を持たない RT では SRV も作らない。GetDepthTexture は無効ハンドルを返し、
    // 束縛しようとした側で «読めない» ことが分かる。
    ResourceHandle<TextureTag> depth = ResourceHandle<TextureTag>::Null();
    if (desc.withDepth) {
        auto depthTexture = m_renderer.CreateNativeTextureFromRenderTarget(
            *rt,
            0,
            RenderTargetTextureKind::Depth);
        const std::size_t depthBytes = depthTexture ? EstimateTextureBytes(*depthTexture) : 0;
        depth = m_textures.Insert(std::move(depthTexture), depthBytes,
                                  "RenderTargetDepthTexture", where.file_name(), static_cast<int>(where.line()));
    }

    // 0 バイトとして登録: RT のメモリは上で登録した色/深度テクスチャ側に計上済みで、
    // ここでも数えると同じ実体を二重に積む。
    ResourceHandle<RenderTargetTag> handle =
        m_renderTargets.Insert(std::move(rt), 0, "RenderTarget", where.file_name(), static_cast<int>(where.line()));
    const uint64_t key = Key(handle);
    m_renderTargetColors[key] = std::move(colors);
    m_renderTargetDepths[key] = depth;
    return handle;
}

ResourceHandle<RenderTargetTag> ResourceManager::CreateCubemapRenderTarget(uint32_t size, uint32_t mipCount,
                                                                           Where where)
{
    auto rt = m_renderer.CreateNativeCubemapRenderTarget(size, mipCount);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }

    // Cube の色 SRV は通常 RT と同じ解放経路で管理し、face 描画用の内部 depth は backend が所有する。
    // 内部 depth は公開 SRV として登録しないため、GetDepthTexture は無効ハンドルを返す。
    std::vector<ResourceHandle<TextureTag>> colors;
    if (auto cubeTex = m_renderer.CreateNativeCubeTextureFromRenderTarget(*rt)) {
        // 6 面ぶん。GetWidth/GetHeight は 1 面の寸法しか返さない。
        const std::size_t cubeBytes = EstimateTextureBytes(*cubeTex) * 6u;
        colors.push_back(m_textures.Insert(std::move(cubeTex), cubeBytes,
                                           "CubemapRenderTargetTexture", where.file_name(), static_cast<int>(where.line())));
    }

    ResourceHandle<RenderTargetTag> handle =
        m_renderTargets.Insert(std::move(rt), 0, "CubemapRenderTarget", where.file_name(), static_cast<int>(where.line()));
    m_renderTargetColors[Key(handle)] = std::move(colors);
    return handle;
}

ResourceHandle<TextureTag> ResourceManager::CreateComputeTexture(uint32_t width, uint32_t height, Where where)
{
    return m_textures.Insert(m_renderer.CreateNativeComputeTexture(width, height),
                             // RGBA16F
                             static_cast<std::size_t>(width) * height * 8u,
                             "ComputeTexture", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> ResourceManager::CreateComputeTexture3D(
    uint32_t width, uint32_t height, uint32_t depth, Where where)
{
    auto texture = m_renderer.CreateNativeComputeTexture3D(width, height, depth);
    if (!texture) {
        FBZZ_LOG_WARN("CreateComputeTexture3D: backend does not support 3D compute textures (%ux%ux%u)",
                      width, height, depth);
        return ResourceHandle<TextureTag>::Null();
    }
    // RGBA16F
    const std::size_t bytes = EstimateTextureBytes(*texture, 8u);
    return m_textures.Insert(std::move(texture), bytes, "ComputeTexture3D", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> ResourceManager::CreateDynamicTexture(
    uint32_t width, uint32_t height, DynamicTextureFormat format, Where where)
{
    ResourceHandle<TextureTag> result;
    // Initial clearing records a transfer, so creation obeys the same synchronous render-thread boundary as updates.
    m_renderer.ExecuteResourceOperation([&] {
        auto texture = m_renderer.CreateNativeDynamicTexture(width, height, format);
        if (!texture) {
            FBZZ_LOG_WARN("CreateDynamicTexture: backend does not support dynamic textures (%ux%u)", width, height);
            return;
        }
        const std::size_t bytes = EstimateTextureBytes(*texture, format == DynamicTextureFormat::R8 ? 1u : 4u);
        result = m_textures.Insert(std::move(texture), bytes, "DynamicTexture", where.file_name(), static_cast<int>(where.line()));
    });
    return result;
}

ResourceHandle<TextureTag> ResourceManager::RegisterTexture(std::unique_ptr<ITexture> texture, Where where)
{
    m_renderer.WaitForCpuFrame();
    if (!texture) {
        return ResourceHandle<TextureTag>::Null();
    }
    const std::size_t bytes = EstimateTextureBytes(*texture);
    return m_textures.Insert(std::move(texture), bytes, "AdoptedTexture", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> ResourceManager::RegisterSkyLightingTexture(std::unique_ptr<ITexture> texture, Where where)
{
    assert(m_renderer.IsRenderThread());
    if (!texture) {
        return {};
    }

    const auto bytes = EstimateTextureBytes(*texture) * 6u;
    std::lock_guard lock(m_skyLightingMutex);
    auto handle = m_skyLightingTextures.Insert(std::move(texture), bytes, "SkyLightingTexture",
        where.file_name(), static_cast<int>(where.line()));
    handle.id |= SKY_LIGHTING_TEXTURE_BIT;
    return handle;
}

ResourceHandle<StructuredBufferTag> ResourceManager::CreateStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride,
                                                                            Where where)
{
    auto sb = m_renderer.CreateNativeStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("ResourceManager::CreateStructuredBuffer failed (count=%u stride=%u)", elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    return m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
                                      "StructuredBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<StructuredBufferTag> ResourceManager::CreateGpuLocalStructuredBuffer(
    const void* data, uint32_t elementCount, uint32_t stride, Where where)
{
    auto sb = m_renderer.CreateNativeGpuLocalStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("ResourceManager::CreateGpuLocalStructuredBuffer failed (count=%u stride=%u)",
                       elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    return m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
                                      "GpuLocalStructuredBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<StructuredBufferTag> ResourceManager::CreateRWStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride,
                                                                              Where where)
{
    auto sb = m_renderer.CreateNativeRWStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("ResourceManager::CreateRWStructuredBuffer failed (count=%u stride=%u)", elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    return m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
                                      "RWStructuredBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<AccelerationStructureTag> ResourceManager::CreateAccelerationStructure(
    const AccelerationStructureDesc& desc, Where where)
{
    auto structure = m_renderer.CreateNativeAccelerationStructure(desc, *this);
    if (!structure) {
        FBZZ_LOG_ERROR("ResourceManager: acceleration structure creation failed");
        return {};
    }
    const size_t sizeBytes = structure->GetSize();
    return m_accelerationStructures.Insert(std::move(structure), sizeBytes,
        "AccelerationStructure", where.file_name(), static_cast<int>(where.line()));
}

} // namespace fbzz::renderer
