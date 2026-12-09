/// @file    ResourceRegistry.cpp
/// @brief   ResourceRegistry の構築と、`ResourceTraits<Tag>` が持つ型ごとの解決・返却・更新。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実体は ResourcePool が単独所有する。ハンドルの世代が古ければ解決は失敗し、返却は何もしない。
/// @note 型ごとの違い (空の照明テクスチャ・バッファの同期待ち・返却時の付随表の掃除) は各 ResourceTraits 特殊化の中に閉じる。
#include <Graphics/RHI/Resources/ResourceRegistry.hpp>
#include "SkyLightingTextureBit.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <atomic>
#include <cassert>
#include <cstring>
#include <utility>

namespace fbzz::renderer {

namespace {
// 登録簿ごとに別の ID を配るための、増える一方の番号。ハンドルが「どの登録簿のものか」を見分けるのに使う。
std::atomic<uint64_t> s_resourceRegistryInstanceId{0}; ///< 登録簿のインスタンス ID を割り当てる単調増加の番号。
} // namespace

// この登録簿が、渡された描画器の窓口を使っているかを返す。
bool ResourceRegistry::UsesRenderer(const IRenderContext& renderer) const
{
    // IRenderer から IRenderContext への変換は同じ実体を指すので、番地の比較で同一性を確かめられる。
    return static_cast<const IRenderContext*>(&m_renderer) == &renderer;
}

// 登録簿を作り、固有の ID を割り当てる。各プールにその ID を持ち主として教え、ハンドルから持ち主を逆引きできるようにする。
ResourceRegistry::ResourceRegistry(IRenderer& renderer)
    : m_renderer(renderer)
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

// 実体の解放は、ResourceLifetime が決まった順序で済ませるので、ここでは何もしない。
ResourceRegistry::~ResourceRegistry() = default;

// レンダーターゲットのハンドルを、付随表の検索キーに変換する (番号を上位 32 ビット、世代を下位 32 ビットに詰める)。
uint64_t ResourceRegistry::Key(ResourceHandle<RenderTargetTag> handle)
{
    return (static_cast<uint64_t>(handle.id) << 32) | static_cast<uint64_t>(handle.gen);
}

// バッファーを読む前に、CPU が積んだ転送が終わるのを待つ。描画スレッド上や切り離し済みの場合は待たない。
// どの経路を通ったかを、計測のカウンターに残す。
void ResourceRegistry::SynchronizeBufferAccess(bool nativeRead)
{
    const bool rendererDetached = m_rendererDetached;
    // CPU 側の控え (shadow) と内容の版番号は、転送要求が完了してから読む。描画スレッド自身からの再入では、自分を待つことになるので待たない。
    if (!rendererDetached && !m_renderer.IsRenderThread()) {
        if (nativeRead) {
            cpu_trace::Count(cpu_trace::Counter::BUFFER_PRODUCER);
        }
        m_renderer.WaitForCpuFrame();
    } else if (nativeRead) {
        cpu_trace::Count(rendererDetached ? cpu_trace::Counter::BUFFER_DETACHED : cpu_trace::Counter::BUFFER_WORKER);
    }
}

// CPU 側の控えと一緒に更新する転送を、描画スレッドの命令列へ積む。積めたら true。分類の目印はこの範囲の間だけ立てる。
bool ResourceRegistry::RecordCpuShadowTransfer(std::function<void()>&& transfer)
{
    const CpuShadowTransferScope classification(m_renderer);
    return m_renderer.RecordResourceUpdate(std::move(transfer));
}

// この登録簿が作ったハンドルで、かつ描画器につながっている間だけ解放できる。
bool ResourceRegistry::CanReleaseHandleOwnedBy(uint64_t owner) const
{
    return owner == m_instanceId && !m_rendererDetached;
}

// 今のスレッドが描画スレッドかを返す。
bool ResourceRegistry::IsOnRenderThread() const
{
    return m_renderer.IsRenderThread();
}

// 処理を描画スレッドで実行する。すでに描画スレッドならその場で実行される。
void ResourceRegistry::RunOnRenderThread(const std::function<void()>& operation)
{
    m_renderer.ExecuteResourceOperation(operation);
}

// バッファーの付随情報 (サイズ・ストライド・CPU から読めるか・GPU が書くか・インデックスか) を記録する。
// ハンドルの番号を添字にした表に入れ、世代も記録して、古いハンドルでの問い合わせを見分けられるようにする。内容の版番号は 1 から始まる。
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

// バッファーの内容を CPU から更新したので、版番号を 1 進める。版番号が変わると、内容に依存するキャッシュが作り直しの必要を知れる。
// GPU が書き込むバッファーや、サイズを超える更新は対象外で false。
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

// バッファーが解放されたので、付随情報を「生存していない」にする。世代が違えば (すでに別のものに再利用済みなら) 何もしない。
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

// 構造化バッファーの一部分 (offset から sizeBytes) だけを更新する。範囲がバッファーの外にはみ出すなら何もしない。
// 描画スレッドで実行し、成功したかを返す。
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

// 終了時の解放の前半: プールの外にある付随情報 (メッシュレットのキャッシュ・レンダーターゲットの色/深度の表・シェーダーのキャッシュ) を空にする。
void ResourceRegistry::ReleaseSideTablesForShutdown()
{
    if (m_meshletGeometryCache) {
        m_meshletGeometryCache->Release(*this);
        m_meshletGeometryCache.reset();
    }
    // RenderTarget 由来の TextureTag は RT の SRV を参照するラッパーなので、
    // マップを先に消して shutdown 時の重複解放経路を断つ。
    m_renderTargetColors.clear();
    m_renderTargetDepths.clear();
    m_shaderCache.clear();
    m_shaderCapabilities.clear();
}

// 終了時の解放の後半: すべてのプールの実体を解放する。レンダーターゲットが参照するテクスチャを先に解放し、シェーダーは最後に回す。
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

// 以下は、リソースの種類 (タグ) ごとの「取得 (Get)・生存確認 (IsLive)・解放 (Release)・更新 (Update)」の実装。
// どれも、対応するプールへ処理を渡すだけの薄い窓口で、種類ごとに必要な追加処理だけが違う。
// シェーダーを取得する。
IShader* ResourceTraits<ShaderTag>::Get(ResourceRegistry& registry, ResourceHandle<ShaderTag> handle)
{
    return registry.m_shaders.Get(handle);
}

bool ResourceTraits<ShaderTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<ShaderTag> handle)
{
    return registry.m_shaders.IsLive(handle);
}

