/// @file    ResourceManagerQueries.cpp
/// @brief   ResourceManager の種類ごとの照会: シェーダー能力・テクスチャ容量・描画先の色と深度・バッファ状態の読み取り・Mesh のバッファの返却。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ハンドルの解決・更新・返却は ResourceRegistry.cpp にある。ここは登録簿の付随表を読む、種類ごとの窓口 (RM2 で各ストアへ移す)。
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "SkyLightingTextureBit.hpp"
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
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
    if (!OwnsHandle(handle)) {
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
    const ResourceEpoch epoch = m_lifetime.CurrentEpoch();
    const uint64_t frame = m_lifetime.FrameStamp();
    const auto resolveCurrentBuffer = [&](ResourceHandle<BufferTag> handle) -> const IBuffer* {
        if (!epoch.IsCurrent(*this) || m_lifetime.FrameStamp() != frame) {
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

MeshletGeometryCache& ResourceManager::Meshlets()
{
    if (!m_meshletGeometryCache) {
        m_meshletGeometryCache = std::make_unique<MeshletGeometryCache>();
    }
    return *m_meshletGeometryCache;
}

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
