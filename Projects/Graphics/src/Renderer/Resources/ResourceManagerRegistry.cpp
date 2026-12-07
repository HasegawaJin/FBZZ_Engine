/// @file    ResourceManagerRegistry.cpp
/// @brief   ResourceManager の登録簿: ハンドルから実体の解決、内容の更新、個別の返却、バッファのメタデータ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実体は ResourcePool が単独所有する。ハンドルの世代が古ければ解決は失敗し、返却は何もしない。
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

ShaderCapabilities ResourceManager::GetShaderCapabilities(ResourceHandle<ShaderTag> handle) const
{
    if (handle.owner != m_instanceId) {
        return {};
    }
    const auto found = m_shaderCapabilities.find((static_cast<uint64_t>(handle.gen) << 32) | handle.id);
    return found != m_shaderCapabilities.end() ? found->second : ShaderCapabilities{};
}

std::size_t ResourceManager::GetTextureBytes(ResourceHandle<TextureTag> handle) const
{
    if ((handle.id & SKY_LIGHTING_TEXTURE_BIT) != 0) {
        handle.id &= ~SKY_LIGHTING_TEXTURE_BIT;
        std::lock_guard lock(m_skyLightingMutex);
        const ITexture* texture = m_skyLightingTextures.Get(handle);
        return texture ? EstimateTextureBytes(*texture) * 6u : 0;
    }
    const ITexture* texture = m_textures.Get(handle);
    return texture ? EstimateTextureBytes(*texture) : 0;
}

ResourceHandle<TextureTag> ResourceManager::GetCubemapTexture(ResourceHandle<RenderTargetTag> rt)
{
    // キューブ SRV は index 0 のカラーテクスチャとして登録してある。
    return GetColorTexture(rt, 0);
}

IShader* ResourceManager::Get(ResourceHandle<ShaderTag> h) { return m_shaders.Get(h); }
ITexture* ResourceManager::Get(ResourceHandle<TextureTag> h)
{
    if ((h.id & SKY_LIGHTING_TEXTURE_BIT) == 0) {
        return m_textures.Get(h);
    }

    h.id &= ~SKY_LIGHTING_TEXTURE_BIT;
    std::lock_guard lock(m_skyLightingMutex);
    return m_skyLightingTextures.Get(h);
}
IBuffer* ResourceManager::Get(ResourceHandle<BufferTag> h)
{
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::BUFFER_GET, "ResourceManager::Get(Buffer)", true);
    // Static meshes have no deformed buffer; a null lookup has no shadow/version to synchronize and must not flush the CPU command frame.
    if (!h.IsValid()) {
        cpu_trace::Count(cpu_trace::Counter::BUFFER_INVALID);
        return nullptr;
    }
    SynchronizeBufferAccess(true);
    return m_buffers.Get(h);
}

void ResourceManager::SynchronizeBufferAccess(bool nativeRead)
{
    // CPU shadow と内容版は転送要求の完了後に読む。Render Thread の再入では待たない。
    if (!m_rendererDetached && !m_renderer.IsRenderThread()) {
        if (nativeRead) {
            cpu_trace::Count(cpu_trace::Counter::BUFFER_PRODUCER);
        }
        m_renderer.WaitForCpuFrame();
    } else if (nativeRead) {
        cpu_trace::Count(m_rendererDetached ? cpu_trace::Counter::BUFFER_DETACHED : cpu_trace::Counter::BUFFER_WORKER);
    }
}

void ResourceManager::GetBufferStates(std::span<const ResourceHandle<BufferTag>> handles,
                                      std::span<BufferResourceState> out)
{
    ReadBufferStates(handles, out, nullptr);
}

