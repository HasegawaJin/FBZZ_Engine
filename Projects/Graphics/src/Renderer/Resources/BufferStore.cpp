/// @file    BufferStore.cpp
/// @brief   BufferStore の実装: バッファ類と加速構造の生成、状態・メタデータの読み取り、定数バッファの一括更新、Mesh のバッファの返却。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ハンドルの解決・返却・内容の更新は ResourceRegistry.cpp にある。ここは実体を作って登録簿のプールへ入れる側。
#include <Graphics/Renderer/Resources/BufferStore.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "../Materials/MaterialTransferPayload.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cassert>
#include <functional>
#include <mutex>
#include <utility>

namespace fbzz::renderer {

BufferStore::BufferStore(ResourceManager& manager)
    : m_registry(manager)
    , m_manager(manager)
{
}

ResourceHandle<BufferTag> BufferStore::CreateVertex(const void* data, size_t bytes, uint32_t stride,
                                                              Where where)
{
    ResourceHandle<BufferTag> handle = m_registry.m_buffers.Insert(
        m_registry.m_renderer.CreateNativeVertexBuffer(data, bytes, stride), bytes,
        "VertexBuffer", where.file_name(), static_cast<int>(where.line()));
    m_registry.RegisterBufferMetadata(handle, bytes, stride, data != nullptr && bytes != 0, false, false);
    return handle;
}

ResourceHandle<BufferTag> BufferStore::CreateGpuWritableVertex(size_t bytes, uint32_t stride,
                                                                         Where where)
{
    ResourceHandle<BufferTag> handle = m_registry.m_buffers.Insert(
        m_registry.m_renderer.CreateNativeGpuWritableVertexBuffer(bytes, stride), bytes,
        "GpuWritableVertexBuffer", where.file_name(), static_cast<int>(where.line()));
    m_registry.RegisterBufferMetadata(handle, bytes, stride, false, true, false);
    return handle;
}

ResourceHandle<BufferTag> BufferStore::CreateIndex(const void* data, uint32_t count, Where where)
{
    const size_t sizeBytes = static_cast<size_t>(count) * sizeof(uint32_t);
    ResourceHandle<BufferTag> handle = m_registry.m_buffers.Insert(
        m_registry.m_renderer.CreateNativeIndexBuffer(data, count), sizeBytes,
        "IndexBuffer", where.file_name(), static_cast<int>(where.line()));
    m_registry.RegisterBufferMetadata(handle, sizeBytes, sizeof(uint32_t), data != nullptr && count != 0,
                           false, true);
    return handle;
}

ResourceHandle<ConstantBufferTag> BufferStore::CreateConstant(size_t sizeBytes, Where where)
{
    return m_registry.m_constantBuffers.Insert(m_registry.m_renderer.CreateNativeConstantBuffer(sizeBytes), sizeBytes,
                                    "ConstantBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<StructuredBufferTag> BufferStore::CreateStructured(const void* data, uint32_t elementCount, uint32_t stride,
                                                                            Where where)
{
    auto sb = m_registry.m_renderer.CreateNativeStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("BufferStore::CreateStructured failed (count=%u stride=%u)", elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    return m_registry.m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
                                      "StructuredBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<StructuredBufferTag> BufferStore::CreateGpuLocalStructured(
    const void* data, uint32_t elementCount, uint32_t stride, Where where)
{
    auto sb = m_registry.m_renderer.CreateNativeGpuLocalStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("BufferStore::CreateGpuLocalStructured failed (count=%u stride=%u)",
                       elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    return m_registry.m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
                                      "GpuLocalStructuredBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<StructuredBufferTag> BufferStore::CreateRWStructured(const void* data, uint32_t elementCount, uint32_t stride,
                                                                              Where where)
{
    auto sb = m_registry.m_renderer.CreateNativeRWStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("BufferStore::CreateRWStructured failed (count=%u stride=%u)", elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    return m_registry.m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
                                      "RWStructuredBuffer", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<AccelerationStructureTag> BufferStore::CreateAccelerationStructure(
    const AccelerationStructureDesc& desc, Where where)
{
    auto structure = m_registry.m_renderer.CreateNativeAccelerationStructure(desc, m_manager);
    if (!structure) {
        FBZZ_LOG_ERROR("BufferStore: acceleration structure creation failed");
        return {};
    }
    const size_t sizeBytes = structure->GetSize();
    return m_registry.m_accelerationStructures.Insert(std::move(structure), sizeBytes,
        "AccelerationStructure", where.file_name(), static_cast<int>(where.line()));
}

void BufferStore::GetStates(std::span<const ResourceHandle<BufferTag>> handles,
                                      std::span<BufferResourceState> out)
{
    ReadStates(handles, out, nullptr);
}

void BufferStore::ReadStates(std::span<const ResourceHandle<BufferTag>> handles,
                                      std::span<BufferResourceState> out,
                                      buffer_state_detail::BufferStateReadScope* scope)
{
    assert(handles.size() == out.size());
    if (handles.size() != out.size()) {
        return;
    }
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::BUFFER_GET, "BufferStore::GetStates", true);
    const bool hasValidHandle = std::any_of(handles.begin(), handles.end(), [](const auto handle) { return handle.IsValid(); });
    if (hasValidHandle) {
        m_registry.SynchronizeBufferAccess(true);
    }
    if (scope) {
        scope->CaptureReadBoundary();
    }
    ReadNativeStates(handles, out);
}

void BufferStore::ReadNativeStates(std::span<const ResourceHandle<BufferTag>> handles,
                                             std::span<BufferResourceState> out)
{
    const ResourceEpoch epoch = m_manager.Lifetime().CurrentEpoch();
    const uint64_t frame = m_manager.Lifetime().FrameStamp();
    const auto resolveCurrentBuffer = [&](ResourceHandle<BufferTag> handle) -> const IBuffer* {
        if (!epoch.IsCurrent(m_manager) || m_manager.Lifetime().FrameStamp() != frame) {
            return nullptr;
        }
        return m_registry.m_buffers.Get(handle);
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

MeshletGeometryCache& BufferStore::Meshlets()
{
    if (!m_registry.m_meshletGeometryCache) {
        m_registry.m_meshletGeometryCache = std::make_unique<MeshletGeometryCache>();
    }
    return *m_registry.m_meshletGeometryCache;
}

bool BufferStore::DefersResourceUpdates() const { return !m_registry.m_renderer.IsRenderThread(); }

void BufferStore::UpdateConstantBuffers(std::shared_ptr<const ConstantBufferUpdateBatch> batch)
{
    if (!batch || batch->entries.empty()) {
        return;
    }
    for (const auto& entry : batch->entries) {
        if (entry.size == 0 || entry.offset > batch->bytes.size() || entry.size > batch->bytes.size() - entry.offset) {
            return;
        }
    }
    if (!m_registry.m_renderer.IsRenderThread()) {
        std::function<void()> transfer = [this, batch] { UpdateConstantBuffers(batch); };
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(m_registry.m_renderer);
        if (m_registry.RecordCpuShadowTransfer(std::move(transfer))) {
            return;
        }
    }
    for (const auto& entry : batch->entries) {
        if (auto* cb = m_registry.Get(entry.handle); cb && entry.size <= cb->GetSize()) {
            cb->Update(batch->bytes.data() + entry.offset,entry.size);
        }
    }
}

IRenderer& BufferStore::MaterialTransferRenderer() const noexcept
{
    return m_registry.m_renderer;
}

bool BufferStore::IsMaterialTransferProducer(const IRenderer* expectedFacade) const
{
    return expectedFacade == &m_registry.m_renderer && !m_registry.m_renderer.IsRenderThread();
}

void BufferStore::UpdateOwnedMaterialBytes(ResourceHandle<ConstantBufferTag> handle,
    std::shared_ptr<const material_transfer_detail::OwnedConstantBufferData> payload)
{
    if (!payload) {
        return;
    }
    const auto bytes = payload->Bytes();
    if (!m_registry.m_renderer.IsRenderThread() && !bytes.empty()) {
        // Retain this strong owner even if recording unexpectedly rejects; the direct fallback never borrows a dead closure.
        std::function<void()> transfer = [this, handle, payload] {
            const auto ownedBytes = payload->Bytes();
            m_registry.Update(handle, ownedBytes.data(), ownedBytes.size());
        };
        const buffer_state_detail::BufferStatePreservingTransferScope preserving(m_registry.m_renderer);
        if (m_registry.RecordCpuShadowTransfer(std::move(transfer))) {
            return;
        }
    }
    if (IConstantBuffer* cb = m_registry.Get(handle)) {
        cb->Update(bytes.data(), bytes.size());
    }
}

std::size_t BufferStore::ReleaseMeshBuffers(Mesh& mesh)
{
    std::size_t released = 0;
    if (mesh.vertexBuffer.IsValid()) {
        m_registry.Release(mesh.vertexBuffer);
        ++released;
    }
    if (mesh.indexBuffer.IsValid()) {
        m_registry.Release(mesh.indexBuffer);
        ++released;
    }
    mesh.vertexBuffer = {};
    mesh.indexBuffer  = {};
    return released;
}

bool BufferStore::GetMetadata(ResourceHandle<BufferTag> handle, BufferResourceMetadata& out) const
{
    if (!handle.IsValid() || !m_registry.OwnsHandle(handle)) {
        return false;
    }
    std::lock_guard lock(m_registry.m_bufferMetadataMutex);
    if (handle.id >= m_registry.m_bufferMetadata.size()) {
        return false;
    }
    const BufferResourceMetadata& metadata = m_registry.m_bufferMetadata[handle.id];
    if (!metadata.live || metadata.generation != handle.gen) {
        return false;
    }
    out = metadata;
    return true;
}

void BufferStore::SynchronizeAccess(bool nativeRead)
{
    m_registry.SynchronizeBufferAccess(nativeRead);
}

IBuffer* BufferStore::GetAtReadBoundary(ResourceHandle<BufferTag> handle)
{
    return m_registry.m_buffers.Get(handle);
}

} // namespace fbzz::renderer
