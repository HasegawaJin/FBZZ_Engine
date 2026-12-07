/// @file    ResourceRegistry.cpp
/// @brief   ResourceRegistry の構築と、`ResourceTraits<Tag>` が持つ型ごとの解決・返却・更新。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実体は ResourcePool が単独所有する。ハンドルの世代が古ければ解決は失敗し、返却は何もしない。
/// @note 型ごとの違い (空の照明テクスチャ・バッファの同期待ち・返却時の付随表の掃除) は各 ResourceTraits 特殊化の中に閉じる。
#include <Graphics/Renderer/Resources/ResourceRegistry.hpp>
#include "SkyLightingTextureBit.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/RendererFactory.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <atomic>
#include <cassert>
#include <cstring>
#include <utility>

namespace fbzz::renderer {

namespace {
std::atomic<uint64_t> s_resourceRegistryInstanceId{0}; ///< 登録簿のインスタンス ID を割り当てる単調増加の番号。
} // namespace

ResourceRegistry::ResourceRegistry(IRenderer& renderer, ResourceManager& manager)
    : m_renderer(renderer)
    , m_manager(manager)
{
    m_instanceId = s_resourceRegistryInstanceId.fetch_add(1, std::memory_order_relaxed) + 1;
    assert(m_instanceId != 0 && "Resource manager identity exhausted");
    m_shaders.SetOwner(m_instanceId);
    m_textures.SetOwner(m_instanceId);
    m_skyLightingTextures.SetOwner(m_instanceId);
    m_buffers.SetOwner(m_instanceId);
    m_constantBuffers.SetOwner(m_instanceId);
    m_pipelineStates.SetOwner(m_instanceId);
    m_renderTargets.SetOwner(m_instanceId);
    m_structuredBuffers.SetOwner(m_instanceId);
    m_accelerationStructures.SetOwner(m_instanceId);
}

ResourceRegistry::~ResourceRegistry() = default;

uint64_t ResourceRegistry::Key(ResourceHandle<RenderTargetTag> handle)
{
    return (static_cast<uint64_t>(handle.id) << 32) | static_cast<uint64_t>(handle.gen);
}

void ResourceRegistry::SynchronizeBufferAccess(bool nativeRead)
{
    const bool rendererDetached = m_manager.Lifetime().IsRendererDetached();
    // CPU shadow と内容版は転送要求の完了後に読む。Render Thread の再入では待たない。
    if (!rendererDetached && !m_renderer.IsRenderThread()) {
        if (nativeRead) {
            cpu_trace::Count(cpu_trace::Counter::BUFFER_PRODUCER);
        }
        m_renderer.WaitForCpuFrame();
    } else if (nativeRead) {
        cpu_trace::Count(rendererDetached ? cpu_trace::Counter::BUFFER_DETACHED : cpu_trace::Counter::BUFFER_WORKER);
    }
}

bool ResourceRegistry::RecordCpuShadowTransfer(std::function<void()>&& transfer)
{
    const CpuShadowTransferScope classification(m_renderer);
    return m_renderer.RecordResourceUpdate(std::move(transfer));
}

bool ResourceRegistry::GetBufferMetadata(ResourceHandle<BufferTag> handle, BufferResourceMetadata& out) const
{
    if (!handle.IsValid() || !OwnsHandle(handle)) {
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

void ResourceRegistry::RegisterBufferMetadata(ResourceHandle<BufferTag> handle,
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

bool ResourceRegistry::AdvanceBufferContentVersion(ResourceHandle<BufferTag> handle, size_t updateSizeBytes)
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

void ResourceRegistry::RemoveBufferMetadata(ResourceHandle<BufferTag> handle)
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

bool ResourceRegistry::UpdateRegion(ResourceHandle<StructuredBufferTag> handle, const void* data,
                                    size_t sizeBytes, size_t offsetBytes)
{
    if (!data || sizeBytes == 0) {
        return false;
    }
    bool result = false;
    m_renderer.ExecuteResourceOperation([&] {
        if (auto* buffer = Get(handle); buffer && offsetBytes <= buffer->GetSize() && sizeBytes <= buffer->GetSize() - offsetBytes) {
            result = buffer->UpdateRegion(data, sizeBytes, offsetBytes);
        }
    });
    return result;
}

void ResourceRegistry::ReleaseSideTablesForShutdown()
{
    if (m_meshletGeometryCache) {
        m_meshletGeometryCache->Release(m_manager);
        m_meshletGeometryCache.reset();
    }
    m_renderResources.reset();
    // RenderTarget 由来の TextureTag は RT の SRV を参照するラッパーなので、
    // マップを先に消して shutdown 時の重複解放経路を断つ。
    m_renderTargetColors.clear();
    m_renderTargetDepths.clear();
    m_shaderCache.clear();
    m_shaderCapabilities.clear();
}

void ResourceRegistry::ReleasePoolsForShutdown()
{
    m_renderTargets.ReleaseOwnedForShutdown();
    m_accelerationStructures.ReleaseOwnedForShutdown();
    m_textures.ReleaseOwnedForShutdown();
    {
        std::lock_guard lock(m_skyLightingMutex);
        m_skyLightingTextures.ReleaseOwnedForShutdown();
    }
    m_buffers.ReleaseOwnedForShutdown();
    m_constantBuffers.ReleaseOwnedForShutdown();
    m_pipelineStates.ReleaseOwnedForShutdown();
    m_structuredBuffers.ReleaseOwnedForShutdown();
    m_shaders.ReleaseOwnedForShutdown();
    {
        std::lock_guard lock(m_bufferMetadataMutex);
        m_bufferMetadata.clear();
        m_bufferMetadata.resize(1);
    }
}

IShader* ResourceTraits<ShaderTag>::Get(ResourceRegistry& registry, ResourceHandle<ShaderTag> handle)
{
    return registry.m_shaders.Get(handle);
}

bool ResourceTraits<ShaderTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<ShaderTag> handle)
{
    return registry.m_shaders.IsLive(handle);
}

void ResourceTraits<ShaderTag>::Release(ResourceRegistry& registry, ResourceHandle<ShaderTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] {
        // Released generations must not survive in the path cache; a later Load/Reload creates a new live handle.
        std::erase_if(registry.m_shaderCache, [handle](const auto& entry) { return entry.second == handle; });
        registry.m_shaders.Remove(handle);
        registry.m_shaderCapabilities.erase((static_cast<uint64_t>(handle.gen) << 32) | handle.id);
    });
}

ITexture* ResourceTraits<TextureTag>::Get(ResourceRegistry& registry, ResourceHandle<TextureTag> handle)
{
    if ((handle.id & SKY_LIGHTING_TEXTURE_BIT) == 0) {
        return registry.m_textures.Get(handle);
    }

    handle.id &= ~SKY_LIGHTING_TEXTURE_BIT;
    std::lock_guard lock(registry.m_skyLightingMutex);
    return registry.m_skyLightingTextures.Get(handle);
}

bool ResourceTraits<TextureTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<TextureTag> handle)
{
    if ((handle.id & SKY_LIGHTING_TEXTURE_BIT) == 0) {
        return registry.m_textures.IsLive(handle);
    }

    handle.id &= ~SKY_LIGHTING_TEXTURE_BIT;
    std::lock_guard lock(registry.m_skyLightingMutex);
    return registry.m_skyLightingTextures.IsLive(handle);
}