void ResourceManager::ReadBufferStates(std::span<const ResourceHandle<BufferTag>> handles,
                                      std::span<BufferResourceState> out,
                                      buffer_state_detail::BufferStateReadScope* scope)
{
    assert(handles.size() == out.size());
    if (handles.size() != out.size()) {
        return;
    }
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::BUFFER_GET, "ResourceManager::GetBufferStates", true);
    const bool hasValidHandle = std::any_of(handles.begin(), handles.end(), [](const auto handle) { return handle.IsValid(); });
    if (hasValidHandle) {
        SynchronizeBufferAccess(true);
    }
    if (scope) {
        scope->CaptureReadBoundary();
    }
    ReadNativeBufferStates(handles, out);
}

void ResourceManager::ReadNativeBufferStates(std::span<const ResourceHandle<BufferTag>> handles,
                                             std::span<BufferResourceState> out)
{
    const ResourceEpoch epoch = CurrentEpoch();
    const uint64_t frame = FrameStamp();
    const auto resolveCurrentBuffer = [&](ResourceHandle<BufferTag> handle) -> const IBuffer* {
        if (!epoch.IsCurrent(*this) || FrameStamp() != frame) {
            return nullptr;
        }
        return m_buffers.Get(handle);
    };

    for (size_t index = 0; index < handles.size(); ++index) {
        out[index] = {};
        if (!handles[index].IsValid()) {
            cpu_trace::Count(cpu_trace::Counter::BUFFER_INVALID);
            continue;
        }

        // getter の再入で資源が差し替わり得るため、毎回の読み取り前と結果の公開前に再解決する。
        const auto read = [&](auto getter, auto& value) {
            const auto* buffer = resolveCurrentBuffer(handles[index]);
            if (!buffer) {
                return false;
            }
            value = (buffer->*getter)();
            return true;
        };
        BufferResourceState state;
        if (read(&IBuffer::GetSize, state.sizeBytes) && read(&IBuffer::GetStride, state.stride)
            && read(&IBuffer::GetBindlessUavIndex, state.bindlessUavIndex)
            && read(&IBuffer::GetContentVersion, state.contentVersion) && resolveCurrentBuffer(handles[index])) {
            state.live = true;
            out[index] = state;
        }
    }
}

bool ResourceManager::GetBufferMetadata(ResourceHandle<BufferTag> handle,
                                        BufferResourceMetadata& out) const
{
    if (!handle.IsValid() || handle.owner != m_instanceId) {
        return false;
    }
    std::lock_guard lock(m_bufferMetadataMutex);
    if (handle.id >= m_bufferMetadata.size()) {
        return false;
    }
    const BufferResourceMetadata& metadata = m_bufferMetadata[handle.id];
    if (!metadata.live || metadata.generation != handle.gen) {
        return false;
    }
    out = metadata;
    return true;
}

MeshletGeometryCache& ResourceManager::Meshlets()
{
    if (!m_meshletGeometryCache) {
        m_meshletGeometryCache = std::make_unique<MeshletGeometryCache>();
    }
    return *m_meshletGeometryCache;
}

void ResourceManager::RegisterBufferMetadata(ResourceHandle<BufferTag> handle,
                                             size_t sizeBytes, uint32_t stride,
                                             bool cpuReadable, bool gpuWritable,
                                             bool indexBuffer)
{
    if (!handle.IsValid()) {
        return;
    }
    std::lock_guard lock(m_bufferMetadataMutex);
    if (handle.id >= m_bufferMetadata.size()) {
        m_bufferMetadata.resize(static_cast<size_t>(handle.id) + 1);
    }
    BufferResourceMetadata& metadata = m_bufferMetadata[handle.id];
    metadata.generation = handle.gen;
    metadata.sizeBytes = sizeBytes;
    metadata.stride = stride;
    metadata.contentVersion = 1;
    metadata.cpuReadable = cpuReadable;
    metadata.gpuWritable = gpuWritable;
    metadata.indexBuffer = indexBuffer;
    metadata.live = true;
}