// シェーダーを解放する。解放は描画スレッドで行い、パスのキャッシュと能力情報の表からも取り除く。
void ResourceTraits<ShaderTag>::Release(ResourceRegistry& registry, ResourceHandle<ShaderTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] {
        // 解放した世代のハンドルをパスのキャッシュに残さない。以後の Load / Reload は、新しい有効なハンドルを作る。
        std::erase_if(registry.m_shaderCache, [handle](const auto& entry) { return entry.second == handle; });
        registry.m_shaders.Remove(handle);
        registry.m_shaderCapabilities.erase((static_cast<uint64_t>(handle.gen) << 32) | handle.id);
    });
}

// テクスチャを取得する。空のライティング用は、別のプールに置かれているので専用のビットで見分け、ロックしてから引く。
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

// テクスチャを解放する。空のライティング用は、ロックの中ではハンドルを外すだけにし、実体の破棄はロックの外で行う (破棄に時間がかかってもロックを塞がないため)。
void ResourceTraits<TextureTag>::Release(ResourceRegistry& registry, ResourceHandle<TextureTag> handle)
{
    if ((handle.id & SKY_LIGHTING_TEXTURE_BIT) != 0) {
        handle.id &= ~SKY_LIGHTING_TEXTURE_BIT;
        registry.ReleaseOnRenderThread(handle, [&] {
            // ハンドルだけをロック内で退役させ、native の破棄はロック外で行う。
            std::unique_ptr<ITexture> retired;
            {
                std::lock_guard lock(registry.m_skyLightingMutex);
                retired = registry.m_skyLightingTextures.Take(handle);
            }
        });
        return;
    }
    registry.ReleaseOnRenderThread(handle, [&] { registry.m_textures.Remove(handle); });
}