void ResourceTraits<TextureTag>::Release(ResourceRegistry& registry, ResourceHandle<TextureTag> handle)
{
    if ((handle.id & SKY_LIGHTING_TEXTURE_BIT) != 0) {
        handle.id &= ~SKY_LIGHTING_TEXTURE_BIT;
        registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] {
            // ハンドルだけをロック内で退役させ、native の破棄はロック外で行う。
            std::unique_ptr<ITexture> retired;
            {
                std::lock_guard lock(registry.m_skyLightingMutex);
                retired = registry.m_skyLightingTextures.Take(handle);
            }
        });
        return;
    }
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] { registry.m_textures.Remove(handle); });
}

IBuffer* ResourceTraits<BufferTag>::Get(ResourceRegistry& registry, ResourceHandle<BufferTag> handle)
{
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::BUFFER_GET, "ResourceRegistry::Get(Buffer)", true);
    // Static meshes have no deformed buffer; a null lookup has no shadow/version to synchronize and must not flush the CPU command frame.
    if (!handle.IsValid()) {
        cpu_trace::Count(cpu_trace::Counter::BUFFER_INVALID);
        return nullptr;
    }
    registry.SynchronizeBufferAccess(true);
    return registry.m_buffers.Get(handle);
}

bool ResourceTraits<BufferTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<BufferTag> handle)
{
    return registry.m_buffers.IsLive(handle);
}

void ResourceTraits<BufferTag>::Release(ResourceRegistry& registry, ResourceHandle<BufferTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] {
        if (registry.m_meshletGeometryCache) {
            registry.m_meshletGeometryCache->Invalidate(registry.m_manager, handle);
        }
        registry.RemoveBufferMetadata(handle);
        registry.m_buffers.Remove(handle);
    });
}

void ResourceTraits<BufferTag>::Update(ResourceRegistry& registry, ResourceHandle<BufferTag> handle,
                                       const void* data, size_t sizeBytes)
{
    if (!registry.m_renderer.IsRenderThread() && data && sizeBytes != 0) {
        std::vector<uint8_t> bytes(sizeBytes);
        std::memcpy(bytes.data(), data, sizeBytes);
        // 記録した転送は登録簿より後に走り得るので、参照ではなくポインターを持たせる (破棄前に完了する前提は従来どおり)。
        ResourceRegistry* const target = &registry;
        std::function<void()> transfer = [target, handle, bytes = std::move(bytes)] {
            if (IBuffer* buffer = target->m_buffers.Get(handle)) {
                buffer->Update(bytes.data(), bytes.size());
            }
        };
        if (registry.RecordCpuShadowTransfer(std::move(transfer))) {
            static_cast<void>(registry.AdvanceBufferContentVersion(handle, sizeBytes));
            return;
        }
    }
    if (IBuffer* buffer = registry.Get(handle)) {
        buffer->Update(data, sizeBytes);
        static_cast<void>(registry.AdvanceBufferContentVersion(handle, sizeBytes));
    }
}

