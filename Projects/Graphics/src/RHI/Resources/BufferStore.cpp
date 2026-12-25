/// @file    BufferStore.cpp
/// @brief   BufferStore の実装: バッファ類と加速構造の生成、状態・メタデータの読み取り、定数バッファの一括更新、Mesh のバッファの返却。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ハンドルの解決・返却・内容の更新は ResourceRegistry.cpp にある。ここは実体を作って登録簿のプールへ入れる側。
#include <Graphics/RHI/Resources/BufferStore.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../Commands/RenderThreadBoundary.hpp"
#include "../Materials/MaterialTransferPayload.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cassert>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace fbzz::renderer {
namespace {
/// @brief values の全体から作ったバッファに、読み返し用のコピーの代わりとして values を渡す。
/// @param[in,out] buffer 作ったばかりのバッファ。作れなかったときは null。
/// @param[in] values バッファの初期値にした配列。
template<typename T>
void ShareContent(IBuffer* buffer, const SharedArray<T>& values)
{
    if (buffer && buffer->GetSize() == values.size() * sizeof(T)) {
        buffer->ShareCpuCopy(values.Content());
    }
}
} // namespace

// バッファー (頂点・インデックス・定数・構造化) を作る窓口を、リソース管理に結び付ける。
BufferStore::BufferStore(ResourceManager& manager)
    : m_registry(manager)
    , m_manager(manager)
{
}

/// @brief 頂点バッファー (頂点の位置などを GPU に置く領域) を作る。data が null なら中身は未初期化で、後から書き込む。
/// @note 描画 API に実体を作らせて登録し、サイズ・ストライド (1 頂点あたりのバイト数) などの情報を併せて記録する。
/// @note 待ち方は CreateConstant と同じ。初めて現れるモデルが多いフレームでも、積んだ描画の実行を待たない。
ResourceHandle<BufferTag> BufferStore::CreateVertex(const void* data, size_t bytes, uint32_t stride,
                                                              Where where)
{
    auto buffer = m_registry.m_renderer.CreateNativeVertexBuffer(data, bytes, stride);
    ResourceHandle<BufferTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_buffers.Insert(std::move(buffer), bytes,
            "VertexBuffer", where.file_name(), static_cast<int>(where.line()));
        m_registry.RegisterBufferMetadata(handle, bytes, stride, {.cpuReadable = data != nullptr && bytes != 0});
    });
    return handle;
}

/// @brief GPU の計算シェーダーが書き込める頂点バッファーを作る (スキニングなど、GPU で頂点を作り出す用途)。
/// @note 待ち方は CreateConstant と同じ。
ResourceHandle<BufferTag> BufferStore::CreateGpuWritableVertex(size_t bytes, uint32_t stride,
                                                                         Where where)
{
    auto buffer = m_registry.m_renderer.CreateNativeGpuWritableVertexBuffer(bytes, stride);
    ResourceHandle<BufferTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_buffers.Insert(std::move(buffer), bytes,
            "GpuWritableVertexBuffer", where.file_name(), static_cast<int>(where.line()));
        m_registry.RegisterBufferMetadata(handle, bytes, stride, {.gpuWritable = true});
    });
    return handle;
}

/// @brief インデックスバッファー (頂点を何番目の順で結ぶかの番号の配列) を作る。1 つの番号は 32 ビット (4 バイト)。
/// @note 待ち方は CreateConstant と同じ。
ResourceHandle<BufferTag> BufferStore::CreateIndex(const void* data, uint32_t count, Where where)
{
    const size_t sizeBytes = static_cast<size_t>(count) * sizeof(uint32_t);
    auto buffer = m_registry.m_renderer.CreateNativeIndexBuffer(data, count);
    ResourceHandle<BufferTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_buffers.Insert(std::move(buffer), sizeBytes,
            "IndexBuffer", where.file_name(), static_cast<int>(where.line()));
        m_registry.RegisterBufferMetadata(handle, sizeBytes, sizeof(uint32_t),
                                           {.cpuReadable = data != nullptr && count != 0, .indexBuffer = true});
    });
    return handle;
}