// バッファーを取得する。中身を読む可能性があるので、先に CPU が積んだ転送の完了を待つ。
IBuffer* ResourceTraits<BufferTag>::Get(ResourceRegistry& registry, ResourceHandle<BufferTag> handle)
{
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::BUFFER_GET, "ResourceRegistry::Get(Buffer)", true);
    // 静的メッシュには変形後のバッファーが無い。無効なハンドルの引き当てには同期すべき控えも版も無く、CPU のコマンドフレームを待たせてはいけない。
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

// バッファーを解放する。メッシュレットのキャッシュと付随情報も、実体より先に片付ける。
void ResourceTraits<BufferTag>::Release(ResourceRegistry& registry, ResourceHandle<BufferTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] {
        if (registry.m_meshletGeometryCache) {
            registry.m_meshletGeometryCache->Invalidate(registry, handle);
        }
        registry.RemoveBufferMetadata(handle);
        registry.m_buffers.Remove(handle);
    });
}

// バッファーの内容を更新する。描画スレッド以外からなら、書き込む内容のコピーを取って命令列に積む (元のメモリは呼び出し直後に無効になりうるため)。
// 積めなければその場で直接書く。どちらの場合も内容の版番号を進める。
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

// 定数バッファーを解放する (描画スレッドで)。
void ResourceTraits<ConstantBufferTag>::Release(ResourceRegistry& registry, ResourceHandle<ConstantBufferTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] { registry.m_constantBuffers.Remove(handle); });
}

// 定数バッファーの内容を更新する。バッファーと同じく、描画スレッド以外ならコピーを取って命令列に積む。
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

// PSO を解放する (描画スレッドで)。
void ResourceTraits<PipelineStateTag>::Release(ResourceRegistry& registry, ResourceHandle<PipelineStateTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] { registry.m_pipelineStates.Remove(handle); });
}

IRenderTarget* ResourceTraits<RenderTargetTag>::Get(ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle)
{
    return registry.m_renderTargets.Get(handle);
}

bool ResourceTraits<RenderTargetTag>::IsLive(const ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle)
{
    return registry.m_renderTargets.IsLive(handle);
}

// レンダーターゲットを解放する。実体が消える前に、それを出力先にしている持ち主へ通知し、紐づく色・深度のテクスチャも一緒に解放する。
void ResourceTraits<RenderTargetTag>::Release(ResourceRegistry& registry, ResourceHandle<RenderTargetTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] {
        // 出力先として指している持ち主 (ビューの描画状態など) に、実体が消える前に手放させる。
        if (registry.m_lifetime) {
            registry.m_lifetime->NotifyRenderTargetReleased(handle);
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

// 構造化バッファーを解放する (描画スレッドで)。
void ResourceTraits<StructuredBufferTag>::Release(ResourceRegistry& registry, ResourceHandle<StructuredBufferTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] { registry.m_structuredBuffers.Remove(handle); });
}

// 構造化バッファーの内容を更新する。描画スレッド以外ならコピーを取って命令列に積み、積めなければその場で書く。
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

// 加速構造を解放する (描画スレッドで)。
void ResourceTraits<AccelerationStructureTag>::Release(ResourceRegistry& registry,
                                                       ResourceHandle<AccelerationStructureTag> handle)
{
    registry.ReleaseOnRenderThread(handle, [&] { registry.m_accelerationStructures.Remove(handle); });
}

} // namespace fbzz::renderer