IConstantBuffer* ResourceTraits<ConstantBufferTag>::Get(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle)
{
    return registry.m_constantBuffers.Get(handle);
}

bool ResourceTraits<ConstantBufferTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle)
{
    return registry.m_constantBuffers.IsLive(handle);
}

void ResourceTraits<ConstantBufferTag>::Release(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] { registry.m_constantBuffers.Remove(handle); });
}

void ResourceTraits<ConstantBufferTag>::Update(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle,
                                               const void* data, size_t sizeBytes)
{
    if (!registry.m_renderer.IsRenderThread() && data && sizeBytes != 0) {
        std::vector<uint8_t> bytes(sizeBytes);
        std::memcpy(bytes.data(), data, sizeBytes);
        ResourceRegistry* const target = &registry;
        std::function<void()> transfer = [target, handle, bytes = std::move(bytes)] {
            target->Update(handle, bytes.data(), bytes.size());
        };
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(registry.m_renderer);
        if (registry.RecordCpuShadowTransfer(std::move(transfer))) {
            return;
        }
    }
    if (IConstantBuffer* constantBuffer = registry.Get(handle)) {
        constantBuffer->Update(data, sizeBytes);
    }
}

IPipelineState* ResourceTraits<PipelineStateTag>::Get(ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle)
{
    return registry.m_pipelineStates.Get(handle);
}

bool ResourceTraits<PipelineStateTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle)
{
    return registry.m_pipelineStates.IsLive(handle);
}

void ResourceTraits<PipelineStateTag>::Release(ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] { registry.m_pipelineStates.Remove(handle); });
}

IRenderTarget* ResourceTraits<RenderTargetTag>::Get(ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle)
{
    return registry.m_renderTargets.Get(handle);
}

bool ResourceTraits<RenderTargetTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle)
{
    return registry.m_renderTargets.IsLive(handle);
}

void ResourceTraits<RenderTargetTag>::Release(ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] {
        if (registry.m_renderResources) {
            registry.m_renderResources->ReleaseOutput(handle);
        }
        const uint64_t key = ResourceRegistry::Key(handle);
        if (auto colors = registry.m_renderTargetColors.find(key); colors != registry.m_renderTargetColors.end()) {
            for (ResourceHandle<TextureTag> texture : colors->second) {
                registry.Release(texture);
            }
            registry.m_renderTargetColors.erase(colors);
        }
        if (auto depth = registry.m_renderTargetDepths.find(key); depth != registry.m_renderTargetDepths.end()) {
            registry.Release(depth->second);
            registry.m_renderTargetDepths.erase(depth);
        }
        registry.m_renderTargets.Remove(handle);
    });
}

IStructuredBuffer* ResourceTraits<StructuredBufferTag>::Get(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle)
{
    return registry.m_structuredBuffers.Get(handle);
}

bool ResourceTraits<StructuredBufferTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle)
{
    return registry.m_structuredBuffers.IsLive(handle);
}

void ResourceTraits<StructuredBufferTag>::Release(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] { registry.m_structuredBuffers.Remove(handle); });
}

void ResourceTraits<StructuredBufferTag>::Update(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle,
                                                 const void* data, size_t sizeBytes)
{
    if (!registry.m_renderer.IsRenderThread() && data && sizeBytes != 0) {
        std::vector<uint8_t> bytes(sizeBytes);
        std::memcpy(bytes.data(), data, sizeBytes);
        ResourceRegistry* const target = &registry;
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(registry.m_renderer);
        if (registry.m_renderer.RecordResourceUpdate([target, handle, bytes = std::move(bytes)] {
                target->Update(handle, bytes.data(), bytes.size());
            })) {
            return;
        }
    }
    if (IStructuredBuffer* structuredBuffer = registry.Get(handle)) {
        structuredBuffer->Update(data, sizeBytes);
    }
}

IAccelerationStructure* ResourceTraits<AccelerationStructureTag>::Get(ResourceRegistry& registry,
                                                                      ResourceHandle<AccelerationStructureTag> handle)
{
    return registry.m_accelerationStructures.Get(handle);
}

bool ResourceTraits<AccelerationStructureTag>::IsLive(const ResourceRegistry& registry,
                                                      ResourceHandle<AccelerationStructureTag> handle)
{
    return registry.m_accelerationStructures.IsLive(handle);
}

void ResourceTraits<AccelerationStructureTag>::Release(ResourceRegistry& registry,
                                                       ResourceHandle<AccelerationStructureTag> handle)
{
    registry.m_manager.Lifetime().ReleaseOnRenderThread(handle, [&] { registry.m_accelerationStructures.Remove(handle); });
}

} // namespace fbzz::renderer