void BufferStore::ShareMeshContent(const Mesh& mesh)
{
    IBuffer* const vertices = m_registry.Get(mesh.vertexBuffer);
    if (mesh.isSkinned) {
        ShareContent(vertices, mesh.cpuSkinnedVertices);
    } else {
        ShareContent(vertices, mesh.cpuVertices);
    }
    ShareContent(m_registry.Get(mesh.indexBuffer), mesh.cpuIndices);
}

/// @brief 定数バッファー (シェーダーへ渡す小さなパラメーターの置き場) を作る。
/// @note 積んだ命令の実行を待たずに作れる。登録簿は描画スレッドも引くので、載せる間だけは止まっているのを待つ。
ResourceHandle<ConstantBufferTag> BufferStore::CreateConstant(size_t sizeBytes, Where where)
{
    auto buffer = m_registry.m_renderer.CreateNativeConstantBuffer(sizeBytes);
    ResourceHandle<ConstantBufferTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_constantBuffers.Insert(std::move(buffer), sizeBytes,
            "ConstantBuffer", where.file_name(), static_cast<int>(where.line()));
    });
    return handle;
}

/// @brief 構造化バッファー (同じ形の要素を並べた配列。シェーダーから添字で読む) を作る。失敗したらログを出して null ハンドルを返す。
/// @note 待ち方は CreateConstant と同じ。
ResourceHandle<StructuredBufferTag> BufferStore::CreateStructured(const void* data, uint32_t elementCount, uint32_t stride,
                                                                            Where where)
{
    auto sb = m_registry.m_renderer.CreateNativeStructuredBuffer(data, elementCount, stride);
    if (!sb) {
        FBZZ_LOG_ERROR("BufferStore::CreateStructured failed (count=%u stride=%u)", elementCount, stride);
        return ResourceHandle<StructuredBufferTag>::Null();
    }
    ResourceHandle<StructuredBufferTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_structuredBuffers.Insert(std::move(sb), static_cast<std::size_t>(elementCount) * stride,
            "StructuredBuffer", where.file_name(), static_cast<int>(where.line()));
    });
    return handle;
}

// GPU 専用メモリに置く構造化バッファーを作る。CPU からは直接書けない代わりに、GPU からの読み出しが速い。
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

// 読み書き両方ができる構造化バッファー (UAV: 計算シェーダーが書き込める見え方) を作る。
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

// レイトレーシング用の加速構造 (光線と形状の交差を速く調べるためのデータ構造) を作る。サイズは作った実体から取得する。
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

// 複数のバッファーの現在の状態 (サイズ・ストライド・内容の版など) をまとめて読む。
void BufferStore::GetStates(std::span<const ResourceHandle<BufferTag>> handles,
                                      std::span<BufferResourceState> out)
{
    ReadStates(handles, out, nullptr);
}

// 状態を読む前に、GPU 側の書き込み・コピーが済むのを待ち (SynchronizeBufferAccess)、そのうえで読む。
// scope があれば、その時点を「読み取りの境界」として記録し、次回以降の読み取りを軽くできるようにする。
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

// 待たずに、描画 API の実体からバッファーの状態を読む。
// 読んでいる最中に世代やフレームが変わった場合は、古い情報を返さないよう「無効」にする。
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
        // 各項目を読むたびにバッファーを引き直す。読み取りの途中で資源が差し替わっていたら、その項目は失敗として扱い、最後まで成功した場合だけ生存 (live) と記録する。
        BufferResourceState state;
        if (read(&IBuffer::GetSize, state.sizeBytes) && read(&IBuffer::GetStride, state.stride)
            && read(&IBuffer::GetBindlessUavIndex, state.bindlessUavIndex)
            && read(&IBuffer::GetContentVersion, state.contentVersion) && resolveCurrentBuffer(handles[index])) {
            state.live = true;
            out[index] = state;
        }
    }
}

// メッシュレット (メッシュを小さな塊に分けたもの。GPU でまとめてカリングしやすい) の生成結果のキャッシュを返す。初回に作る。
MeshletGeometryCache& BufferStore::Meshlets()
{
    if (!m_registry.m_meshletGeometryCache) {
        m_registry.m_meshletGeometryCache = std::make_unique<MeshletGeometryCache>();
    }
    return *m_registry.m_meshletGeometryCache;
}