bool ResourceManager::AdvanceBufferContentVersion(ResourceHandle<BufferTag> handle,
                                                  size_t updateSizeBytes)
{
    if (!handle.IsValid() || updateSizeBytes == 0) {
        return false;
    }
    std::lock_guard lock(m_bufferMetadataMutex);
    if (handle.id >= m_bufferMetadata.size()) {
        return false;
    }
    BufferResourceMetadata& metadata = m_bufferMetadata[handle.id];
    if (!metadata.live || metadata.generation != handle.gen ||
        metadata.gpuWritable || updateSizeBytes > metadata.sizeBytes) {
        return false;
    }
    ++metadata.contentVersion;
    metadata.cpuReadable = true;
    return true;
}

void ResourceManager::RemoveBufferMetadata(ResourceHandle<BufferTag> handle)
{
    if (!handle.IsValid()) {
        return;
    }
    std::lock_guard lock(m_bufferMetadataMutex);
    if (handle.id >= m_bufferMetadata.size()) {
        return;
    }
    BufferResourceMetadata& metadata = m_bufferMetadata[handle.id];
    if (metadata.live && metadata.generation == handle.gen) {
        metadata.live = false;
    }
}

IConstantBuffer* ResourceManager::Get(ResourceHandle<ConstantBufferTag> h) { return m_constantBuffers.Get(h); }
IPipelineState* ResourceManager::Get(ResourceHandle<PipelineStateTag> h) { return m_pipelineStates.Get(h); }
IRenderTarget* ResourceManager::Get(ResourceHandle<RenderTargetTag> h) { return m_renderTargets.Get(h); }
IStructuredBuffer* ResourceManager::Get(ResourceHandle<StructuredBufferTag> h) { return m_structuredBuffers.Get(h); }
IAccelerationStructure* ResourceManager::Get(ResourceHandle<AccelerationStructureTag> h) { return m_accelerationStructures.Get(h); }