// 描画スレッド以外から呼ばれていれば、リソースの更新は後回しにされる (描画スレッドで実行される) ので true。
bool BufferStore::DefersResourceUpdates() const
{
    return !m_registry.m_renderer.IsRenderThread();
}

// 複数の定数バッファーの中身を、まとめて更新する。バッチの範囲がバイト列の外にはみ出していたら、何も更新しない。
// 描画スレッド以外から呼ばれたときは、更新自体を描画スレッドの命令列へ積んで、そこで実行させる。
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

// マテリアルの転送が使う描画器を返す。
IRenderer& BufferStore::MaterialTransferRenderer() const noexcept
{
    return m_registry.m_renderer;
}

// 渡された描画器がこの管理のもので、かつ描画スレッド以外 (命令を記録する側) から呼ばれているかを返す。
bool BufferStore::IsMaterialTransferProducer(const IRenderer* expectedFacade) const
{
    return expectedFacade == &m_registry.m_renderer && !m_registry.m_renderer.IsRenderThread();
}

// マテリアルの定数バッファーを、所有コピーのバイト列で更新する。
// 描画スレッド以外なら、更新を命令列へ積む。積めなければその場で直接書き込む。
void BufferStore::UpdateOwnedMaterialBytes(ResourceHandle<ConstantBufferTag> handle,
    std::shared_ptr<const material_transfer_detail::OwnedConstantBufferData> payload)
{
    if (!payload) {
        return;
    }
    const auto bytes = payload->Bytes();
    if (!m_registry.m_renderer.IsRenderThread() && !bytes.empty()) {
        // 記録が予期せず拒否されても、payload を強い参照で保持し続ける。直接書き込む代替経路が、破棄済みのクロージャーを借りないようにするため。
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

// メッシュの頂点・インデックスバッファーを解放し、メッシュのハンドルを空にする。解放した個数を返す。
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

// バッファーの付随情報 (サイズなど) を取得する。ハンドルが古い (世代が違う) 場合は false。複数スレッドから読まれるのでロックする。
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

/// @brief 頂点・インデックスの内容の版をまとめて読む。
/// @note CPU から書くバッファーの版は、更新を記録したときに登録簿で進む。だから描画スレッドを待たずに読める。
void BufferStore::GetContentVersions(std::span<const ResourceHandle<BufferTag>> handles, std::span<uint64_t> out)
{
    assert(handles.size() == out.size());
    if (handles.size() != out.size()) {
        return;
    }

    // 登録簿の値で答える。GPU が書くバッファーだけは登録簿が版を知らないので、あとでまとめて実体から読む。
    std::vector<size_t> gpuWritten;
    for (size_t index = 0; index < handles.size(); ++index) {
        out[index] = 0;
        BufferResourceMetadata metadata;
        if (!GetMetadata(handles[index], metadata)) {
            continue;
        }
        if (metadata.gpuWritable) {
            gpuWritten.push_back(index);
            continue;
        }
        // 一度も書かれていないバッファーは内容が決まっていない。版が無いのと同じに扱う。
        out[index] = metadata.cpuReadable ? metadata.contentVersion : 0;
    }
    if (gpuWritten.empty()) {
        return;
    }

    // 記録済みの命令が終わるのを待って、GPU が書いたバッファーの版を読む。
    std::vector<ResourceHandle<BufferTag>> nativeHandles;
    nativeHandles.reserve(gpuWritten.size());
    for (const size_t index : gpuWritten) {
        nativeHandles.push_back(handles[index]);
    }
    std::vector<BufferResourceState> states(nativeHandles.size());
    GetStates(nativeHandles, states);
    for (size_t index = 0; index < gpuWritten.size(); ++index) {
        out[gpuWritten[index]] = states[index].contentVersion;
    }
}

// バッファーへのアクセスを同期する (GPU の書き込みが済むまで待つ)。nativeRead は描画 API の実体を読む場合。
void BufferStore::SynchronizeAccess(bool nativeRead)
{
    m_registry.SynchronizeBufferAccess(nativeRead);
}

// 読み取りの境界が有効な間に使う軽い取得。同期せず、そのままプールから引く。
IBuffer* BufferStore::GetAtReadBoundary(ResourceHandle<BufferTag> handle)
{
    return m_registry.m_buffers.Get(handle);
}

} // namespace fbzz::renderer