ResourceHandle<TextureTag> ResourceManager::GetColorTexture(ResourceHandle<RenderTargetTag> rt, uint32_t index)
{
    auto it = m_renderTargetColors.find(Key(rt));
    if (it == m_renderTargetColors.end()) {
        return ResourceHandle<TextureTag>::Null();
    }
    if (index >= it->second.size()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second[index];
}

ResourceHandle<TextureTag> ResourceManager::GetDepthTexture(ResourceHandle<RenderTargetTag> rt)
{
    auto it = m_renderTargetDepths.find(Key(rt));
    if (it == m_renderTargetDepths.end()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second;
}

bool ResourceManager::RecordCpuShadowTransfer(std::function<void()>&& transfer)
{
    const CpuShadowTransferScope classification(m_renderer);
    return m_renderer.RecordResourceUpdate(std::move(transfer));
}

void ResourceManager::Update(ResourceHandle<BufferTag> h, const void* data, size_t sizeBytes)
{
    if (!m_renderer.IsRenderThread() && data && sizeBytes != 0) {
        std::vector<uint8_t> bytes(sizeBytes);
        std::memcpy(bytes.data(), data, sizeBytes);
        std::function<void()> transfer = [this, h, bytes = std::move(bytes)] {
            if (IBuffer* buffer = m_buffers.Get(h)) {
                buffer->Update(bytes.data(), bytes.size());
            }
        };
        if (RecordCpuShadowTransfer(std::move(transfer))) {
            static_cast<void>(AdvanceBufferContentVersion(h, sizeBytes));
            return;
        }
    }
    if (IBuffer* buffer = Get(h)) {
        buffer->Update(data, sizeBytes);
        static_cast<void>(AdvanceBufferContentVersion(h, sizeBytes));
    }
}

bool ResourceManager::DefersResourceUpdates() const { return !m_renderer.IsRenderThread(); }
void ResourceManager::UpdateConstantBuffers(std::shared_ptr<const ConstantBufferUpdateBatch> batch)
{
    if (!batch || batch->entries.empty()) {
        return;
    }
    for (const auto& entry : batch->entries) {
        if (entry.size == 0 || entry.offset > batch->bytes.size() || entry.size > batch->bytes.size() - entry.offset) {
            return;
        }
    }
    if (!m_renderer.IsRenderThread()) {
        std::function<void()> transfer = [this, batch] { UpdateConstantBuffers(batch); };
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(m_renderer);
        if (RecordCpuShadowTransfer(std::move(transfer))) {
            return;
        }
    }
    for (const auto& entry : batch->entries) {
        if (auto* cb = Get(entry.handle); cb && entry.size <= cb->GetSize()) {
            cb->Update(batch->bytes.data() + entry.offset,entry.size);
        }
    }
}

bool ResourceManager::IsMaterialTransferProducer(const IRenderer* expectedFacade) const
{
    return expectedFacade == &m_renderer && !m_renderer.IsRenderThread();
}

void ResourceManager::UpdateOwnedMaterialBytes(ResourceHandle<ConstantBufferTag> handle,
    std::shared_ptr<const material_transfer_detail::OwnedConstantBufferData> payload)
{
    if (!payload) {
        return;
    }
    const auto bytes = payload->Bytes();
    if (!m_renderer.IsRenderThread() && !bytes.empty()) {
        // Retain this strong owner even if recording unexpectedly rejects; the direct fallback never borrows a dead closure.
        std::function<void()> transfer = [this, handle, payload] {
            const auto ownedBytes = payload->Bytes();
            Update(handle, ownedBytes.data(), ownedBytes.size());
        };
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(m_renderer);
        if (RecordCpuShadowTransfer(std::move(transfer))) {
            return;
        }
    }
    if (IConstantBuffer* cb = Get(handle)) {
        cb->Update(bytes.data(), bytes.size());
    }
}

void ResourceManager::Update(ResourceHandle<ConstantBufferTag> h, const void* data, size_t sizeBytes)
{
    if (!m_renderer.IsRenderThread() && data && sizeBytes != 0) {
        std::vector<uint8_t> bytes(sizeBytes);
        std::memcpy(bytes.data(), data, sizeBytes);
        std::function<void()> transfer = [this, h, bytes = std::move(bytes)] { Update(h, bytes.data(), bytes.size()); };
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(m_renderer);
        if (RecordCpuShadowTransfer(std::move(transfer))) {
            return;
        }
    }
    if (IConstantBuffer* cb = Get(h)) {
        cb->Update(data, sizeBytes);
    }
}

void ResourceManager::Update(ResourceHandle<StructuredBufferTag> h, const void* data, size_t sizeBytes)
{
    if (!m_renderer.IsRenderThread() && data && sizeBytes != 0) {
        std::vector<uint8_t> bytes(sizeBytes);
        std::memcpy(bytes.data(), data, sizeBytes);
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(m_renderer);
        if (m_renderer.RecordResourceUpdate([this, h, bytes = std::move(bytes)] { Update(h, bytes.data(), bytes.size()); })) {
            return;
        }
    }
    if (IStructuredBuffer* sb = Get(h)) {
        sb->Update(data, sizeBytes);
    }
}

bool ResourceManager::UpdateRegion(ResourceHandle<StructuredBufferTag> handle, const void* data, size_t sizeBytes, size_t offsetBytes)
{
    if (!data || sizeBytes==0) {
        return false;
    }
    bool result=false;
    m_renderer.ExecuteResourceOperation([&] {
        if (auto* buffer=Get(handle); buffer && offsetBytes<=buffer->GetSize() && sizeBytes<=buffer->GetSize()-offsetBytes) {
            result=buffer->UpdateRegion(data,sizeBytes,offsetBytes);
        }
    });
    return result;
}
template<class Tag, class ReleaseResource>
void ResourceManager::ReleaseOnRenderThread(ResourceHandle<Tag> handle, const ReleaseResource& releaseResource)
{
    // 終了後の所有者のデストラクタから、切り離し済みの renderer を参照しない。
    if (handle.owner != m_instanceId || m_rendererDetached) {
        return;
    }
    if (m_renderer.IsRenderThread()) {
        releaseResource();
    }
    else {
        m_renderer.ExecuteResourceOperation([&] { ReleaseOnRenderThread(handle, releaseResource); });
    }
}

void ResourceManager::Release(ResourceHandle<ShaderTag> h)
{
    ReleaseOnRenderThread(h, [&] {
        // Released generations must not survive in the path cache; a later Load/Reload creates a new live handle.
        std::erase_if(m_shaderCache, [h](const auto& entry) { return entry.second == h; });
        m_shaders.Remove(h);
        m_shaderCapabilities.erase((static_cast<uint64_t>(h.gen) << 32) | h.id);
    });
}
void ResourceManager::Release(ResourceHandle<TextureTag> h)
{
    if ((h.id & SKY_LIGHTING_TEXTURE_BIT) != 0) {
        h.id &= ~SKY_LIGHTING_TEXTURE_BIT;
        ReleaseOnRenderThread(h, [&] {
            // ハンドルだけをロック内で退役させ、native の破棄はロック外で行う。
            std::unique_ptr<ITexture> retired;
            {
                std::lock_guard lock(m_skyLightingMutex);
                retired = m_skyLightingTextures.Take(h);
            }
        });
        return;
    }
    ReleaseOnRenderThread(h, [&] { m_textures.Remove(h); });
}
void ResourceManager::Release(ResourceHandle<BufferTag> h)
{
    ReleaseOnRenderThread(h, [&] {
        if (m_meshletGeometryCache) {
            m_meshletGeometryCache->Invalidate(*this, h);
        }
        RemoveBufferMetadata(h);
        m_buffers.Remove(h);
    });
}
void ResourceManager::Release(ResourceHandle<ConstantBufferTag> h)
{
    ReleaseOnRenderThread(h, [&] { m_constantBuffers.Remove(h); });
}
void ResourceManager::Release(ResourceHandle<PipelineStateTag> h)
{
    ReleaseOnRenderThread(h, [&] { m_pipelineStates.Remove(h); });
}
void ResourceManager::Release(ResourceHandle<StructuredBufferTag> h)
{
    ReleaseOnRenderThread(h, [&] { m_structuredBuffers.Remove(h); });
}
void ResourceManager::Release(ResourceHandle<AccelerationStructureTag> h)
{
    ReleaseOnRenderThread(h, [&] { m_accelerationStructures.Remove(h); });
}
void ResourceManager::Release(ResourceHandle<RenderTargetTag> h)
{
    ReleaseOnRenderThread(h, [&] {
        if (m_renderResources) {
            m_renderResources->ReleaseOutput(h);
        }
        const uint64_t key = Key(h);
        if (auto colors = m_renderTargetColors.find(key); colors != m_renderTargetColors.end()) {
            for (ResourceHandle<TextureTag> texture : colors->second) {
                Release(texture);
            }
            m_renderTargetColors.erase(colors);
        }
        if (auto depth = m_renderTargetDepths.find(key); depth != m_renderTargetDepths.end()) {
            Release(depth->second);
            m_renderTargetDepths.erase(depth);
        }
        m_renderTargets.Remove(h);
    });
}

uint64_t ResourceManager::Key(ResourceHandle<RenderTargetTag> h)
{
    return (static_cast<uint64_t>(h.id) << 32) | static_cast<uint64_t>(h.gen);
}

/// @name Mesh のバッファの寿命

std::size_t ResourceManager::ReleaseMeshBuffers(Mesh& mesh)
{
    std::size_t released = 0;
    if (mesh.vertexBuffer.IsValid()) {
        Release(mesh.vertexBuffer);
        ++released;
    }
    if (mesh.indexBuffer.IsValid()) {
        Release(mesh.indexBuffer);
        ++released;
    }
    mesh.vertexBuffer = {};
    mesh.indexBuffer  = {};
    return released;
}

} // namespace fbzz::renderer
